// Real-browser Phases 2–5 E2E driver (CDP).
//
// Self-contained: starts the fixture HTTP server, lucid-engine, and a fresh
// headed Chrome, loads the UNMODIFIED upstream extension via CDP
// Extensions.loadUnpacked, verifies each readiness step, waits for decoded
// frames and a changing surface canvas, then saves evidence. All owned
// processes are cleaned up. The canonical screenshot is only replaced on a
// fully successful run; failures never overwrite it.
import { spawn, execFileSync } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const FIXTURE_DIR = path.join(ROOT, "tests/extension-fixture");
const EXTENSION_DIR = process.env.CLARIT_EXTENSION_DIR
  ? path.resolve(process.env.CLARIT_EXTENSION_DIR)
  : path.join(ROOT, "upstream/BrowserExtension");
const ENGINE_BIN = process.env.CLARIT_ENGINE_BIN
  ? path.resolve(process.env.CLARIT_ENGINE_BIN)
  : path.join(ROOT, "build/clarit-engine");
const RES = process.argv[2] || "480";
const TIMEOUT_S = Number(process.argv[3] || 35);
const EXPECTED_EXTENSION_ID = process.env.CLARIT_EXPECTED_EXTENSION_ID || "naoomecfeklkgnakkadbddgalpoaafib";
const STAMP = `${process.pid}-${Date.now()}`;
const PROFILE_DIR = process.env.CLARIT_E2E_PROFILE || `/tmp/opencode/phase55-e2e-chrome-${STAMP}`;
const ENGINE_LOG = process.env.CLARIT_E2E_ENGINE_LOG || "/tmp/opencode/phase55-e2e-engine.log";
const CHROME_LOG = process.env.CLARIT_E2E_CHROME_LOG || "/tmp/opencode/phase55-e2e-chrome.log";
const SCREENSHOT = process.env.CLARIT_E2E_SCREENSHOT
  ? path.resolve(process.env.CLARIT_E2E_SCREENSHOT)
  : path.join(ROOT, "results/phase2_extension.png");
const RESULT_PATH = process.env.CLARIT_E2E_RESULT
  ? path.resolve(process.env.CLARIT_E2E_RESULT)
  : path.join(ROOT, "results/phase55_e2e.json");
const EXTENDED_CHECKS = process.env.CLARIT_PHASE4_EXTENDED === "1";
const SERVER_PORT = 8799;
const BRIDGE_PORT = 47811;
const TOKEN_PORT = 47812;
const CDP_PORT = 9222;
const EXPECTED_ID = EXPECTED_EXTENSION_ID;
const RES_MAP = {
  "480": { inW: 480, inH: 270, outW: 960, outH: 540 },
  "640": { inW: 640, inH: 360, outW: 1280, outH: 720 },
};
const EXPECT = RES_MAP[RES] || { inW: 480, inH: 270, outW: 960, outH: 540 };

const checks = [];
const result = { res: RES, timeoutSeconds: TIMEOUT_S, startedAt: new Date().toISOString(), checks };
let engine = null, chrome = null, engineLogFd = null, chromeLogFd = null;
let httpServer = null, browserWs = null, pageWs = null, surfaceWs = null, observerWs = null;
let cleanupDone = false;
let succeeded = false;

function log(msg) { process.stdout.write(`[e2e] ${msg}\n`); }

function check(name, ok, detail = "") {
  const entry = { name, pass: Boolean(ok), detail: String(detail) };
  checks.push(entry);
  log(`${entry.pass ? "PASS" : "FAIL"} ${name}${detail ? `: ${entry.detail}` : ""}`);
  if (!entry.pass) throw new Error(`${name}${detail ? `: ${detail}` : ""}`);
  return entry;
}

function sleep(ms) { return new Promise((resolve) => setTimeout(resolve, ms)); }

function readTail(file, n = 3000) {
  try { return fs.readFileSync(file, "utf8").slice(-n); } catch { return ""; }
}

function portFree(port) {
  return new Promise((resolve) => {
    const srv = net.createServer();
    srv.once("error", () => resolve(false));
    srv.once("listening", () => srv.close(() => resolve(true)));
    srv.listen(port, "127.0.0.1");
  });
}

async function waitFor(fn, timeoutMs, intervalMs = 250, label = "condition") {
  const deadline = Date.now() + timeoutMs;
  let last;
  while (Date.now() < deadline) {
    try {
      last = await fn();
      if (last) return last;
    } catch (e) {
      last = e;
    }
    await sleep(intervalMs);
  }
  throw new Error(`timeout waiting for ${label}: ${last instanceof Error ? last.message : String(last ?? "")}`);
}

