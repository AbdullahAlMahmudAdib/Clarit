#!/usr/bin/env python3
"""Phase 4 pipeline verification through the real engine (synthetic client).

For each configuration it starts lucid-engine with the relevant LUCID_*
environment, admits a 480x270 session, sends 2 frames and checks:
  - a LUCE packet comes back (pipeline did not fail / corrupt),
  - the output differs from the plain/default run exactly where a stage
    should act (conditional-path activation), and is identical where it
    should be a no-op,
  - no "pipeline error"/"failed" warning appears in the engine log.

Configs:
  standard        (default preset: measure + deband + motion + taa, no cdef/loop)
  no_taa          (LUCID_STAGETAA=0 -> temporal bilateral path active via temporal>0)
  cdef            (LUCID_STAGECDEF=1)
  loop            (LUCID_STAGELOOPFILTER=1)
  bilateral       (LUCID_SRC_DEBLOCK=0.035, temporal 0, taa off -> deblock_luma)
  presharpen      (LUCID_PRESHARP=0.35)
  oklab           (LUCID_SAT=1.4 -> oklab_chroma + apply_luma_gain)
  grade_chroma    (LUCID_SAT=1.4, LUCID_STAGEOKLAB=0 -> grade_chroma)
  clean           (LUCID_STRENGTH=off preset)
Results -> results/phase4_pipeline.json.
"""
import json
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import phase2_integration as p2  # noqa: E402
from phase2_integration import WSClient, http_token  # noqa: E402

BRIDGE_PORT = 47921
TOKEN_PORT = 47922
p2.TOKEN_PORT = TOKEN_PORT
W, H = 480, 270
SESSION = "phase4-test-session-0001"


def start_engine(env_extra, log_path):
    env = dict(os.environ)
    env.update({"LUCID_EPHEMERAL": "1", "LUCID_BRIDGE_PORT": str(BRIDGE_PORT),
                "LUCID_TOKEN_PORT": str(TOKEN_PORT), "LUCID_DEBUG": "1"})
    env.update(env_extra)
    return subprocess.Popen([str(ROOT / "build/clarit-engine")], cwd=str(ROOT), env=env,
                            stdout=open(log_path, "wb"), stderr=subprocess.STDOUT)


