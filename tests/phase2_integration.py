#!/usr/bin/env python3
"""Phase 2 integration test: synthetic WebSocket client speaking the exact
upstream protocol against lucid-engine on ephemeral ports.

Checks: token Origin rules, bad-token drop, hello+attach, video report ->
status with activeSession, LUCF frame -> accepted + LUCE enhanced NV12 back,
presented ack, malformed frame tolerance, disconnect resilience.
Results -> results/phase2_integration.json. Exit 0 iff all checks pass.
"""
import base64
import hashlib
import json
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.request
import urllib.error
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BRIDGE_PORT = 47911
TOKEN_PORT = 47912
RESULTS = {"checks": {}}


def check(name, ok, detail=""):
    RESULTS["checks"][name] = {"pass": bool(ok), "detail": detail}
    print(f"{'PASS' if ok else 'FAIL'} {name} {detail}")


def http_token(origin=None):
    req = urllib.request.Request(f"http://127.0.0.1:{TOKEN_PORT}/token")
    if origin is not None:
        req.add_header("Origin", origin)
    try:
        with urllib.request.urlopen(req, timeout=3) as r:
            return r.status, r.read().decode().strip()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode().strip()


class WSClient:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.settimeout(0.5)
        self.buf = b""
        key = base64.b64encode(os.urandom(16)).decode()
        req = (f"GET / HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\n"
               f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n")
        self.sock.sendall(req.encode())
        resp = b""
        while b"\r\n\r\n" not in resp:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("closed during handshake")
            resp += chunk
        head, _, rest = resp.partition(b"\r\n\r\n")
        assert b"101" in head.splitlines()[0], head
        expect = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        assert expect.encode() in head, head
        self.buf = rest
        self.closed = False

    def _send(self, opcode, payload: bytes):
        mask = os.urandom(4)
        n = len(payload)
        hdr = bytes([0x80 | opcode])
        if n < 126:
            hdr += bytes([0x80 | n])
        elif n < 65536:
            hdr += bytes([0x80 | 126]) + struct.pack(">H", n)
        else:
            hdr += bytes([0x80 | 127]) + struct.pack(">Q", n)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self.sock.sendall(hdr + mask + masked)

    def send_text(self, text):
        self._send(0x1, text.encode())

    def send_binary(self, data: bytes):
        self._send(0x2, data)

    def _fill(self, timeout_s):
        self.sock.settimeout(timeout_s)
        try:
            chunk = self.sock.recv(262144)
        except socket.timeout:
            return False
        if not chunk:
            self.closed = True
            return False
        self.buf += chunk
        return True

    def recv_msg(self, timeout_s=5.0):
        """Return (opcode, payload bytes) or None on timeout; sets closed on EOF/close frame."""
        deadline = time.time() + timeout_s
        while True:
            if len(self.buf) >= 2:
                b0, b1 = self.buf[0], self.buf[1]
                opcode = b0 & 0x0F
                ln = b1 & 0x7F
                hdr = 2
                if ln == 126:
                    if len(self.buf) < 4:
                        pass
                    else:
                        ln = struct.unpack(">H", self.buf[2:4])[0]; hdr = 4
                elif ln == 127:
                    if len(self.buf) < 10:
                        pass
                    else:
                        ln = struct.unpack(">Q", self.buf[2:10])[0]; hdr = 10
                if ln != 126 and ln != 127 or len(self.buf) >= hdr:
                    if len(self.buf) >= hdr + ln:
                        payload = self.buf[hdr:hdr + ln]
                        self.buf = self.buf[hdr + ln:]
                        if opcode == 0x8:
                            self.closed = True
                        return opcode, payload
            if time.time() > deadline:
                return None
            if not self._fill(0.25) and self.closed:
                return None

    def wait_for(self, pred, timeout_s=8.0):
        deadline = time.time() + timeout_s
        seen = []
        while time.time() < deadline:
            m = self.recv_msg(timeout_s=max(0.1, deadline - time.time()))
            if m is None:
                if self.closed:
                    break
                continue
            seen.append(m)
            r = pred(m)
            if r is not None:
                return r, seen
        return None, seen

    def close(self):
        try:
            self._send(0x8, b"")
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


def luce_packet(session, seq, ts_us, capture_ms, w=640, h=360):
    y = bytes(((x + yy) & 0xFF) for yy in range(h) for x in range(w))
    uv = bytes([128]) * (w * (h // 2))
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
    return bytes(head) + y + uv


def main():
    env = dict(os.environ)
    env.update({"LUCID_EPHEMERAL": "1", "LUCID_BRIDGE_PORT": str(BRIDGE_PORT),
                "LUCID_TOKEN_PORT": str(TOKEN_PORT)})
    proc = subprocess.Popen([str(ROOT / "build/clarit-engine")], cwd=str(ROOT), env=env,
                            stdout=open("/tmp/opencode/phase2-engine.log", "wb"), stderr=subprocess.STDOUT)
    try:
        # wait for token endpoint
        token = None
        for _ in range(60):
            try:
                st, token = http_token("chrome-extension://abcdefghijklmnopabcdefghijklmnop")
                if st == 200 and token:
                    break
            except Exception:
                pass
            time.sleep(0.25)
        check("token_extension_origin", bool(token) and len(token) == 64, f"len={len(token or '')}")
        st, _ = http_token("https://example.com")
        check("token_https_origin_403", st == 403, f"status={st}")
        st, _ = http_token("null")
        check("token_null_origin_403", st == 403, f"status={st}")
        st, tok2 = http_token(None)
        check("token_missing_origin_allowed", st == 200 and tok2 == token, f"status={st}")
        if not token:
            print("FATAL: no token; engine log:\n", Path("/tmp/opencode/phase2-engine.log").read_text()[-3000:])
            return 1

        # bad token dropped
        bad = WSClient(BRIDGE_PORT)
        bad.send_text(json.dumps({"type": "hello", "token": "0" * 64}))
        deadline = time.time() + 4
        dropped = False
        while time.time() < deadline:
            m = bad.recv_msg(0.5)
            if bad.closed:
                dropped = True
                break
        check("bad_token_dropped", dropped)
        bad.close()

        ws = WSClient(BRIDGE_PORT)
        ws.send_text(json.dumps({"type": "hello", "token": token}))
        session = "phase2-test-session-0001"
        ws.send_text(json.dumps({"type": "attach", "session": session}))
        report = {
            "type": "video", "browser": "chrome", "session": session, "title": "Phase2 Test",
            "url": "http://127.0.0.1/test", "focused": True, "visible": True,
            "screenX": 0, "screenY": 0, "outerWidth": 1600, "outerHeight": 1000,
            "innerWidth": 1600, "innerHeight": 950, "dpr": 1.0,
            "frames": True, "draws": True, "moving": False, "hover": False, "cutouts": [], "ts": 12345.0,
            "video": {"rect": {"x": 100, "y": 100, "w": 1280, "h": 720}, "iw": 640, "ih": 360,
                      "paused": False, "ended": False, "fullscreen": False, "pip": False, "radius": 0},
        }
        ws.send_text(json.dumps(report))

        def is_admitting_status(m):
            if m[0] != 0x1:
                return None
            try:
                j = json.loads(m[1])
            except Exception:
                return None
            if j.get("type") == "status" and j.get("activeSession") == session and j.get("enabled"):
                return j
            return None

        status, _seen = ws.wait_for(is_admitting_status, 10)
        check("status_admits_session", status is not None,
              f"status={status.get('status') if status else None} captureInterval={status.get('captureIntervalMilliseconds') if status else None}")

        now_ms = int(time.time() * 1000)
        pkt = luce_packet(session, 1, 1_000_000, now_ms)
        t0 = time.time()
        ws.send_binary(pkt)

        def is_luce(m):
            if m[0] != 0x2:
                return None
            data = m[1]
            if len(data) < 8 or struct.unpack(">I", data[:4])[0] != 0x4C554345:
                return None
            hl = struct.unpack(">I", data[4:8])[0]
            hdr = json.loads(data[8:8 + hl])
            return (hdr, data)

        luce, seen = ws.wait_for(is_luce, 15)
        lat = (time.time() - t0) * 1000 if luce else None
        ok = bool(luce) and luce[0].get("w") == 1280 and luce[0].get("h") == 720 and \
            len(luce[1]) == 8 + struct.unpack(">I", luce[1][4:8])[0] + 1280 * 720 * 3 // 2
        check("enhanced_luce_returned", ok, f"latency_ms={lat:.1f}" if lat else "no LUCE")
        if luce:
            RESULTS["luce_header"] = luce[0]
            RESULTS["luce_latency_ms"] = lat
        accepted = any(m[0] == 0x1 and b'"accepted"' in m[1] for m in seen)
        check("accepted_ack", accepted)

        # second frame + presented ack
        ws.send_binary(luce_packet(session, 2, 1_033_333, int(time.time() * 1000)))
        luce2, _ = ws.wait_for(is_luce, 15)
        check("second_frame_enhanced", luce2 is not None)
        ws.send_text(json.dumps({"type": "presented", "session": session, "seq": 2, "latencyMilliseconds": 12.5}))
        time.sleep(1.2)

        # malformed binary tolerated
        ws.send_binary(b"XXXX\x00\x00\x00\x00garbage")
        time.sleep(0.5)
        check("engine_alive_after_garbage", proc.poll() is None)
        ws.close()
        time.sleep(0.5)
        st, _ = http_token(None)
        check("engine_alive_after_disconnect", st == 200 and proc.poll() is None)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
    out = ROOT / "results/phase2_integration.json"
    out.write_text(json.dumps(RESULTS, indent=2) + "\n")
    passed = all(c["pass"] for c in RESULTS["checks"].values())
    print(f"OVERALL: {'PASS' if passed else 'FAIL'} -> {out}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
