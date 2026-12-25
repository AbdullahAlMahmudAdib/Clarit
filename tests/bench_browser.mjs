// Browser-to-browser benchmark driver (CDP).
// Loads the unmodified extension via Extensions.loadUnpacked, navigates to
// the fixture at the requested resolution, polls content-script stats.
// Usage: node bench_browser.mjs <resLabel e.g. 480> <seconds> <extensionDir>
const resLabel = process.argv[2] || "480";
const seconds = Number(process.argv[3] || 15);
const extDir = process.argv[4];
const ver = await (await fetch("http://127.0.0.1:9222/json/version")).json();
const ws = new WebSocket(ver.webSocketDebuggerUrl);
await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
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
if (extDir) {
  const loaded = await send("Extensions.loadUnpacked", { path: extDir });
  console.error("extension load:", JSON.stringify(loaded.result || loaded.error));
}
const target = await send("Target.createTarget", { url: "about:blank" });
const attached = await send("Target.attachToTarget", { targetId: target.result.targetId, flatten: true });
const sid = attached.result.sessionId;
await send("Page.enable", {}, sid);
await send("Runtime.enable", {}, sid);
await send("Page.navigate", { url: `http://127.0.0.1:8799/?v=${resLabel}` }, sid);
// Keep the page visible: the extension refuses to capture from a hidden
// (occluded) document, which would throttle the benchmark to ~1 fps.
try { await send("Page.bringToFront", {}, sid); } catch {}
const samples = [];
let surfSid = null;
async function ensureSurface() {
  if (surfSid) return surfSid;
  const targets = await send("Target.getTargets");
  const surf = targets.result?.targetInfos?.find((x) => x.url.includes("surface.html"));
  if (!surf) return null;
  const sa = await send("Target.attachToTarget", { targetId: surf.targetId, flatten: true });
  surfSid = sa.result?.sessionId || null;
  return surfSid;
}
const t0 = Date.now();
while (Date.now() - t0 < seconds * 1000) {
  await new Promise(r => setTimeout(r, 1000));
  const r = await send("Runtime.evaluate", { expression: "window.__probe ? JSON.stringify(window.__probe()) : ''", returnByValue: true }, sid);
  const v = r.result?.result?.value;
  let surf = null;
  const ss = await ensureSurface();
  if (ss) {
    const sr = await send("Runtime.evaluate", { expression: "JSON.stringify((()=>{const c=document.getElementById('surface'); if(!c) return null; const g=c.getContext('2d'); const d=g.getImageData(0,0,Math.min(c.width,64),Math.min(c.height,64)).data; let s=0; for(let i=0;i<d.length;i+=4) s=(s+d[i]+d[i+1]+d[i+2])%1000003; return {w:c.width,h:c.height,hash:s};})())", returnByValue: true }, ss);
    surf = sr.result?.result?.value ? JSON.parse(sr.result.result.value) : null;
  }
  if (v) { try { samples.push({ t: (Date.now() - t0) / 1000, ...JSON.parse(v), surface: surf }); } catch {} }
}
console.log(JSON.stringify({ res: resLabel, samples }));
await send("Target.closeTarget", { targetId: target.result.targetId });
ws.close();