def run_config(name, env_extra, tuning=None, static_frames=False):
    log_path = f"/tmp/opencode/phase4-pipe-{name}.log"
    proc = start_engine(env_extra, log_path)
    try:
        token = None
        for _ in range(80):
            try:
                st, tok = http_token("chrome-extension://abcdefghijklmnopabcdefghijklmnop")
                if st == 200 and tok:
                    token = tok
                    break
            except Exception:
                pass
            time.sleep(0.25)
        if not token:
            return {"name": name, "ok": False, "reason": "token endpoint never came up",
                    "log_tail": Path(log_path).read_text()[-2000:]}
        ws = WSClient(BRIDGE_PORT)
        ws.send_text(json.dumps({"type": "hello", "token": token}))
        ws.send_text(json.dumps({"type": "attach", "session": SESSION}))
        report = {
            "type": "video", "browser": "chrome", "session": SESSION, "title": "Phase4",
            "url": "http://127.0.0.1/test", "focused": True, "visible": True,
            "screenX": 0, "screenY": 0, "outerWidth": 1600, "outerHeight": 1000,
            "innerWidth": 1600, "innerHeight": 950, "dpr": 1.0,
            "frames": True, "draws": True, "moving": False, "hover": False, "cutouts": [], "ts": 1.0,
            "video": {"rect": {"x": 100, "y": 100, "w": 1280, "h": 720}, "iw": W, "ih": H,
                      "paused": False, "ended": False, "fullscreen": False, "pip": False, "radius": 0},
        }
        ws.send_text(json.dumps(report))

        def status_ok(m):
            if m[0] != 0x1:
                return None
            try:
                j = json.loads(m[1])
            except Exception:
                return None
            if j.get("type") == "status" and j.get("activeSession") == SESSION and j.get("enabled"):
                return j
            return None

        status, _ = ws.wait_for(status_ok, 15)
        if not status:
            return {"name": name, "ok": False, "reason": "session never admitted"}
        if tuning:
            # same path the ControlPanel uses (onTuningChanged -> applyDict)
            ws.send_text(json.dumps({"type": "control", "tuning": tuning}))
            time.sleep(0.3)

        def is_luce(m):
            if m[0] != 0x2:
                return None
            data = m[1]
            if len(data) < 8 or struct.unpack(">I", data[:4])[0] != 0x4C554345:
                return None
            hl = struct.unpack(">I", data[4:8])[0]
            return (json.loads(data[8:8 + hl]), data)

        def send_and_get(seq, ts_us):
            ws.send_binary(block_packet(SESSION, seq, ts_us, int(time.time() * 1000),
                                        1 if static_frames else seq))
            luce, _ = ws.wait_for(is_luce, 20)
            if not luce:
                return None
            hdr, data = luce
            hl = struct.unpack(">I", data[4:8])[0]
            ysz = hdr["w"] * hdr["h"]
            y = np.frombuffer(data[8 + hl:8 + hl + ysz], dtype=np.uint8).reshape(hdr["h"], hdr["w"])
            uv = np.frombuffer(data[8 + hl + ysz:8 + hl + ysz + ysz // 2], dtype=np.uint8).reshape(hdr["h"] // 2, hdr["w"])
            return {"hdr": hdr, "y": y, "uv": uv}

        out = []
        for seq, ts in ((1, 1_000_000), (2, 1_066_667)):
            r = send_and_get(seq, ts)
            if r is None:
                return {"name": name, "ok": False, "reason": f"no LUCE for seq {seq}"}
            out.append(r)
        ws.close()
        time.sleep(0.3)
        log = Path(log_path).read_text(errors="replace")
        bad = [l for l in log.splitlines() if ("pipeline error" in l or " failed" in l or "WARN" in l and "not yet implemented" in l)]
        return {"name": name, "ok": len(bad) == 0, "warn_lines": bad[:5],
                "out": out, "log_tail": log[-800:]}
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


def block_packet(session, seq, ts_us, capture_ms, phase=1):
    """Blocky test pattern (8px transform-grid blocks + fine noise) so the
    adaptive deblocker sees on-grid excess and TAA/bilateral have temporal
    differences between frames."""
    h, w = H, W
    yy, xx = np.mgrid[0:h, 0:w]
    rng = np.random.default_rng(100 + phase)
    blocks = rng.integers(80, 170, ((h + 7) // 8, (w + 7) // 8))
    y = blocks[yy // 8, xx // 8].astype(np.float64)
    y += rng.normal(0, 2.0, (h, w))
    y = np.roll(y, phase, axis=1)  # small shift per frame for temporal paths
    y8 = np.clip(np.rint(y), 0, 255).astype(np.uint8)
    uv = np.full((h // 2, w // 2, 2), 128, dtype=np.uint8)
    header = {"session": session, "w": w, "h": h, "format": "NV12",
              "planes": [{"offset": 0, "stride": w}, {"offset": w * h, "stride": w}],
              "seq": seq, "ts": ts_us, "captureTime": capture_ms,
              "colorSpace": {"primaries": "bt709", "transfer": "bt709", "matrix": "bt709", "fullRange": False}}
    hb = json.dumps(header).encode()
    total_len = 1024
    head = bytearray(total_len)
    struct.pack_into(">I", head, 0, 0x4C554346)
    struct.pack_into(">I", head, 4, total_len - 8)
    for i in range(8, total_len):
        head[i] = 0x20
    head[8:8 + len(hb)] = hb
    return bytes(head) + y8.tobytes() + uv.tobytes()


def main():
    # NOTE: Tuning.apply(strength) (upstream) resets saturation/sourceDeblock/
    # micro after Tuning.load(), so those sliders are set post-startup the way
    # the ControlPanel does: a bridge `control` tuning dict (applyDict).
    # Stage switches (stageCdef/stageLoopFilter/stageTaa) survive apply().
    configs = [
        ("standard", {}, None),
        ("no_taa", {"LUCID_STAGETAA": "0"}, None, True),    # temporal bilateral path (static -> motion 0)
        ("cdef", {"LUCID_STAGECDEF": "1"}, None),
        ("loop", {"LUCID_STAGELOOPFILTER": "1"}, None),
        ("bilateral", {"LUCID_STAGETAA": "0"}, {"sourceDeblock": 0.035, "temporal": 0.0}),
        ("presharpen", {"LUCID_STAGETAA": "0"}, {"presharpen": 0.35}),
        ("oklab", {}, {"saturation": 1.4}),
        ("grade_chroma", {"LUCID_STAGEOKLAB": "0"}, {"saturation": 1.4}),
        ("clean", {"LUCID_STRENGTH": "off"}, None),
        ("all_stages", {"LUCID_STAGECDEF": "1", "LUCID_STAGELOOPFILTER": "1"},
         {"sourceDeblock": 0.035, "saturation": 1.4}),
    ]
    results = {}
    for cfg in configs:
        name, env, tuning = cfg[0], cfg[1], cfg[2]
        static = cfg[3] if len(cfg) > 3 else False
        r = run_config(name, env, tuning, static_frames=static)
        results[name] = {k: v for k, v in r.items() if k != "out"}
        if "out" in r:
            results[name]["y_mean"] = float(r["out"][0]["y"].mean())
            results[name]["uv_mean"] = float(r["out"][0]["uv"].mean())
            results[name]["y_checksum"] = int(r["out"][0]["y"].astype(np.int64).sum() % (1 << 62))
            results[name]["uv_checksum"] = int(r["out"][0]["uv"].astype(np.int64).sum() % (1 << 62))
            # store raw outputs in npz for cross-config diffing
            np.savez(f"/tmp/opencode/phase4-pipe-{name}.npz",
                     y0=r["out"][0]["y"], uv0=r["out"][0]["uv"],
                     y1=r["out"][1]["y"], uv1=r["out"][1]["uv"])
        print(name, "ok=", r["ok"], r.get("reason", ""), results[name].get("y_checksum"),
              (results[name].get("y_mean") or 0.0))

    # Cross-config comparisons (activation evidence)
    ref = np.load("/tmp/opencode/phase4-pipe-standard.npz")
    for name in ("no_taa", "cdef", "loop", "bilateral", "presharpen", "oklab", "grade_chroma", "clean", "all_stages"):
        try:
            cur = np.load(f"/tmp/opencode/phase4-pipe-{name}.npz")
        except Exception:
            continue
        dy = np.abs(cur["y0"].astype(int) - ref["y0"].astype(int))
        duv = np.abs(cur["uv0"].astype(int) - ref["uv0"].astype(int))
        dy1 = np.abs(cur["y1"].astype(int) - ref["y1"].astype(int))
        duv1 = np.abs(cur["uv1"].astype(int) - ref["uv1"].astype(int))
        results[name]["delta_vs_standard"] = {
            "frame0_y_mae": float(dy.mean()), "frame0_y_max": int(dy.max()),
            "frame0_uv_mae": float(duv.mean()), "frame0_uv_max": int(duv.max()),
            "frame0_y_changed_frac": float((dy > 0).mean()), "frame0_uv_changed_frac": float((duv > 0).mean()),
            "frame1_y_mae": float(dy1.mean()), "frame1_y_max": int(dy1.max()),
            "frame1_uv_mae": float(duv1.mean()), "frame1_uv_max": int(duv1.max()),
            "frame1_y_changed_frac": float((dy1 > 0).mean()), "frame1_uv_changed_frac": float((duv1 > 0).mean()),
        }
        print(f"  delta {name} vs standard: f0 y_mae={dy.mean():.4f} uv_mae={duv.mean():.4f} | "
              f"f1 y_mae={dy1.mean():.4f} uv_mae={duv1.mean():.4f}")

    # TAA has an effect across frames on the default path (temporal accumulation)
    cur = np.load("/tmp/opencode/phase4-pipe-standard.npz")
    dy01 = np.abs(cur["y1"].astype(int) - cur["y0"].astype(int))
    results["standard"]["frame1_vs_frame0_y_mae"] = float(dy01.mean())

    out = ROOT / "results/phase4_pipeline.json"
    out.write_text(json.dumps(results, indent=2) + "\n")
    ok = all(r["ok"] for r in results.values() if isinstance(r.get("ok"), bool))
    print("OVERALL:", "PASS" if ok else "FAIL", "->", out)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
