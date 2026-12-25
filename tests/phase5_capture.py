#!/usr/bin/env python3
"""Phase 5 integration test: Linux screen-capture fallback + overlay.

Drives the engine with an X11 test window (WM_CLASS chrome) and a synthetic
WebSocket client that speaks the upstream protocol (including the extension's
1 Hz report heartbeat). Mirrors upstream AppCoordinator start/setPageRenders:

  * frames=true/draws=false matches the browser window, prefers page-decoded
    frames for 6 s, then falls back to screen capture and presents the result
    in an override-redirect, input-transparent, always-on-top overlay pinned
    over the video box;
  * decoded frames with draws=false are presented in the overlay immediately
    (no capture), and draws flipping true/false moves presentation between the
    page (LUCE) and the overlay;
  * a window rect move repositions the overlay;
  * comparing hides the overlay and un-comparing restores it;
  * frames=true/draws=true needs no window; 6 s without decoded frames ends
    with "Browser cannot provide decoded frames";
  * an unmatched title reports "Browser window not found";
  * gone tears the session and overlay down;
  * LUCID_SCREEN_CAPTURE=0 disables the fallback with the previous status.

Results -> results/phase5_capture.json. Exit 0 iff all checks pass.
"""
import ctypes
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
sys.path.insert(0, str(Path(__file__).resolve().parent))
from phase2_integration import WSClient, luce_packet  # noqa: E402

PORT, TPORT = 47921, 47922
PORT2, TPORT2 = 47931, 47932
TITLE = "Phase5 Capture Test"
HELPER_SRC = ROOT / "tests/x11_test_window.c"
HELPER_BIN = Path("/tmp/opencode/x11_test_window")
LOG1 = Path("/tmp/opencode/phase5-engine.log")
LOG2 = Path("/tmp/opencode/phase5-engine-disabled.log")
RESULTS = {"checks": {}, "overlay": {}, "pixels": {}, "follow": {}, "pipeline": {}}


def check(name, ok, detail=""):
    RESULTS["checks"][name] = {"pass": bool(ok), "detail": str(detail)}
    print(f"{'PASS' if ok else 'FAIL'} {name} {detail}")


def http_token(port):
    with urllib.request.urlopen(f"http://127.0.0.1:{port}/token", timeout=3) as r:
        return r.status, r.read().decode().strip()


def build_helper():
    HELPER_BIN.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(["gcc", "-O2", "-o", str(HELPER_BIN), str(HELPER_SRC), "-lX11", "-lm"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"helper compile failed: {r.stderr}")


class SafeWS(WSClient):
    """WSClient with a send lock so a heartbeat thread can send reports."""

    def __init__(self, port):
        super().__init__(port)
        self.send_lock = threading.Lock()

    def send_text(self, text):
        with self.send_lock:
            super().send_text(text)

    def send_binary(self, data):
        with self.send_lock:
            super().send_binary(data)


class Heartbeat:
    def __init__(self, ws, period=0.5):
        self.ws = ws
        self.period = period
        self._current = None
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def set(self, message):
        with self._lock:
            self._current = message

    def clear(self):
        with self._lock:
            self._current = None

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=2)

    def _run(self):
        while not self._stop.wait(self.period):
            with self._lock:
                m = self._current
            if m is not None:
                try:
                    self.ws.send_text(json.dumps(m))
                except Exception:
                    return


def xwininfo_tree():
    out = subprocess.run(["xwininfo", "-root", "-tree"], capture_output=True, text=True).stdout
    wins = []
    for line in out.splitlines():
        m = re.match(r'\s+(0x[0-9a-f]+)\s+"([^"]*)":\s+\([^)]*\)\s+(\d+)x(\d+)\+(-?\d+)\+(-?\d+)\s+\+(-?\d+)\+(-?\d+)', line)
        if m:
            wins.append({"id": m.group(1), "title": m.group(2), "w": int(m.group(3)), "h": int(m.group(4)),
                         "x": int(m.group(7)), "y": int(m.group(8))})
        else:
            m2 = re.match(r'\s+(0x[0-9a-f]+)\s+"([^"]*)":\s+\([^)]*\)\s+(\d+)x(\d+)\+(-?\d+)\+(-?\d+)', line)
            if m2:
                wins.append({"id": m2.group(1), "title": m2.group(2), "w": int(m2.group(3)),
                             "h": int(m2.group(4)), "x": int(m2.group(5)), "y": int(m2.group(6))})
    return wins


