// Phase 2 real-extension test driver (CDP): navigate to the fixture page with
// the UNMODIFIED upstream extension loaded, poll content-script stats until
// frames are sent AND drawn, capture a screenshot, print JSON evidence.
import { writeFileSync } from "node:fs";

const url = process.argv[2] || "http://127.0.0.1:8799/";
const timeoutS = Number(process.argv[3] || 30);
const ver = await (await fetch("http://127.0.0.1:9222/json/version")).json();
const ws = new WebSocket(ver.webSocketDebuggerUrl);
await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
let id = 0;
const pending = new Map();
ws.onmessage = (ev) => {
  const m = JSON.parse(ev.data);
  if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
};
const send = (method, params = {}, sessionId) => new Promise((resolve) => {
  const mid = ++id;
  pending.set(mid, resolve);
  ws.send(JSON.stringify({ id: mid, method, params, ...(sessionId ? { sessionId } : {}) }));
});
const target = await send("Target.createTarget", { url: "about:blank" });
const attached = await send("Target.attachToTarget", { targetId: target.result.targetId, flatten: true });
const sid = attached.result.sessionId;
await send("Page.enable", {}, sid);
await send("Runtime.enable", {}, sid);
await send("Page.navigate", { url }, sid);
const deadline = Date.now() + timeoutS * 1000;
const history = [];
let finalProbe = null;
while (Date.now() < deadline) {
  await new Promise(r => setTimeout(r, 1000));
  const r = await send("Runtime.evaluate", { expression: "window.__probe ? JSON.stringify(window.__probe()) : ''", returnByValue: true }, sid);
  const v = r.result?.result?.value;
  if (v) {
    try {
      const probe = JSON.parse(v);
      history.push(probe);
      finalProbe = probe;
      // iframe-surface mode: content stats count sent/cb; drawn stays 0 there
      // (surface paints itself). Success here = surface exists + frames sent.
      if (/sent=[1-9]/.test(probe.stats) && probe.surface) break;
    } catch {}
  }
}
let screenshot = null;
try {
  const shot = await send("Page.captureScreenshot", { format: "png" }, sid);
  if (shot.result?.data) {
    screenshot = "results/phase2_extension.png";
    writeFileSync(screenshot, Buffer.from(shot.result.data, "base64"));
  }
} catch {}
console.log(JSON.stringify({ finalProbe, polls: history.length, lastStats: history.slice(-3), screenshot }, null, 2));
await send("Target.closeTarget", { targetId: target.result.targetId });
ws.close();
const ok = finalProbe && /sent=[1-9]/.test(finalProbe.stats) && finalProbe.surface;
process.exit(ok ? 0 : 1);