function startFixtureServer() {
  const mime = new Map([
    [".html", "text/html; charset=utf-8"],
    [".js", "text/javascript; charset=utf-8"],
    [".mp4", "video/mp4"],
    [".json", "application/json"],
  ]);
  const requests = [];
  const server = http.createServer((req, res) => {
    requests.push({ method: req.method, url: req.url });
    let rel;
    try {
      const u = new URL(req.url, `http://127.0.0.1:${SERVER_PORT}`);
      rel = decodeURIComponent(u.pathname);
    } catch {
      res.writeHead(400); res.end("bad request"); return;
    }
    if (rel === "/" || rel === "") rel = "/index.html";
    const file = path.resolve(FIXTURE_DIR, `.${rel}`);
    if (!file.startsWith(FIXTURE_DIR + path.sep)) { res.writeHead(403); res.end("forbidden"); return; }
    let st;
    try { st = fs.statSync(file); } catch { res.writeHead(404); res.end("not found"); return; }
    if (!st.isFile()) { res.writeHead(404); res.end("not found"); return; }
    const type = mime.get(path.extname(file)) || "application/octet-stream";
    const range = req.headers.range;
    if (range) {
      const m = /^bytes=(\d*)-(\d*)$/.exec(range);
      if (m) {
        let start = m[1] === "" ? 0 : Number(m[1]);
        let end = m[2] === "" ? st.size - 1 : Number(m[2]);
        if (m[1] === "" && m[2] !== "") { start = Math.max(0, st.size - Number(m[2])); end = st.size - 1; }
        if (!Number.isFinite(start) || !Number.isFinite(end)) { res.writeHead(416); res.end(); return; }
        start = Math.max(0, Math.min(start, st.size - 1));
        end = Math.max(start, Math.min(end, st.size - 1));
        res.writeHead(206, {
          "Content-Type": type,
          "Content-Length": String(end - start + 1),
          "Content-Range": `bytes ${start}-${end}/${st.size}`,
          "Accept-Ranges": "bytes",
          "Cache-Control": "no-store",
        });
        if (req.method === "HEAD") { res.end(); return; }
        fs.createReadStream(file, { start, end }).pipe(res);
        return;
      }
    }
    res.writeHead(200, {
      "Content-Type": type,
      "Content-Length": String(st.size),
      "Accept-Ranges": "bytes",
      "Cache-Control": "no-store",
    });
    if (req.method === "HEAD") { res.end(); return; }
    fs.createReadStream(file).pipe(res);
  });
  server.requests = requests;
  return new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(SERVER_PORT, "127.0.0.1", () => resolve(server));
  });
}

async function httpGet(url, timeoutMs = 3000) {
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), timeoutMs);
  try {
    const r = await fetch(url, { signal: ctl.signal, cache: "no-store" });
    const text = await r.text();
    return { status: r.status, text };
  } finally {
    clearTimeout(timer);
  }
}

function startEngine() {
  const fd = fs.openSync(ENGINE_LOG, "w");
  engineLogFd = fd;
  // Calibrated mode by default (respects LUCID_EPHEMERAL only if externally set).
  const env = { ...process.env, LUCID_DEBUG: "1",
    LUCID_BRIDGE_PORT: String(BRIDGE_PORT), LUCID_TOKEN_PORT: String(TOKEN_PORT) };
  const child = spawn(ENGINE_BIN, [], {
    cwd: ROOT, env, detached: true, stdio: ["ignore", fd, fd],
  });
  child.once("error", () => {});
  return child;
}

function startChrome() {
  fs.rmSync(PROFILE_DIR, { recursive: true, force: true });
  const fd = fs.openSync(CHROME_LOG, "w");
  chromeLogFd = fd;
  const args = [
    `--remote-debugging-port=${CDP_PORT}`,
    `--user-data-dir=${PROFILE_DIR}`,
    "--no-first-run",
    "--disable-dev-shm-usage",
    "--window-size=1400,900",
    "about:blank",
  ];
  const child = spawn("google-chrome", args, {
    cwd: ROOT, detached: true, stdio: ["ignore", fd, fd],
  });
  child.once("error", () => {});
  return child;
}