def window_geometry(wid):
    out = subprocess.run(["xwininfo", "-id", wid], capture_output=True, text=True).stdout
    g = {}
    for key, pat in (("x", r"Absolute upper-left X:\s+(-?\d+)"),
                     ("y", r"Absolute upper-left Y:\s+(-?\d+)"),
                     ("w", r"Width:\s+(\d+)"), ("h", r"Height:\s+(\d+)")):
        m = re.search(pat, out)
        if m:
            g[key] = int(m.group(1))
    g["raw"] = out
    return g


def start_helper():
    proc = subprocess.Popen([str(HELPER_BIN), TITLE, "200", "150", "900", "600",
                             "50", "75", "800", "450"], stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, start_new_session=True, text=True)
    line = proc.stdout.readline().strip()
    if not line.startswith("WINDOW="):
        raise RuntimeError(f"helper did not print window id: {line!r}")
    wid = int(line.split("=", 1)[1], 16)
    time.sleep(0.4)
    geo = window_geometry(f"0x{wid:x}")
    return proc, wid, geo


def find_overlay():
    for w in xwininfo_tree():
        if w["title"] == "lucid-overlay":
            return w
    return None


def overlay_is_visible():
    w = find_overlay()
    return bool(w and overlay_state(w["id"])["viewable"])


def overlay_state(wid):
    out = subprocess.run(["xwininfo", "-id", wid], capture_output=True, text=True).stdout
    return {
        "viewable": "Map State: IsViewable" in out,
        "override_redirect": "Override Redirect State: yes" in out,
        "raw": out,
    }


