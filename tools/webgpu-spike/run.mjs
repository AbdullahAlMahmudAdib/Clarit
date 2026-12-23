// Minimal CDP driver: navigate, poll window.__RESULTS__, print JSON.
// Usage: node run.mjs <url> <timeout_s> <outfile>
import { writeFileSync } from "node:fs";

const [url, timeoutS = "60", outfile] = process.argv.slice(2);
const ver = await (await fetch("http://127.0.0.1:9222/json/version")).json();
const ws = new WebSocket(ver.webSocketDebuggerUrl);
await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
let id = 0;
const pending = new Map();
const logs = [];
ws.onmessage = (ev) => {
  const m = JSON.parse(ev.data);
  if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); return; }
  if (m.method === "Runtime.consoleAPICalled") {
    logs.push(m.params.args.map(a => a.value ?? a.description ?? "").join(" "));
  }
  if (m.method === "Runtime.exceptionThrown") {
    logs.push("EXC: " + (m.params.exceptionDetails?.text || ""));
  }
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
const deadline = Date.now() + Number(timeoutS) * 1000;
let result = null;
while (Date.now() < deadline) {
  await new Promise(r => setTimeout(r, 500));
  const r = await send("Runtime.evaluate", { expression: "window.__RESULTS__ ? JSON.stringify(window.__RESULTS__) : ''", returnByValue: true }, sid);
  const v = r.result?.result?.value;
  if (v) { result = JSON.parse(v); break; }
  const t = await send("Runtime.evaluate", { expression: "document.title", returnByValue: true }, sid);
  if (t.result?.result?.value === "ERROR") break;
}
const out = { result, logs: logs.slice(-20) };
const text = JSON.stringify(out, null, 2);
if (outfile) writeFileSync(outfile, text + "\n");
console.log(text.slice(0, 6000));
await send("Target.closeTarget", { targetId: target.result.targetId });
ws.close();
process.exit(result ? 0 : 1);