class Cdp {
  constructor(url, label) {
    this.label = label;
    this.nextId = 1;
    this.pending = new Map();
    this.events = [];
    this.ws = new WebSocket(url);
    this.opened = new Promise((resolve, reject) => {
      this.ws.onopen = resolve;
      this.ws.onerror = () => reject(new Error(`${label} WebSocket error`));
    });
    this.ws.onmessage = (ev) => {
      let m;
      try { m = JSON.parse(ev.data); } catch { return; }
      if (m.id && this.pending.has(m.id)) {
        const { resolve, reject } = this.pending.get(m.id);
        this.pending.delete(m.id);
        if (m.error) reject(new Error(`${label} CDP ${m.error.message || JSON.stringify(m.error)}`));
        else resolve(m.result || {});
      } else if (m.method) {
        this.events.push(m);
        if (this.events.length > 200) this.events.shift();
      }
    };
  }
  async send(method, params = {}, sessionId) {
    await this.opened;
    const mid = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(mid);
        reject(new Error(`${this.label} CDP timeout: ${method}`));
      }, 10000);
      this.pending.set(mid, {
        resolve: (v) => { clearTimeout(timer); resolve(v); },
        reject: (e) => { clearTimeout(timer); reject(e); },
      });
      try {
        this.ws.send(JSON.stringify({ id: mid, method, params, ...(sessionId ? { sessionId } : {}) }));
      } catch (e) {
        clearTimeout(timer); this.pending.delete(mid); reject(e);
      }
    });
  }
  close() {
    try { this.ws.close(); } catch {}
  }
}

function killGroup(child, signal = "SIGTERM") {
  if (!child || child.exitCode !== null) return;
  try { process.kill(-child.pid, signal); } catch {}
  try { child.kill(signal); } catch {}
}

async function cleanup() {
  if (cleanupDone) return;
  cleanupDone = true;
  for (const c of [observerWs, surfaceWs, pageWs, browserWs]) {
    try { c?.close(); } catch {}
  }
  for (const p of [chrome, engine]) {
    if (!p) continue;
    killGroup(p, "SIGTERM");
  }
  await sleep(500);
  for (const p of [chrome, engine]) {
    if (!p) continue;
    if (p.exitCode === null) killGroup(p, "SIGKILL");
  }
  if (httpServer) {
    await new Promise((resolve) => httpServer.close(() => resolve()));
  }
  for (const fd of [engineLogFd, chromeLogFd]) {
    if (fd !== null) { try { fs.closeSync(fd); } catch {} }
  }
  try { fs.rmSync(PROFILE_DIR, { recursive: true, force: true }); } catch {}
}

for (const sig of ["SIGINT", "SIGTERM"]) {
  process.on(sig, async () => {
    await cleanup();
    process.exit(130);
  });
}