class X11Probe:
    def __init__(self):
        self.X = ctypes.CDLL("libX11.so.6")
        self.X.XOpenDisplay.restype = ctypes.c_void_p
        self.X.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.X.XGetImage.restype = ctypes.c_void_p
        self.X.XGetImage.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
                                     ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_int]
        self.X.XGetPixel.restype = ctypes.c_ulong
        self.X.XGetPixel.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
        self.X.XFree.argtypes = [ctypes.c_void_p]
        self.dpy = self.X.XOpenDisplay(None)
        if not self.dpy:
            raise RuntimeError("cannot open X display")
        self.Xext = ctypes.CDLL("libXext.so.6")
        self.Xext.XShapeGetRectangles.restype = ctypes.c_void_p
        self.Xext.XShapeGetRectangles.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                                                  ctypes.POINTER(ctypes.c_int),
                                                  ctypes.POINTER(ctypes.c_int)]

    def image_stats(self, wid, w, h):
        img = self.X.XGetImage(self.dpy, int(wid, 16), 0, 0, w, h, ctypes.c_ulong(-1).value, 2)
        if not img:
            return None
        lums = []
        colors = set()
        step = max(1, min(w, h) // 24)
        for y in range(0, h, step):
            for x in range(0, w, step):
                px = self.X.XGetPixel(img, x, y)
                r = (px >> 16) & 0xFF
                g = (px >> 8) & 0xFF
                b = px & 0xFF
                lums.append(0.2126 * r + 0.7152 * g + 0.0722 * b)
                colors.add((r // 16, g // 16, b // 16))
        self.X.XFree(img)
        mean = sum(lums) / len(lums)
        var = sum((v - mean) ** 2 for v in lums) / len(lums)
        return {"samples": len(lums), "mean": mean, "std": var ** 0.5, "colors": len(colors)}

    def input_shape_rects(self, wid):
        n = ctypes.c_int(0)
        ordering = ctypes.c_int(0)
        ptr = self.Xext.XShapeGetRectangles(self.dpy, int(wid, 16), 2, ctypes.byref(n), ctypes.byref(ordering))
        if ptr:
            self.X.XFree(ctypes.c_void_p(ptr))
        return n.value


def engine_log(path=LOG1) -> str:
    try:
        return path.read_text(errors="replace")
    except Exception:
        return ""


def wait_until(pred, timeout, step=0.2):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


def make_report(session, geo, **over):
    rep = {
        "type": "video", "browser": "chrome", "session": session, "title": TITLE,
        "url": "http://127.0.0.1/phase5", "focused": True, "visible": True,
        "screenX": geo["x"], "screenY": geo["y"], "outerWidth": geo["w"], "outerHeight": geo["h"],
        "innerWidth": geo["w"], "innerHeight": geo["h"], "dpr": 1.0,
        "frames": True, "draws": False, "moving": False, "hover": False,
        "cutouts": [], "ts": time.time(),
        "video": {"rect": {"x": 50, "y": 75, "w": 800, "h": 450}, "iw": 640, "ih": 360,
                  "paused": False, "ended": False, "fullscreen": False, "pip": False, "radius": 0},
    }
    for k, v in over.items():
        if k == "video_rect":
            rep["video"]["rect"] = v
        else:
            rep[k] = v
    return rep


def gone_msg(session):
    return {"type": "gone", "browser": "chrome", "session": session, "title": TITLE,
            "visible": False, "frames": False, "draws": False, "moving": False,
            "hover": False, "cutouts": [], "ts": time.time()}


def wait_status(ws, pred, timeout=15.0):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        m = ws.recv_msg(0.25)
        if m and m[0] == 0x1:
            try:
                j = json.loads(m[1])
            except Exception:
                continue
            if j.get("type") == "status":
                last = j
                if pred(j):
                    return j
    return last


def wait_status_with_ack(ws, pred, timeout=15.0):
    """Wait for a status while recording whether any binary LUCE arrived."""
    end = time.time() + timeout
    last = None
    luce = False
    while time.time() < end:
        m = ws.recv_msg(0.25)
        if not m:
            continue
        if m[0] == 0x2 and len(m[1]) >= 8 and m[1][:4] == b"LUCE":
            luce = True
            continue
        if m[0] != 0x1:
            continue
        try:
            j = json.loads(m[1])
        except Exception:
            continue
        if j.get("type") == "status":
            last = j
            if pred(j):
                return last, luce
    return last, luce


def start_engine(port, tport, log_path, extra_env=None):
    env = dict(os.environ, LUCID_EPHEMERAL="1", LUCID_BRIDGE_PORT=str(port),
               LUCID_TOKEN_PORT=str(tport))
    if extra_env:
        env.update(extra_env)
    f = open(log_path, "wb")
    proc = subprocess.Popen([str(ROOT / "build/clarit-engine")], cwd=str(ROOT), env=env,
                            stdout=f, stderr=subprocess.STDOUT)
    token = None
    for _ in range(160):
        try:
            st, token = http_token(tport)
            if st == 200 and token:
                break
        except Exception:
            pass
        time.sleep(0.2)
    return proc, token, f


def stop_proc(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


def main():
    build_helper()
    subprocess.run(["pkill", "-x", "x11_test_window"], capture_output=True)
    subprocess.run(["pkill", "-x", "clarit-engine"], capture_output=True)
    time.sleep(0.3)
    helper_proc, helper_wid, geo = start_helper()
    winx, winy, winw, winh = geo["x"], geo["y"], geo["w"], geo["h"]
    RESULTS["window"] = geo

    proc, token, logf = start_engine(PORT, TPORT, LOG1)
    proc2 = None
    hb = None
    ws = None
    try:
        if not token:
            check("engine_started", False, LOG1.read_text(errors="replace")[-1000:])
            return 1
        check("engine_started", True)
        probe = X11Probe()

        ws = SafeWS(PORT)
        ws.send_text(json.dumps({"type": "hello", "token": token}))
        hb = Heartbeat(ws)

        # ---- Session A: window matched, draws=false, no decoded frames -> 6 s fallback
        session = "phase5-capture-0001"
        ws.send_text(json.dumps({"type": "attach", "session": session}))
        rep = make_report(session, geo, frames=True, draws=False)
        hb.set(rep)
        ws.send_text(json.dumps(rep))
        st = wait_status(ws, lambda j: j.get("activeSession") == session, 10)
        check("window_matched_session_admitted", bool(st and st.get("activeSession") == session),
              f"status={st.get('status') if st else None}")
        check("log_window_matched", "(window matched)" in engine_log())

        t_capture0 = time.time()
        ov = wait_until(lambda: find_overlay(), 12)
        took = time.time() - t_capture0
        expected_overlay = (winx + 50, winy + 75, 800, 450)
        check("six_second_fallback_overlay", ov is not None and 5.0 <= took <= 9.5,
              f"seconds={took:.1f} expected={expected_overlay} got={ov}")
        check("log_six_second_fallback", "no decoded frames after 6 s; falling back to screen capture" in engine_log())
        check("overlay_exists_at_video_box",
              bool(ov and (ov["x"], ov["y"], ov["w"], ov["h"]) == expected_overlay),
              f"expected={expected_overlay} got={ov}")
        if ov:
            stt = overlay_state(ov["id"])
            check("overlay_viewable", stt["viewable"])
            check("overlay_override_redirect", stt["override_redirect"])
            n = probe.input_shape_rects(ov["id"])
            check("overlay_input_transparent", n == 0, f"input_shape_rects={n}")
            # Poll like every other overlay check: on XWayland the freshly
            # mapped overlay can be sampled before the compositor has
            # realized it / the first shm put has landed, which reads black
            # for up to ~1 s even though frames are flowing. The assertion
            # below is unchanged: it still fails if enhanced capture pixels
            # never appear.
            def _enhanced_pixels():
                st = probe.image_stats(ov["id"], ov["w"], ov["h"])
                if st and st["std"] > 2.0 and st["mean"] > 5.0 and st["colors"] > 4:
                    return st
                return None
            stats = wait_until(_enhanced_pixels, 6) or probe.image_stats(ov["id"], ov["w"], ov["h"])
            RESULTS["overlay"] = {**ov, **stt, "pixels": stats}
            okpix = bool(stats and stats["std"] > 2.0 and stats["mean"] > 5.0 and stats["colors"] > 4)
            check("overlay_pixels_enhanced", okpix, stats)
        st = wait_status(ws, lambda j: j.get("enhancing") and (j.get("outputFPS") or 0) >= 5, 10)
        ok = bool(st and st.get("enhancing") and (st.get("outputFPS") or 0) >= 5)
        check("capture_session_enhancing", ok, f"status={st.get('status') if st else None} "
              f"outFPS={st.get('outputFPS') if st else None}")
        if st:
            RESULTS["pipeline"] = {"outputFPS": st.get("outputFPS"),
                                   "processingMs": st.get("processingMilliseconds"),
                                   "outputWidth": st.get("outputWidth"),
                                   "outputHeight": st.get("outputHeight")}

        # Follow: move the video rect within the window.
        rep2 = make_report(session, geo, frames=True, draws=False, video_rect={"x": 20, "y": 40, "w": 800, "h": 450})
        hb.set(rep2)
        ws.send_text(json.dumps(rep2))
        exp2 = (winx + 20, winy + 40, 800, 450)
        ov2 = wait_until(lambda: (lambda w: w if w and (w["x"], w["y"], w["w"], w["h"]) == exp2 else None)(find_overlay()), 5)
        check("overlay_follows_video_rect", ov2 is not None, f"expected={exp2} got={ov2}")
        RESULTS["follow"] = {"expected": exp2, "got": ov2}

        # Comparing hides the overlay; un-comparing restores it.
        ws.send_text(json.dumps({"type": "control", "comparing": True}))
        hidden = wait_until(lambda: (lambda w: w if (w is None or not overlay_state(w["id"])["viewable"]) else None)(find_overlay()), 5)
        check("comparing_hides_overlay", hidden is not None)
        ws.send_text(json.dumps({"type": "control", "comparing": False}))
        shown = wait_until(lambda: (lambda w: w if w and overlay_state(w["id"])["viewable"] else None)(find_overlay()), 5)
        check("uncomparing_restores_overlay", shown is not None)

        # Gone tears the session/overlay down.
        hb.clear()
        ws.send_text(json.dumps(gone_msg(session)))
        check("gone_stops_overlay", wait_until(lambda: find_overlay() is None, 6))
        session_end = wait_status(ws, lambda j: j.get("activeSession") != session, 6)
        check("gone_stops_session", bool(session_end and session_end.get("activeSession") != session),
              f"active={session_end.get('activeSession') if session_end else None}")

        # ---- Session B: decoded frames with draws=false -> overlay immediately;
        #        draws=true -> LUCE to page + overlay hidden; back to false -> overlay.
        sessionB = "phase5-overlay-0002"
        ws.send_text(json.dumps({"type": "attach", "session": sessionB}))
        repB = make_report(sessionB, geo, frames=True, draws=False)
        hb.set(repB)
        ws.send_text(json.dumps(repB))
        stB = wait_status(ws, lambda j: j.get("activeSession") == sessionB, 10)
        check("decoded_overlay_session_admitted", bool(stB and stB.get("activeSession") == sessionB))
        fallback_count_before = engine_log().count("no decoded frames after 6 s")
        now_ms = int(time.time() * 1000)
        for i in range(3):
            ws.send_binary(luce_packet(sessionB, i + 1, (i + 1) * 33_333, now_ms + i * 33))
            time.sleep(0.06)
        t0 = time.time()
        ovB = wait_until(lambda: find_overlay(), 4)
        tookB = time.time() - t0
        check("decoded_frames_overlay_immediate", ovB is not None and tookB < 3.0,
              f"seconds={tookB:.1f} overlay={ovB}")
        check("decoded_frames_no_capture_fallback",
              engine_log().count("no decoded frames after 6 s") == fallback_count_before)
        if ovB:
            statsB = probe.image_stats(ovB["id"], ovB["w"], ovB["h"])
            RESULTS["pixels"] = statsB
            check("decoded_overlay_pixels", bool(statsB and statsB["std"] > 2.0 and statsB["colors"] > 4), statsB)

        # Decoded-source overlay stale watchdog (no capture thread is running
        # in this session): a stalled enhanced stream must hide the overlay
        # after 400 ms, and a new frame must bring it back.
        check("stale_decoded_overlay_initially_visible", overlay_is_visible())
        stale_hidden = wait_until(lambda: not overlay_is_visible(), 3)
        check("stale_overlay_hides_decoded_source", stale_hidden)
        ws.send_binary(luce_packet(sessionB, 30, 30 * 33_333, now_ms + 500))
        restored = wait_until(overlay_is_visible, 3)
        check("decoded_overlay_restores_after_stale", restored)

        # Page starts drawing: overlay hides and enhanced frames go back to the page (LUCE).
        hb.set(make_report(sessionB, geo, frames=True, draws=True))
        ws.send_text(json.dumps(make_report(sessionB, geo, frames=True, draws=True)))
        hiddenB = wait_until(lambda: (lambda w: w if (w is None or not overlay_state(w["id"])["viewable"]) else None)(find_overlay()), 5)
        check("page_drawing_hides_overlay", hiddenB is not None)
        check("log_page_drawing",
              bool(wait_until(lambda: "page is drawing the enhanced frames" in engine_log(), 3)))
        got_luce = False
        for i in range(3):
            ws.send_binary(luce_packet(sessionB, 10 + i, (10 + i) * 33_333, now_ms + 1000 + i * 33))
            m = ws.recv_msg(2.0)
            deadline = time.time() + 4
            while m is not None and time.time() < deadline:
                if m[0] == 0x2 and m[1][:4] == b"LUCE":
                    got_luce = True
                    break
                m = ws.recv_msg(0.5)
            if got_luce:
                break
        check("page_drawing_receives_luce", got_luce)

        hb.set(make_report(sessionB, geo, frames=True, draws=False))
        ws.send_text(json.dumps(make_report(sessionB, geo, frames=True, draws=False)))
        check("log_overlay_fallback",
              bool(wait_until(lambda: "falling back to the overlay window" in engine_log(), 3)))
        for i in range(2):
            ws.send_binary(luce_packet(sessionB, 20 + i, (20 + i) * 33_333, now_ms + 2000 + i * 33))
            time.sleep(0.05)
        ovB2 = wait_until(lambda: (lambda w: w if w and overlay_state(w["id"])["viewable"] else None)(find_overlay()), 5)
        check("page_stopped_drawing_restores_overlay", ovB2 is not None)
        hb.clear()
        ws.send_text(json.dumps(gone_msg(sessionB)))
        check("overlayB_gone", wait_until(lambda: find_overlay() is None, 6))
        wait_status(ws, lambda j: j.get("activeSession") != sessionB, 5)

        # ---- Session C: decoded+drawn needs no window; 6 s no frames ends it.
        sessionC = "phase5-decoded-0003"
        ws.send_text(json.dumps({"type": "attach", "session": sessionC}))
        repC = make_report(sessionC, geo, title="No Such Browser Window 12345", frames=True, draws=True)
        hb.set(repC)
        ws.send_text(json.dumps(repC))
        stC = wait_status(ws, lambda j: j.get("activeSession") == sessionC, 10)
        check("decoded_drawn_needs_no_window", bool(stC and stC.get("activeSession") == sessionC))
        check("log_page_decoded", "(page-decoded)" in engine_log())
        endedC = wait_until(lambda: "stopped: Browser cannot provide decoded frames" in engine_log(), 12)
        check("decoded_path_six_second_timeout", bool(endedC))
        hb.clear()
        ws.send_text(json.dumps(gone_msg(sessionC)))
        time.sleep(0.3)

        # ---- Unmatched title with window matching needed -> "Browser window not found".
        sessionD = "phase5-notfound-0004"
        ws.send_text(json.dumps({"type": "attach", "session": sessionD}))
        repD = make_report(sessionD, geo, title="Definitely Not A Window Title 98765", frames=True, draws=False)
        hb.set(repD)
        ws.send_text(json.dumps(repD))
        stD = wait_status(ws, lambda j: j.get("status") == "Browser window not found", 8)
        check("unmatched_window_status", bool(stD and stD.get("status") == "Browser window not found" and
                                              not stD.get("activeSession")),
              f"status={stD.get('status') if stD else None} active={stD.get('activeSession') if stD else None}")
        hb.clear()
        ws.send_text(json.dumps(gone_msg(sessionD)))
        hb.stop()
        ws.close()
        time.sleep(0.5)

        # ---- Disabled fallback (LUCID_SCREEN_CAPTURE=0) keeps previous behaviour.
        proc2, token2, f2 = start_engine(PORT2, TPORT2, LOG2, {"LUCID_SCREEN_CAPTURE": "0"})
        check("engine2_started", bool(token2))
        if token2:
            ws2 = SafeWS(PORT2)
            ws2.send_text(json.dumps({"type": "hello", "token": token2}))
            session3 = "phase5-disabled-0005"
            ws2.send_text(json.dumps({"type": "attach", "session": session3}))
            ws2.send_text(json.dumps(make_report(session3, geo, frames=True, draws=False)))
            st3 = wait_status(ws2, lambda j: j.get("status") == "Browser cannot provide decoded frames", 8)
            check("disabled_fallback_status",
                  bool(st3 and st3.get("status") == "Browser cannot provide decoded frames" and
                       not st3.get("activeSession")),
                  f"status={st3.get('status') if st3 else None} active={st3.get('activeSession') if st3 else None}")
            check("disabled_fallback_no_overlay", find_overlay() is None)
            log2 = engine_log(LOG2)
            check("disabled_fallback_logged", "no screen capture fallback" in log2)
            ws2.close()
    finally:
        if hb is not None:
            hb.stop()
        if ws is not None:
            try:
                ws.close()
            except Exception:
                pass
        stop_proc(proc)
        if proc2 is not None:
            stop_proc(proc2)
        try:
            logf.close()
        except Exception:
            pass
        try:
            os.killpg(os.getpgid(helper_proc.pid), signal.SIGTERM)
        except Exception:
            pass
        try:
            helper_proc.wait(timeout=3)
        except Exception:
            helper_proc.kill()

    out = ROOT / "results/phase5_capture.json"
    out.write_text(json.dumps(RESULTS, indent=2) + "\n")
    passed = all(c["pass"] for c in RESULTS["checks"].values())
    print(f"OVERALL: {'PASS' if passed else 'FAIL'} -> {out}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
