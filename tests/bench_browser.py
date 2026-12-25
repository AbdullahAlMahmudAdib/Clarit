#!/usr/bin/env python3
"""Complete browser-to-browser benchmark orchestrator (Phase 3).

Spawns lucid-engine + fixture HTTP server + headed Chrome with the
UNMODIFIED extension, drives the fixture page via CDP (node driver),
observes engine status broadcasts over a raw WebSocket client, samples
CPU/RAM from /proc, and parses engine profile/delivery logs.

Usage: python3 tests/bench_browser.py --res 480 --mode calibrated|ephemeral \
           --label phase3 --seconds 15 [--extra-env K=V ...]
Output: results/phase3_browser_<label>_<res>.json
"""
import argparse
import json
import os
import re
import signal
import subprocess
import sys
import threading
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from phase2_integration import WSClient  # noqa: E402


def median(vals):
    if not vals:
        return None
    s = sorted(vals)
    return s[len(s) // 2]


def proc_cpu_rss(pid):
    try:
        stat = Path(f"/proc/{pid}/stat").read_text().split()
        utime, stime = int(stat[13]), int(stat[14])
        rss_pages = int(stat[23])
        return utime + stime, rss_pages * 4096
    except Exception:
        return None, None


def matching_pids(substr):
    out = []
    for p in Path("/proc").iterdir():
        if not p.name.isdigit():
            continue
        try:
            cmd = (p / "cmdline").read_bytes().replace(b"\x00", b" ").decode(errors="replace")
        except Exception:
            continue
        if substr in cmd:
            out.append(int(p.name))
    return out


class Observer(threading.Thread):
    def __init__(self, token):
        super().__init__(daemon=True)
        self.token = token
        self.statuses = []  # (t_epoch, json)
        self.stop_evt = threading.Event()

    def run(self):
        try:
            ws = WSClient(47811)
            ws.send_text(json.dumps({"type": "hello", "token": self.token}))
            ws.sock.settimeout(0.5)
            while not self.stop_evt.is_set():
                m = ws.recv_msg(timeout_s=0.5)
                if m and m[0] == 0x1:
                    try:
                        j = json.loads(m[1])
                        if j.get("type") == "status":
                            self.statuses.append((time.time(), j))
                    except Exception:
                        pass
            ws.close()
        except Exception as e:
            print(f"observer ended: {e}", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--res", default="480")
    ap.add_argument("--seconds", type=int, default=15)
    ap.add_argument("--mode", choices=["calibrated", "ephemeral"], default="calibrated")
    ap.add_argument("--label", default="phase3")
    ap.add_argument("--extra-env", action="append", default=[])
    ap.add_argument("--engine", default=str(ROOT / "build/clarit-engine"))
    ap.add_argument("--extension", default=str(ROOT / "upstream/BrowserExtension"))
    args = ap.parse_args()

    log_path = f"/tmp/opencode/bench-engine-{args.label}-{args.res}.log"
    env = dict(os.environ)
    env.update({"LUCID_PROFILE": "1", "LUCID_DEBUG": "1"})
    if args.mode == "ephemeral":
        env["LUCID_EPHEMERAL"] = "1"
    for kv in args.extra_env:
        k, v = kv.split("=", 1)
        env[k] = v
    procs = []

    def spawn(cmd, **kw):
        p = subprocess.Popen(cmd, start_new_session=True, **kw)
        procs.append(p)
        return p

    engine = spawn([str(args.engine)], cwd=str(ROOT), env=env,
                   stdout=open(log_path, "wb"), stderr=subprocess.STDOUT)
    http = spawn([sys.executable, "-m", "http.server", "8799", "--bind", "127.0.0.1",
                  "--directory", str(ROOT / "tests/extension-fixture")],
                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    profile = "/tmp/opencode/lucid-bench-profile"
    subprocess.run(["rm", "-rf", profile])
    chrome = spawn(["google-chrome", "--remote-debugging-port=9222", f"--user-data-dir={profile}",
                    "--no-first-run", "--disable-dev-shm-usage", "--window-size=1400,900", "about:blank"],
                   stdout=open("/tmp/opencode/bench-chrome.log", "wb"), stderr=subprocess.STDOUT)
    result = {"res": args.res, "mode": args.mode, "label": args.label, "extra_env": args.extra_env}
    try:
        # token + CDP readiness
        token = None
        for _ in range(40):
            try:
                with urllib.request.urlopen("http://127.0.0.1:47812/token", timeout=2) as r:
                    token = r.read().decode().strip()
                if token:
                    break
            except Exception:
                time.sleep(0.5)
        if not token:
            raise RuntimeError("engine token endpoint never came up; see " + log_path)
        for _ in range(30):
            try:
                urllib.request.urlopen("http://127.0.0.1:9222/json/version", timeout=2)
                break
            except Exception:
                time.sleep(0.5)
        # calibrated mode: wait for background recalibration to finish so it
        # does not pollute the measurement window
        if args.mode == "calibrated":
            t_end = time.time() + 60
            while time.time() < t_end:
                text = Path(log_path).read_text(errors="replace")
                if "device calibration measured" in text or "device calibration loaded" in text:
                    break
                time.sleep(1)
            time.sleep(2)
        observer = Observer(token)
        observer.start()

        # resource sampling thread
        samples_res = []
        stop_res = threading.Event()

        def res_sampler():
            prev = {}
            prev_t = time.time()
            while not stop_res.is_set():
                now = time.time()
                dt = now - prev_t
                prev_t = now
                row = {}
                for name, pids in (("engine", [engine.pid]), ("chrome", matching_pids(profile))):
                    tot_cpu = 0
                    rss = 0
                    ok = False
                    for pid in pids:
                        c, r = proc_cpu_rss(pid)
                        if c is not None:
                            tot_cpu += c
                            rss += r or 0
                            ok = True
                    if ok:
                        key = name
                        if key in prev and dt > 0:
                            row[name + "_cpu_pct_1core"] = (tot_cpu - prev[key]) / (dt * 100.0) * 100.0
                        prev[key] = tot_cpu
                        row[name + "_rss_mb"] = rss / 1e6
                samples_res.append((now, row))
                stop_res.wait(1.0)

        # node driver (CDP page driving + stats polling)
        t_start = time.time()
        res_thread = threading.Thread(target=res_sampler, daemon=True)
        res_thread.start()
        node = subprocess.run(
            ["node", str(ROOT / "tests/bench_browser.mjs"), args.res, str(args.seconds),
             str(args.extension)],
            capture_output=True, text=True, timeout=args.seconds + 60, cwd=str(ROOT))
        stop_res.set()
        observer.stop_evt.set()
        observer.join(timeout=3)
        result["node_stdout_tail"] = node.stdout[-2000:]
        result["node_stderr_tail"] = node.stderr[-1000:]
        try:
            page = json.loads(node.stdout.strip().splitlines()[-1])
            samples = page.get("samples", [])
        except Exception:
            samples = []
        steady = [s for s in samples if s.get("t", 0) >= 4]
        result["page_samples_steady"] = steady
        # Surface (presentation) evidence: how often the canvas content changed
        # and what size it was painted at.
        surf_hashes = [s.get("surface", {}).get("hash") for s in steady if s.get("surface")]
        surf_sizes = sorted(set((s["surface"]["w"], s["surface"]["h"]) for s in steady if s.get("surface")))
        changes = sum(1 for a, b in zip(surf_hashes, surf_hashes[1:]) if a != b)
        steady_span = max(1e-6, (steady[-1]["t"] - steady[0]["t"])) if len(steady) > 1 else 1.0
        result["surface_presentation"] = {
            "canvas_sizes": surf_sizes,
            "changed_interval_fraction": changes / max(1, len(surf_hashes) - 1),
            "changed_interval_fps": changes / steady_span,
            "samples": len(surf_hashes),
        }

        def parse_stats(s):
            out = {}
            m = re.search(r"sent=(\d+) fps=(\d+) .*?cb=(\d+) inflight=(\d+) copy=([\d.]+)ms buf=(\d+)kB err=(\d+)", s.get("stats", ""))
            if m:
                out = {"sent_fps": int(m.group(2)), "cb": int(m.group(3)), "inflight": int(m.group(4)),
                       "copy_ms": float(m.group(5)), "buf_kb": int(m.group(6)), "err": int(m.group(7))}
            return out

        parsed = [parse_stats(s) for s in steady]
        parsed = [p for p in parsed if p]
        if parsed:
            result["content_stats"] = {
                "sent_fps_median": median([p["sent_fps"] for p in parsed]),
                "cb_median": median([p["cb"] for p in parsed]),
                "inflight_median": median([p["inflight"] for p in parsed]),
                "copy_ms_median": median([p["copy_ms"] for p in parsed]),
            }

        statuses = [(ts - t_start, j) for ts, j in observer.statuses if ts - t_start >= 4]
        if statuses:
            result["engine_status_steady"] = {
                "presented_fps_median": median([j.get("presentedFPS") for _, j in statuses]),
                "presentation_p50_ms_median": median([j.get("presentationP50Milliseconds") for _, j in statuses]),
                "presentation_p95_ms_median": median([j.get("presentationP95Milliseconds") for _, j in statuses]),
                "presentation_p99_ms_median": median([j.get("presentationP99Milliseconds") for _, j in statuses]),
                "status_text": statuses[-1][1].get("status"),
                "stats_text": statuses[-1][1].get("stats"),
                "processing_ms_median": median([j.get("processingMilliseconds") for _, j in statuses]),
                "source_fps_median": median([j.get("sourceFPS") for _, j in statuses]),
                "output_fps_median": median([j.get("outputFPS") for _, j in statuses]),
                "enhancing_frac": sum(1 for _, j in statuses if j.get("enhancing")) / len(statuses),
                "sample_windows": len(statuses),
            }
        if samples_res:
            steady_res = [r for (t, r) in samples_res if t - t_start >= 4]
            result["resources"] = {
                "engine_cpu_pct_1core_median": median([r.get("engine_cpu_pct_1core") for r in steady_res if "engine_cpu_pct_1core" in r]),
                "chrome_cpu_pct_1core_median": median([r.get("chrome_cpu_pct_1core") for r in steady_res if "chrome_cpu_pct_1core" in r]),
                "engine_rss_mb_median": median([r.get("engine_rss_mb") for r in steady_res if "engine_rss_mb" in r]),
                "chrome_rss_mb_median": median([r.get("chrome_rss_mb") for r in steady_res if "chrome_rss_mb" in r]),
            }

        # engine log: profile lines + delivery counters (steady window approximated by last 60% of lines)
        time.sleep(0.5)
        log_text = Path(log_path).read_text(errors="replace")
        prof = re.findall(r"profile ema ms: pre=([\d.]+) convIn=([\d.]+) infer=([\d.]+) convOut=([\d.]+) post=([\d.]+) send/pack=([\d.]+)", log_text)
        pq = re.findall(r"profile p50/p95 ms: pre=([\d.]+)/([\d.]+) convIn=([\d.]+)/([\d.]+) infer=([\d.]+)/([\d.]+) convOut=([\d.]+)/([\d.]+) post=([\d.]+)/([\d.]+) send=([\d.]+)/([\d.]+) upload=([\d.]+)/([\d.]+) download=([\d.]+)/([\d.]+) \(remote=(\d) gpuconv=(\d) n=(\d+)\)", log_text)
        if pq:
            names = ["pre", "convIn", "infer", "convOut", "post", "send", "upload", "download"]
            lastq = pq[-1]
            stage = {}
            for i, n in enumerate(names):
                stage[n] = {"p50": float(lastq[i * 2]), "p95": float(lastq[i * 2 + 1])}
            stage["remote"] = int(lastq[len(names) * 2])
            stage["gpuconv"] = int(lastq[len(names) * 2 + 1])
            stage["samples"] = int(lastq[len(names) * 2 + 2])
            stage["max_samples"] = int(lastq[len(names) * 2 + 2])
            result["stage_profile_p50_p95_ms"] = stage
        if prof:
            last = prof[-1]
            result["stage_profile_last_ema_ms"] = {"preprocess": float(last[0]), "convert_in": float(last[1]),
                                                    "infer": float(last[2]), "convert_out": float(last[3]),
                                                    "post": float(last[4]), "send_pack": float(last[5]),
                                                    "profile_lines": len(prof)}
        rates = re.findall(r"bridge offered=(\d+)fps delivered=(\d+) dropped=(\d+) unmatched=(\d+)", log_text)
        if rates:
            tail = rates[int(len(rates) * 0.4):] or rates
            result["bridge_delivery_tail_avg"] = {
                "offered_fps": sum(int(r[0]) for r in tail) / len(tail),
                "delivered_fps": sum(int(r[1]) for r in tail) / len(tail),
                "dropped_per_s": sum(int(r[2]) for r in tail) / len(tail),
            }
        result["engine_log_tail"] = "\n".join(log_text.splitlines()[-15:])
    finally:
        for p in procs:
            try:
                os.killpg(os.getpgid(p.pid), signal.SIGTERM)
            except Exception:
                pass
        time.sleep(1)
        for p in procs:
            try:
                os.killpg(os.getpgid(p.pid), signal.SIGKILL)
            except Exception:
                pass

    out = ROOT / f"results/phase3_browser_{args.label}_{args.res}.json"
    out.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({k: result.get(k) for k in ("content_stats", "engine_status_steady", "stage_profile_last_ema_ms", "bridge_delivery_tail_avg", "resources")}, indent=1))
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