async function main() {
  result.engineLog = ENGINE_LOG;
  result.chromeLog = CHROME_LOG;
  result.checks = checks;

  check("build_binary_present", fs.existsSync(ENGINE_BIN), ENGINE_BIN);
  check("fixture_directory_present", fs.existsSync(path.join(FIXTURE_DIR, "index.html")), FIXTURE_DIR);
  check("extension_directory_present", fs.existsSync(path.join(EXTENSION_DIR, "manifest.json")), EXTENSION_DIR);
  check("port_8799_free", await portFree(SERVER_PORT), `port=${SERVER_PORT}`);
  check("port_9222_free", await portFree(CDP_PORT), `port=${CDP_PORT}`);
  check("port_47811_free", await portFree(BRIDGE_PORT), `port=${BRIDGE_PORT}`);
  check("port_47812_free", await portFree(TOKEN_PORT), `port=${TOKEN_PORT}`);

  httpServer = await startFixtureServer();
  check("fixture_server_started", Boolean(httpServer.listening), `port=${SERVER_PORT}`);
  const rootResp = await httpGet(`http://127.0.0.1:${SERVER_PORT}/`);
  check("fixture_http_ready", rootResp.status === 200 && rootResp.text.includes("window.__probe"),
    `status=${rootResp.status} bytes=${rootResp.text.length}`);

  engine = startEngine();
  const tokenResp = await waitFor(async () => {
    if (engine.exitCode !== null) throw new Error(`engine exited rc=${engine.exitCode}\n${readTail(ENGINE_LOG)}`);
    const r = await httpGet(`http://127.0.0.1:${TOKEN_PORT}/token`);
    return r.status === 200 && r.text.trim().length === 64 ? r : null;
  }, 20000, 250, "engine token endpoint");
  const token = tokenResp.text.trim();
  result.tokenLength = token.length;
  check("engine_token_ready", /^[0-9a-f]{64}$/.test(token), `len=${token.length}`);
  const engineReady = await waitFor(() => readTail(ENGINE_LOG, 8000).includes("clarit-engine ready"), 10000, 200, "engine ready log");
  check("engine_ready_log", Boolean(engineReady));
  if (process.env.LUCID_EPHEMERAL !== "1") {
    const calReady = await waitFor(() => {
      const t = readTail(ENGINE_LOG, 16000);
      return /device calibration (loaded|measured and saved)/.test(t) ? t : null;
    }, 45000, 300, "device calibration ready");
    const calLine = (calReady.match(/\[clarit-engine\] device calibration .*$/m) || [""])[0];
    result.calibrationMode = "calibrated";
    check("calibrated_mode_ready", Boolean(calLine), calLine);
  } else {
    result.calibrationMode = "ephemeral";
  }

  chrome = startChrome();
  const version = await waitFor(async () => {
    if (chrome.exitCode !== null) throw new Error(`chrome exited rc=${chrome.exitCode}\n${readTail(CHROME_LOG)}`);
    const r = await httpGet(`http://127.0.0.1:${CDP_PORT}/json/version`);
    return r.status === 200 ? JSON.parse(r.text) : null;
  }, 25000, 250, "Chrome DevTools");
  check("chrome_cdp_ready", Boolean(version.webSocketDebuggerUrl), version.Browser || "");
  result.browser = version.Browser || "";

  browserWs = null;
  const browser = new Cdp(version.webSocketDebuggerUrl, "browser");
  browserWs = browser.ws;

  const loaded = await browser.send("Extensions.loadUnpacked", { path: EXTENSION_DIR });
  const extId = loaded.id || (loaded.result && loaded.result.id) || "";
  result.extensionId = extId;
  check("extension_loaded", extId === EXPECTED_ID, `id=${extId || "(none)"}`);

  // A service-worker target may appear asynchronously; content-script marker
  // below is the authoritative proof that the extension is active on the page.
  const target = await browser.send("Target.createTarget", { url: "about:blank" });
  const attached = await browser.send("Target.attachToTarget", { targetId: target.targetId, flatten: true });
  const sid = attached.sessionId;
  await browser.send("Page.enable", {}, sid);
  await browser.send("Runtime.enable", {}, sid);
  await browser.send("Log.enable", {}, sid);
  const navUrl = `http://127.0.0.1:${SERVER_PORT}/?v=${RES}`;
  const nav = await browser.send("Page.navigate", { url: navUrl }, sid);
  check("page_navigation_accepted", !nav.errorText, `url=${navUrl}${nav.errorText ? ` error=${nav.errorText}` : ""}`);
  // The extension only captures from a visible page (visibilityState gate);
  // on Wayland a freshly opened window can start occluded behind other
  // windows, which throttles capture to ~1 fps. bringToFront makes the
  // test page the active, visible window. Assertions unchanged.
  try { await browser.send("Page.bringToFront", {}, sid); } catch {}
  // Occluded Wayland windows report visibilityState=hidden even after
  // bringToFront; forcing the web lifecycle to active overrides that gate
  // for this test page (measurement surface unchanged).
  try { await browser.send("Page.setWebLifecycleState", { state: "active" }, sid); } catch {}

  async function evalPage(expression) {
    const r = await browser.send("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true }, sid);
    if (r.exceptionDetails) throw new Error(`page eval exception: ${r.exceptionDetails.text || "unknown"}`);
    return r.result?.value;
  }

  const probe0 = await waitFor(async () => {
    const raw = await evalPage("window.__probe ? JSON.stringify(window.__probe()) : ''");
    if (!raw) return null;
    const p = JSON.parse(raw);
    if (!(p && p.videoW > 0 && p.videoPaused === false)) return null;
    const vh = await evalPage("document.getElementById('v')?.videoHeight || 0");
    return { ...p, videoH: vh };
  }, 15000, 300, "fixture page probe/video playback");
  result.initialProbe = probe0;
  check("fixture_page_loaded", probe0.videoW === EXPECT.inW && probe0.videoH === EXPECT.inH && probe0.videoPaused === false,
    `video=${probe0.videoW}x${probe0.videoH} paused=${probe0.videoPaused}`);

  const contentMarker = await waitFor(async () => {
    return await evalPage("document.documentElement.hasAttribute('data-video-enhancer-reporter')");
  }, 10000, 250, "extension content-script marker");
  check("extension_content_script_injected", Boolean(contentMarker));

  const probe = await waitFor(async () => {
    const raw = await evalPage("window.__probe ? JSON.stringify(window.__probe()) : ''");
    if (!raw) return null;
    const p = JSON.parse(raw);
    return /sent=(?:[5-9]|[1-9][0-9]+)/.test(p.stats || "") && p.surface ? p : null;
  }, TIMEOUT_S * 1000, 500, "extension frames sent and surface present");
  result.finalProbe = probe;
  result.probeHistory = [];
  check("extension_frames_sent", /sent=(?:[5-9]|[1-9][0-9]+)/.test(probe.stats || ""), probe.stats || "");
  check("extension_surface_present", Boolean(probe.surface));

  const targets = await waitFor(async () => {
    const t = await browser.send("Target.getTargets");
    const surf = (t.targetInfos || []).find((x) => x.url && x.url.includes("surface.html"));
    return surf || null;
  }, 10000, 300, "surface iframe target");
  result.surfaceTargetUrl = targets.url;
  const surfAttach = await browser.send("Target.attachToTarget", { targetId: targets.targetId, flatten: true });
  const surfSid = surfAttach.sessionId;
  await browser.send("Runtime.enable", {}, surfSid);
  async function evalSurface(expression) {
    const r = await browser.send("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true }, surfSid);
    if (r.exceptionDetails) throw new Error(`surface eval exception: ${r.exceptionDetails.text || "unknown"}`);
    return r.result?.value;
  }
  const surfaceInfo = await waitFor(async () => {
    const raw = await evalSurface(`JSON.stringify((()=>{const c=document.getElementById('surface'); if(!c) return null; return {w:c.width,h:c.height,ready:c.width===${EXPECT.outW}&&c.height===${EXPECT.outH}};})())`);
    const info = raw ? JSON.parse(raw) : null;
    return info && info.ready ? info : null;
  }, 15000, 300, "surface canvas enhanced size");
  check("surface_canvas_sized", surfaceInfo.w === EXPECT.outW && surfaceInfo.h === EXPECT.outH, `${surfaceInfo.w}x${surfaceInfo.h}`);
  const hashExpr = "JSON.stringify((()=>{const c=document.getElementById('surface'); if(!c) return null; const g=c.getContext('2d'); const d=g.getImageData(0,0,Math.min(c.width,64),Math.min(c.height,64)).data; let s=0; for(let i=0;i<d.length;i+=4) s=(s+d[i]+d[i+1]+d[i+2])%1000003; return {w:c.width,h:c.height,hash:s};})())";
  let lastHash = null;
  const painted = await waitFor(async () => {
    const raw = await evalSurface(hashExpr);
    const v = raw ? JSON.parse(raw) : null;
    if (!v) return null;
    if (lastHash !== null && v.hash !== lastHash) return v;
    lastHash = v.hash;
    return null;
  }, 15000, 400, "surface canvas frame change");
  result.surface = { ...surfaceInfo, lastHash: painted.hash };
  check("surface_canvas_painted", painted.hash !== null && painted.w === EXPECT.outW && painted.h === EXPECT.outH,
    `${painted.w}x${painted.h} hash=${painted.hash}`);

  // Native engine status proves bridge authentication, admission, output and
  // presentation acks from the unmodified extension surface.
  observerWs = new WebSocket(`ws://127.0.0.1:${BRIDGE_PORT}`);
  await new Promise((resolve, reject) => {
    observerWs.onopen = resolve;
    observerWs.onerror = () => reject(new Error("bridge observer connect failed"));
  });
  observerWs.send(JSON.stringify({ type: "hello", token }));
  let latestObserverStatus = null;
  const observerWaiters = [];
  observerWs.onmessage = (ev) => {
    if (typeof ev.data !== "string") return;
    let j;
    try { j = JSON.parse(ev.data); } catch { return; }
    if (j.type !== "status") return;
    latestObserverStatus = j;
    for (let i = observerWaiters.length - 1; i >= 0; --i) {
      const w = observerWaiters[i];
      if (w.pred(j)) {
        observerWaiters.splice(i, 1);
        clearTimeout(w.timer);
        w.resolve(j);
      }
    }
  };
  const waitObserver = (pred, ms, label) => new Promise((resolve, reject) => {
    if (latestObserverStatus && pred(latestObserverStatus)) { resolve(latestObserverStatus); return; }
    const w = { pred, resolve };
    w.timer = setTimeout(() => {
      const i = observerWaiters.indexOf(w);
      if (i >= 0) observerWaiters.splice(i, 1);
      reject(new Error(`timeout waiting for ${label}`));
    }, ms);
    observerWaiters.push(w);
  });
  let status = null;
  try {
    status = await waitObserver(
      (j) => j.activeSession && j.enhancing && (j.presentedFPS || 0) >= 10,
      20000, "enhancing status with presented fps");
  } catch (e) {
    log(`WARN ${e.message}; latest status=${JSON.stringify(latestObserverStatus)}`);
  }
  result.engineStatus = status ? {
    activeSession: status.activeSession, enhancing: status.enhancing,
    presentedFPS: status.presentedFPS, processingMilliseconds: status.processingMilliseconds,
    status: status.status, stats: status.stats,
  } : null;
  check("engine_status_enhancing", Boolean(status) && Boolean(status.activeSession) && status.enhancing === true,
    status ? `status=${status.status}` : "no status received");
  check("engine_presentation_observed", Boolean(status) && (status.presentedFPS || 0) >= 10,
    status ? `presentedFPS=${status.presentedFPS} p50=${status.presentationP50Milliseconds}` : "no status received");

  // Verify no unexpected frame drops in steady bridge delivery counters.
  // The engine emits this line at most once per 1s delivery window, so poll
  // briefly for a steady-state line instead of racing the window boundary.
  // Assertion unchanged: latest line must show delivered>=10 and dropped===0
  // (dropped_ is cumulative in the engine and never resets).
  const deliveryRe = /bridge offered=(\d+)fps delivered=(\d+) dropped=(\d+) unmatched=(\d+)/g;
  const scanDelivery = () => {
    const ms = [...readTail(ENGINE_LOG, 32000).matchAll(deliveryRe)];
    return ms.length ? ms[ms.length - 1] : null;
  };
  try {
    await waitFor(async () => {
      const m = scanDelivery();
      return m && Number(m[2]) >= 10 && Number(m[3]) === 0 ? m : null;
    }, 15000, 500, "bridge delivery counters (delivered>=10, dropped=0)");
  } catch { /* fall through: the check below reports the actual counters */ }
  const lastDeliv = scanDelivery();
  const dropped = lastDeliv ? Number(lastDeliv[3]) : -1;
  const delivered = lastDeliv ? Number(lastDeliv[2]) : 0;
  result.bridgeDelivery = lastDeliv ? {
    offeredFPS: Number(lastDeliv[1]), deliveredFPS: delivered,
    dropped: dropped, unmatched: Number(lastDeliv[4]),
  } : null;
  check("no_unexpected_frame_drops", Boolean(lastDeliv) && delivered >= 10 && dropped === 0,
    lastDeliv ? `offered=${lastDeliv[1]}fps delivered=${delivered}fps dropped=${dropped}` : "no delivery counters");

  const shot = await browser.send("Page.captureScreenshot", { format: "png" }, sid);
  const png = shot.data ? Buffer.from(shot.data, "base64") : Buffer.alloc(0);
  const validPng = png.length > 10000 && png.subarray(0, 8).equals(Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]));
  check("screenshot_captured", validPng, `bytes=${png.length} pngSig=${validPng}`);

  if (EXTENDED_CHECKS) {
    result.extended = {};

    // Authentication: the bridge must reject a handshake carrying a wrong token.
    const authAttempt = await new Promise((resolve) => {
      const ws = new WebSocket(`ws://127.0.0.1:${BRIDGE_PORT}`);
      let gotStatus = false, timeout = false;
      const timer = setTimeout(() => {
        timeout = true;
        try { ws.close(); } catch {}
        resolve({ closed: false, gotStatus, timeout });
      }, 4000);
      ws.onopen = () => { try { ws.send(JSON.stringify({ type: "hello", token: "0".repeat(64) })); } catch {} };
      ws.onmessage = (ev) => {
        if (typeof ev.data !== "string") return;
        try { if (JSON.parse(ev.data).type === "status") gotStatus = true; } catch {}
      };
      ws.onclose = () => { clearTimeout(timer); resolve({ closed: true, gotStatus, timeout }); };
      ws.onerror = () => {};
    });
    result.extended.authReject = authAttempt;
    check("bridge_rejects_invalid_token", authAttempt.closed && !authAttempt.gotStatus && !authAttempt.timeout,
      JSON.stringify(authAttempt));

    // Session admission: the admitted status must name the real source size.
    const admitted = await waitObserver(
      (j) => j.activeSession && j.enhancing && typeof j.status === "string"
        && j.status.includes(`${EXPECT.inW}×${EXPECT.inH}`),
      8000, "admitted session status with source size");
    check("session_admitted_for_source_size", admitted.status.includes(`${EXPECT.inW}×${EXPECT.inH}`), admitted.status);
    check("frame_format_matches_source_size", (probe.stats || "").includes(`${EXPECT.inW}x${EXPECT.inH}`), probe.stats || "");

    const probeNow = async () => {
      const raw = await evalPage("window.__probe ? JSON.stringify(window.__probe()) : ''");
      return raw ? JSON.parse(raw) : null;
    };
    const surfaceNow = async () => {
      const raw = await evalSurface(`JSON.stringify((()=>{const c=document.getElementById('surface'); if(!c) return null; const cs=getComputedStyle(c); let hash=null; try { const g=c.getContext('2d'); const d=g.getImageData(0,0,Math.min(c.width,64),Math.min(c.height,64)).data; let s=0; for(let i=0;i<d.length;i+=4) s=(s+d[i]+d[i+1]+d[i+2])%1000003; hash=s; } catch(e) { hash='err'; } return {w:c.width,h:c.height,css:cs.visibility,hash};})())`);
      return raw ? JSON.parse(raw) : null;
    };
    const iframeVisibility = async () => {
      const raw = await evalPage("JSON.stringify((()=>{const f=document.querySelector('iframe[data-lucid]'); return {iframe: f ? getComputedStyle(f).visibility : null};})())");
      return raw ? JSON.parse(raw) : null;
    };

    // Compare: hold-to-see-original hides the enhanced surface on the browser
    // side (canvas + iframe) and flips the engine's enhancing/comparing state;
    // releasing restores enhancement and presentation.
    const gdbus = (...args) => execFileSync("gdbus",
      ["call", "--session", "--dest", "org.lucid.Engine", "--object-path", "/org/lucid/Engine",
        "--method", ...args],
      { encoding: "utf8", timeout: 5000 }).trim();
    gdbus("org.lucid.Engine.SetComparing", "true");
    const cmpOn = await waitObserver((j) => j.comparing === true && j.enhancing === false,
      6000, "comparing=true status");
    check("compare_engine_reports_comparing", cmpOn.comparing === true && cmpOn.enhancing === false,
      `comparing=${cmpOn.comparing} enhancing=${cmpOn.enhancing} status=${cmpOn.status}`);
    let hiddenState = null;
    try {
      await waitFor(async () => {
        const s = await surfaceNow();
        const f = await iframeVisibility();
        if (!s || !f) return null;
        hiddenState = { canvas: s.css, iframe: f.iframe };
        return s.css === "hidden" && f.iframe === "hidden" ? hiddenState : null;
      }, 6000, 200, "surface hidden while comparing");
    } catch {}
    check("compare_hides_enhanced_surface",
      Boolean(hiddenState) && hiddenState.canvas === "hidden" && hiddenState.iframe === "hidden",
      JSON.stringify(hiddenState));
    gdbus("org.lucid.Engine.SetComparing", "false");
    const cmpOff = await waitObserver(
      (j) => j.comparing === false && j.enhancing === true && (j.presentedFPS || 0) >= 10,
      15000, "enhancement restored after compare");
    let shownState = null;
    try {
      await waitFor(async () => {
        const s = await surfaceNow();
        const f = await iframeVisibility();
        if (!s || !f) return null;
        shownState = { canvas: s.css, iframe: f.iframe };
        return s.css !== "hidden" && f.iframe !== "hidden" ? shownState : null;
      }, 8000, 200, "surface visible after compare release");
    } catch {}
    check("compare_release_restores_presentation",
      cmpOff.comparing === false && cmpOff.enhancing === true && (cmpOff.presentedFPS || 0) >= 10,
      `comparing=${cmpOff.comparing} enhancing=${cmpOff.enhancing} presentedFPS=${cmpOff.presentedFPS}`);
    check("compare_release_shows_surface",
      Boolean(shownState) && shownState.canvas !== "hidden" && shownState.iframe !== "hidden",
      JSON.stringify(shownState));
    result.extended.compare = {
      on: { comparing: cmpOn.comparing, enhancing: cmpOn.enhancing, status: cmpOn.status, hidden: hiddenState },
      off: { comparing: cmpOff.comparing, enhancing: cmpOff.enhancing, presentedFPS: cmpOff.presentedFPS, shown: shownState },
    };

    // Pause, seek while paused, and resume playback.
    await evalPage("document.getElementById('v').pause(); true");
    const pausedProbe = await waitFor(async () => {
      const p = await probeNow();
      return p && p.videoPaused === true ? p : null;
    }, 4000, 100, "video paused");
    const pauseA = { probe: pausedProbe, surface: await surfaceNow() };
    await sleep(1500);
    const pauseB = { probe: await probeNow(), surface: await surfaceNow(), status: latestObserverStatus };
    check("pause_freezes_video_time",
      Math.abs((pauseB.probe.videoTime || 0) - (pauseA.probe.videoTime || 0)) < 0.05,
      `tA=${pauseA.probe.videoTime} tB=${pauseB.probe.videoTime}`);
    check("pause_keeps_session_and_surface",
      Boolean(pauseB.surface) && pauseB.surface.hash !== null
        && Boolean(pauseB.status) && Boolean(pauseB.status.activeSession),
      `surface=${JSON.stringify(pauseB.surface)} active=${pauseB.status && pauseB.status.activeSession}`);

    const duration = Number(await evalPage("document.getElementById('v').duration || 0"));
    const targetTime = Math.max(0.5, Math.round((duration || 2) * 0.6 * 100) / 100);
    await evalPage(`(()=>{const v=document.getElementById('v'); v.currentTime=${targetTime}; return v.currentTime;})()`);
    const seekedState = await waitFor(async () => {
      const p = await probeNow();
      const s = await surfaceNow();
      if (p && Math.abs((p.videoTime || 0) - targetTime) < 0.75 && s && s.hash !== pauseA.surface.hash)
        return { probe: p, surface: s };
      return null;
    }, 10000, 250, "seek while paused updates surface");
    check("seek_while_paused_updates_surface",
      Boolean(seekedState) && seekedState.surface.hash !== pauseA.surface.hash,
      `target=${targetTime} videoTime=${seekedState && seekedState.probe.videoTime} hash ${pauseA.surface.hash}->${seekedState && seekedState.surface.hash}`);

    const sentOf = (p) => Number(((p && p.stats) || "").match(/sent=(\d+)/)?.[1] || 0);
    const sentBeforePlay = sentOf(await probeNow());
    await evalPage("document.getElementById('v').play(); true");
    const resumedState = await waitFor(async () => {
      const p = await probeNow();
      if (!p || p.videoPaused !== false) return null;
      const sent = sentOf(p);
      if (sent > sentBeforePlay + 2 && p.videoTime > targetTime) return { probe: p, sent };
      return null;
    }, 10000, 250, "playback resumes after seek");
    const resumedStatus = await waitObserver(
      (j) => j.activeSession && j.enhancing && (j.presentedFPS || 0) >= 10,
      15000, "enhancing after playback resumes");
    const resumedSurface = await waitFor(async () => {
      const s = await surfaceNow();
      return s && seekedState && s.hash !== seekedState.surface.hash ? s : null;
    }, 10000, 250, "surface changes after playback resumes");
    check("playback_resumes_after_seek",
      resumedState.sent > sentBeforePlay + 2 && resumedState.probe.videoPaused === false,
      `sent ${sentBeforePlay}->${resumedState.sent} videoTime=${resumedState.probe.videoTime}`);
    check("playback_presents_at_10fps_after_seek",
      (resumedStatus.presentedFPS || 0) >= 10, `presentedFPS=${resumedStatus.presentedFPS}`);
    check("playback_surface_updates_after_seek",
      Boolean(resumedSurface), `hash=${resumedSurface && resumedSurface.hash}`);

    await sleep(1200);
    const endDeliv = scanDelivery();
    check("no_frame_drops_after_compare_pause_seek",
      Boolean(endDeliv) && Number(endDeliv[3]) === 0,
      endDeliv ? `offered=${endDeliv[1]} delivered=${endDeliv[2]} dropped=${endDeliv[3]}` : "no delivery counters");
    result.extended.pauseSeek = {
      duration, targetTime,
      paused: { videoTime: pauseB.probe.videoTime, surface: pauseB.surface },
      seeked: { videoTime: seekedState.probe.videoTime, surface: seekedState.surface },
      resumed: { sentBefore: sentBeforePlay, sent: resumedState.sent, videoTime: resumedState.probe.videoTime,
        presentedFPS: resumedStatus.presentedFPS, surface: resumedSurface },
      delivery: endDeliv ? { offered: Number(endDeliv[1]), delivered: Number(endDeliv[2]),
        dropped: Number(endDeliv[3]), unmatched: Number(endDeliv[4]) } : null,
    };
  }

  // Atomic replacement only after every check passed.
  const outDir = path.dirname(SCREENSHOT);
  fs.mkdirSync(outDir, { recursive: true });
  const tmp = path.join(outDir, `.${path.basename(SCREENSHOT)}.${process.pid}.tmp`);
  fs.writeFileSync(tmp, png);
  fs.renameSync(tmp, SCREENSHOT);
  result.screenshot = path.relative(ROOT, SCREENSHOT);
  result.screenshotBytes = png.length;
  succeeded = true;

  // Cleanup of CDP targets happens in finally.
  try { await browser.send("Target.closeTarget", { targetId: target.targetId }); } catch {}
  try { browser.close(); } catch {}
}

try {
  await main();
  result.ok = true;
  log("OVERALL: PASS");
} catch (e) {
  result.ok = false;
  result.error = e.message;
  log(`OVERALL: FAIL: ${e.message}`);
  log(`engine log tail:\n${readTail(ENGINE_LOG)}`);
  log(`chrome log tail:\n${readTail(CHROME_LOG)}`);
} finally {
  await cleanup();
  result.finishedAt = new Date().toISOString();
  result.engineLogTail = readTail(ENGINE_LOG, 1500);
  if (succeeded) {
    try {
      fs.writeFileSync(RESULT_PATH, JSON.stringify(result, null, 2) + "\n");
      log(`wrote ${RESULT_PATH}`);
    } catch (e) { log(`result write failed: ${e.message}`); }
  }
  console.log(JSON.stringify(result, null, 2));
}
process.exit(result.ok ? 0 : 1);
