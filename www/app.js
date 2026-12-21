// THREADFORGE dashboard: polls /api/stats and visualises the pthread pool live.
"use strict";

const $ = (id) => document.getElementById(id);
const POLL_MS = 400;
const COLORS = { ok: "#a3e635", warn: "#fbbf24", bad: "#fb4d6d", violet: "#a78bfa", cyan: "#22d3ee" };

let stats = null, prev = null, online = false;
const rpsHistory = new Array(60).fill(0);
const workerHeat = [];

/* ---------------- helpers ---------------- */
function toast(msg) {
  const t = $("toast");
  t.textContent = msg;
  t.classList.add("show");
  clearTimeout(toast.t);
  toast.t = setTimeout(() => t.classList.remove("show"), 2200);
}
function fmtTime(s) {
  const h = String(Math.floor(s / 3600)).padStart(2, "0");
  const m = String(Math.floor((s % 3600) / 60)).padStart(2, "0");
  return `${h}:${m}:${String(s % 60).padStart(2, "0")}`;
}
function fitCanvas(c) {
  const dpr = window.devicePixelRatio || 1;
  const r = c.getBoundingClientRect();
  c.width = r.width * dpr;
  c.height = r.height * dpr;
  const ctx = c.getContext("2d");
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return { ctx, w: r.width, h: r.height };
}
// Smoothly animates a number in an element.
function animateNum(el, to) {
  const from = Number(el.dataset.v || 0);
  el.dataset.v = to;
  if (from === to) return;
  const t0 = performance.now();
  const step = (t) => {
    const k = Math.min(1, (t - t0) / 350);
    el.textContent = Math.round(from + (to - from) * (1 - Math.pow(1 - k, 3))).toLocaleString();
    if (k < 1) requestAnimationFrame(step);
  };
  requestAnimationFrame(step);
}

/* ---------------- background grid ---------------- */
(function background() {
  const c = $("bg");
  let g, pts = [];
  function init() {
    g = fitCanvas(c);
    pts = Array.from({ length: Math.floor(g.w / 22) }, () => ({
      x: Math.random() * g.w, y: Math.random() * g.h,
      vx: (Math.random() - 0.5) * 0.25, vy: (Math.random() - 0.5) * 0.25,
    }));
  }
  function draw() {
    const { ctx, w, h } = g;
    ctx.clearRect(0, 0, w, h);
    for (const p of pts) {
      p.x = (p.x + p.vx + w) % w;
      p.y = (p.y + p.vy + h) % h;
    }
    for (let i = 0; i < pts.length; i++) {
      for (let j = i + 1; j < pts.length; j++) {
        const dx = pts[i].x - pts[j].x, dy = pts[i].y - pts[j].y;
        const d = dx * dx + dy * dy;
        if (d < 15000) {
          ctx.strokeStyle = `rgba(34,211,238,${0.12 * (1 - d / 15000)})`;
          ctx.beginPath(); ctx.moveTo(pts[i].x, pts[i].y); ctx.lineTo(pts[j].x, pts[j].y); ctx.stroke();
        }
      }
      ctx.fillStyle = "rgba(120,180,255,0.5)";
      ctx.fillRect(pts[i].x, pts[i].y, 1.5, 1.5);
    }
    requestAnimationFrame(draw);
  }
  init();
  addEventListener("resize", init);
  draw();
})();

/* ---------------- boot terminal ---------------- */
(function boot() {
  const port = location.port || "80";
  const lines = [
    ["$ ", "c-ok", "make"],
    ["", "c-dim", "g++ -std=c++17 -Wall -Wextra -O2 -o server server.cpp -pthread"],
    ["$ ", "c-ok", `./server ${port} --workers 8`],
    ["[init]  ", "c-cy", "socket() -> bind() -> listen(backlog=128)"],
    ["[init]  ", "c-cy", "queue: 128 slots, 1 mutex, 2 condvars"],
    ["[pool]  ", "c-vi", "pthread_create x 8 ... done"],
    ["[sig]   ", "c-warn", "SIGINT routed to main thread only"],
    ["[ready] ", "c-ok", `listening on 0.0.0.0:${port}`],
    ["", "c-dim", "waiting for connections..."],
  ];
  const pre = $("bootText");
  let li = 0, ci = 0, html = "";
  function tick() {
    if (li >= lines.length) { pre.innerHTML = html + '<span class="cursor"></span>'; return; }
    const [pfx, cls, txt] = lines[li];
    ci++;
    const partial = `<span class="${cls}">${pfx}</span>${txt.slice(0, ci)}`;
    pre.innerHTML = html + partial + '<span class="cursor"></span>';
    if (ci >= txt.length) { html += partial + "\n"; li++; ci = 0; setTimeout(tick, 180); }
    else setTimeout(tick, li === 0 || li === 2 ? 55 : 8);
  }
  setTimeout(tick, 400);
})();

/* ---------------- stats polling ---------------- */
async function poll() {
  try {
    const r = await fetch("/api/stats", { cache: "no-store" });
    const s = await r.json();
    prev = stats; stats = s;
    if (!online) { online = true; $("liveDot").classList.add("live"); $("liveText").textContent = "live"; buildWorkers(s.workers); }
    updateMetrics();
  } catch {
    online = false;
    $("liveDot").classList.remove("live");
    $("liveText").textContent = "offline";
  }
  setTimeout(poll, POLL_MS);
}
const totalOf = (s) => s.served + s.not_found + s.forbidden + s.bad;

function updateMetrics() {
  const s = stats;
  $("uptime").textContent = fmtTime(s.uptime);
  animateNum($("mTotal"), totalOf(s));
  $("mBreak").textContent = `200:${s.served}  404:${s.not_found}  403:${s.forbidden}  4xx:${s.bad}`;
  $("mQueue").textContent = s.queue;
  $("mQueueBar").style.width = (100 * s.queue / s.queue_max) + "%";
  $("mQueueMax").textContent = `of ${s.queue_max} slots`;
  // The stats request itself is being served by a worker, so don't count it.
  $("mActive").textContent = Math.max(0, s.active - 1);
  $("mWorkers").textContent = `of ${s.workers} threads`;

  if (!prev) return;
  const d = {
    ok: s.served - prev.served, warn: s.not_found - prev.not_found,
    bad: s.forbidden - prev.forbidden, violet: s.bad - prev.bad,
  };
  const delta = d.ok + d.warn + d.bad + d.violet;
  const rps = Math.round(delta * 1000 / POLL_MS);
  rpsHistory.push(rps); rpsHistory.shift();
  $("mRps").textContent = rps.toLocaleString();
  drawSpark();

  // Per-worker deltas drive the glow and decide which worker each particle flies to.
  const wd = s.per_worker.map((v, i) => Math.max(0, v - (prev.per_worker[i] || 0)));
  wd.forEach((v, i) => { workerHeat[i] = Math.min(1, (workerHeat[i] || 0) + v * 0.15); });
  spawnParticles(d, wd);
  updateWorkerGrid(s.per_worker, wd);
}

/* ---------------- sparkline ---------------- */
function drawSpark() {
  const { ctx, w, h } = fitCanvas($("sparkRps"));
  const max = Math.max(5, ...rpsHistory);
  const grad = ctx.createLinearGradient(0, 0, 0, h);
  grad.addColorStop(0, "rgba(34,211,238,0.45)"); grad.addColorStop(1, "rgba(34,211,238,0)");
  ctx.beginPath();
  rpsHistory.forEach((v, i) => {
    const x = (i / (rpsHistory.length - 1)) * w, y = h - (v / max) * (h - 3) - 1;
    i ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
  });
  ctx.strokeStyle = COLORS.cyan; ctx.lineWidth = 1.5; ctx.stroke();
  ctx.lineTo(w, h); ctx.lineTo(0, h); ctx.fillStyle = grad; ctx.fill();
}

/* ---------------- worker grid ---------------- */
function buildWorkers(n) {
  const g = $("workerGrid");
  g.innerHTML = "";
  for (let i = 0; i < n; i++) {
    g.insertAdjacentHTML("beforeend",
      `<div class="wcell" id="w${i}"><label>worker #${i}</label><b>0</b><div class="wbar"><span></span></div></div>`);
  }
}
function updateWorkerGrid(per, wd) {
  const max = Math.max(1, ...per);
  per.forEach((v, i) => {
    const el = $("w" + i);
    if (!el) return;
    el.querySelector("b").textContent = v.toLocaleString();
    el.querySelector(".wbar span").style.width = (100 * v / max) + "%";
    el.classList.toggle("hot", wd[i] > 0);
  });
}

/* ---------------- pipeline animation ---------------- */
const pipe = $("pipe");
let P = fitCanvas(pipe);
addEventListener("resize", () => { P = fitCanvas(pipe); });
const particles = [];
const MAX_PARTICLES = 600;

function layout() {
  const { w, h } = P;
  const n = stats ? stats.workers : 8;
  return {
    clientX: w * 0.05, gateX: w * 0.22,
    qx: w * 0.3, qy: h * 0.2, qw: w * 0.3, qh: h * 0.6,
    wx: w * 0.74, ww: w * 0.2,
    wy: (i) => h * 0.08 + (i + 0.5) * (h * 0.84 / n), wh: Math.min(34, (h * 0.84 / n) - 6),
    n,
  };
}

function spawnParticles(d, wd) {
  const kinds = [];
  for (const k of ["ok", "warn", "bad", "violet"]) for (let i = 0; i < Math.min(d[k], 60); i++) kinds.push(k);
  const totalW = wd.reduce((a, b) => a + b, 0);
  kinds.slice(0, 120).forEach((k, idx) => {
    if (particles.length > MAX_PARTICLES) return;
    let pick = Math.random() * totalW, wi = 0;
    for (; wi < wd.length - 1 && pick > wd[wi]; wi++) pick -= wd[wi];
    particles.push({
      kind: k, worker: totalW ? wi : Math.floor(Math.random() * wd.length),
      y0: Math.random(), t: -(idx / kinds.length) * 0.35,  // stagger over the poll window
      speed: 0.006 + Math.random() * 0.004,
      blocked: k === "bad" || k === "violet",
    });
  });
}

function lerp(a, b, t) { return a + (b - a) * t; }

function drawPipe() {
  const { ctx, w, h } = P;
  const L = layout();
  ctx.clearRect(0, 0, w, h);
  ctx.font = "11px JetBrains Mono, monospace";

  // clients column
  ctx.fillStyle = "#7a8bb0";
  ctx.fillText("CLIENTS", L.clientX - 20, 18);
  for (let i = 0; i < 14; i++) {
    ctx.fillStyle = "rgba(122,139,176,0.35)";
    ctx.fillRect(L.clientX - 4, h * 0.1 + i * (h * 0.8 / 14), 8, 4);
  }

  // accept() gate
  ctx.fillStyle = "#7a8bb0"; ctx.fillText("accept()", L.gateX - 26, 18);
  const pulse = 0.5 + 0.5 * Math.sin(performance.now() / 300);
  ctx.strokeStyle = `rgba(34,211,238,${0.4 + pulse * 0.4})`; ctx.lineWidth = 2;
  ctx.beginPath(); ctx.moveTo(L.gateX, h * 0.15); ctx.lineTo(L.gateX, h * 0.85); ctx.stroke();

  // queue with 128 cells (16 x 8)
  ctx.fillStyle = "#7a8bb0"; ctx.fillText("QUEUE  mutex + cond", L.qx, L.qy - 10);
  ctx.strokeStyle = "rgba(110,160,255,0.25)"; ctx.lineWidth = 1;
  ctx.strokeRect(L.qx, L.qy, L.qw, L.qh);
  const cols = 16, rows = 8, cw = L.qw / cols, ch = L.qh / rows;
  const depth = stats ? stats.queue : 0;
  for (let i = 0; i < cols * rows; i++) {
    const cx = L.qx + (i % cols) * cw + 2, cy = L.qy + Math.floor(i / cols) * ch + 2;
    const lit = i < depth;
    ctx.fillStyle = lit ? (depth > 96 ? COLORS.bad : depth > 48 ? COLORS.warn : COLORS.cyan) : "rgba(30,45,80,0.45)";
    ctx.fillRect(cx, cy, cw - 4, ch - 4);
  }

  // workers
  ctx.fillStyle = "#7a8bb0"; ctx.fillText("WORKER THREADS", L.wx, 18);
  for (let i = 0; i < L.n; i++) {
    const y = L.wy(i) - L.wh / 2;
    const heat = workerHeat[i] || 0;
    workerHeat[i] = heat * 0.96;
    ctx.fillStyle = `rgba(34,211,238,${0.06 + heat * 0.35})`;
    ctx.strokeStyle = `rgba(34,211,238,${0.25 + heat * 0.75})`;
    ctx.shadowColor = COLORS.cyan; ctx.shadowBlur = heat * 20;
    ctx.fillRect(L.wx, y, L.ww, L.wh); ctx.strokeRect(L.wx, y, L.ww, L.wh);
    ctx.shadowBlur = 0;
    ctx.fillStyle = heat > 0.2 ? "#dbe6ff" : "#7a8bb0";
    ctx.fillText(`T${i}  ${heat > 0.2 ? "BUSY" : "sleep"}`, L.wx + 8, y + L.wh / 2 + 4);
  }

  // particles: client -> gate -> queue -> worker -> close
  for (let i = particles.length - 1; i >= 0; i--) {
    const p = particles[i];
    p.t += p.speed;
    if (p.t < 0) continue;
    if (p.t > 1) { particles.splice(i, 1); continue; }
    const sy = h * 0.1 + p.y0 * h * 0.8;
    const qyy = L.qy + 8 + p.y0 * (L.qh - 16);
    const wy = L.wy(p.worker);
    let x, y;
    if (p.t < 0.25) { const k = p.t / 0.25; x = lerp(L.clientX, L.gateX, k); y = lerp(sy, h / 2 + (p.y0 - 0.5) * h * 0.3, k); }
    else if (p.t < 0.5) { const k = (p.t - 0.25) / 0.25; x = lerp(L.gateX, L.qx + L.qw, k); y = lerp(h / 2 + (p.y0 - 0.5) * h * 0.3, qyy, k); }
    else if (p.t < 0.8) { const k = (p.t - 0.5) / 0.3; x = lerp(L.qx + L.qw, L.wx, k); y = lerp(qyy, wy, k * k); }
    else { const k = (p.t - 0.8) / 0.2; x = lerp(L.wx, L.wx + L.ww, k); y = wy; }
    const col = COLORS[p.kind];
    const alpha = p.t > 0.9 ? (1 - p.t) * 10 : 1;
    ctx.globalAlpha = alpha;
    ctx.fillStyle = col; ctx.shadowColor = col; ctx.shadowBlur = 10;
    ctx.beginPath(); ctx.arc(x, y, p.blocked && p.t > 0.8 ? 4 : 2.6, 0, Math.PI * 2); ctx.fill();
    ctx.shadowBlur = 0; ctx.globalAlpha = 1;
  }
  requestAnimationFrame(drawPipe);
}
drawPipe();

/* ---------------- stress lab ---------------- */
let target = "/";
$("rReq").oninput = (e) => ($("oReq").textContent = e.target.value);
$("rCon").oninput = (e) => ($("oCon").textContent = e.target.value);
document.querySelectorAll("#target button").forEach((b) => b.onclick = () => {
  document.querySelectorAll("#target button").forEach((x) => x.classList.remove("on"));
  b.classList.add("on"); target = b.dataset.v;
});
$("abCmd").textContent = `ab -n 10000 -c 100 ${location.origin}/`;

const MIX = ["/", "/style.css", "/app.js", "/missing.png", "/..%2f..%2fetc%2fpasswd"];
let running = false;

async function runStress() {
  if (running) return;
  running = true;
  const N = +$("rReq").value, C = +$("rCon").value;
  const btn = $("fire"); btn.disabled = true; btn.querySelector("span").textContent = "FIRING";
  const lat = [], start = performance.now();
  let done = 0, errors = 0, next = 0;
  const ring = $("ringProg"), CIRC = 326.7;

  async function workerLoop() {
    while (next < N) {
      const i = next++;
      const path = target === "/mix" ? MIX[i % MIX.length] : target;
      const t0 = performance.now();
      try {
        const r = await fetch(path + (path.includes("?") ? "&" : "?") + "r=" + i, { cache: "no-store" });
        await r.arrayBuffer();
        if (!r.ok && target !== "/mix") errors++;
      } catch { errors++; }
      lat.push(performance.now() - t0);
      done++;
    }
  }
  const ui = setInterval(() => {
    const k = done / N;
    ring.style.strokeDashoffset = CIRC * (1 - k);
    $("rPct").textContent = Math.round(k * 100) + "%";
    $("rDone").textContent = `${done} / ${N}`;
  }, 60);

  await Promise.all(Array.from({ length: C }, workerLoop));
  clearInterval(ui);
  const secs = (performance.now() - start) / 1000;
  lat.sort((a, b) => a - b);
  const q = (p) => lat[Math.min(lat.length - 1, Math.floor(p * lat.length))].toFixed(1) + " ms";
  ring.style.strokeDashoffset = 0;
  $("rPct").textContent = "100%"; $("rDone").textContent = "complete";
  $("sRps").textContent = Math.round(N / secs).toLocaleString() + " /s";
  $("sP50").textContent = q(0.5); $("sP95").textContent = q(0.95); $("sP99").textContent = q(0.99);
  $("sErr").textContent = errors; $("sErr").style.color = errors ? COLORS.bad : COLORS.ok;
  $("sTime").textContent = secs.toFixed(2) + " s";
  drawHist(lat);
  btn.disabled = false; btn.querySelector("span").textContent = "FIRE";
  running = false;
  toast(`${N} requests in ${secs.toFixed(2)}s, ${errors} errors`);
  logLine(`<span class="c-cy">[stress]</span> ${N} req, c=${C}, ${Math.round(N / secs)} req/s, p95 ${q(0.95)}`);
}
$("fire").onclick = runStress;

function drawHist(lat) {
  const { ctx, w, h } = fitCanvas($("hist"));
  const BINS = 40;
  const max = lat[Math.floor(lat.length * 0.99)] || 1;
  const bins = new Array(BINS).fill(0);
  lat.forEach((v) => bins[Math.min(BINS - 1, Math.floor((v / max) * BINS))]++);
  const top = Math.max(...bins);
  const bw = w / BINS;
  bins.forEach((b, i) => {
    const bh = (b / top) * (h - 20);
    const g = ctx.createLinearGradient(0, h - bh, 0, h);
    g.addColorStop(0, i / BINS > 0.9 ? COLORS.bad : i / BINS > 0.6 ? COLORS.warn : COLORS.cyan);
    g.addColorStop(1, "rgba(34,211,238,0.05)");
    ctx.fillStyle = g;
    ctx.fillRect(i * bw + 1, h - 14 - bh, bw - 2, bh);
  });
  ctx.fillStyle = "#7a8bb0"; ctx.font = "10px JetBrains Mono, monospace";
  ctx.fillText("0 ms", 0, h - 2);
  ctx.fillText(max.toFixed(1) + " ms (p99)", w - 100, h - 2);
}

/* ---------------- console + log ---------------- */
const log = $("log");
function logLine(html) {
  const ts = new Date().toLocaleTimeString();
  log.innerHTML += `<span class="c-dim">${ts}</span>  ${html}\n`;
  log.scrollTop = log.scrollHeight;
}
function statusClass(c) { return c < 300 ? "c-ok" : c === 403 ? "c-bad" : c === 404 ? "c-warn" : "c-vi"; }
const esc = (s) => s.replace(/[&<>]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;" }[c]));

async function sendRequest(path, method = "GET") {
  const t0 = performance.now();
  try {
    const r = await fetch(path, { method, cache: "no-store" });
    const body = await r.text();
    const ms = (performance.now() - t0).toFixed(1);
    logLine(`<span class="c-ok">${method}</span> ${esc(path)}  <span class="${statusClass(r.status)}">${r.status} ${r.statusText}</span>  <span class="c-dim">${ms} ms, ${body.length} B, ${r.headers.get("content-type")}</span>`);
    const preview = body.replace(/\s+/g, " ").slice(0, 140);
    logLine(`<span class="c-dim">  &#9492; ${esc(preview)}${body.length > 140 ? "..." : ""}</span>`);
    return r.status;
  } catch (e) {
    logLine(`<span class="c-bad">ERR</span> ${esc(path)} ${e.message}`);
    return 0;
  }
}
$("consoleForm").onsubmit = (e) => { e.preventDefault(); sendRequest($("consoleInput").value.trim() || "/"); };
document.querySelectorAll(".chips button").forEach((b) => b.onclick = () => {
  $("consoleInput").value = b.dataset.path; sendRequest(b.dataset.path);
});
logLine('<span class="c-cy">console ready.</span> try a path above.');

/* ---------------- attack lab ---------------- */
const ATTACKS = {
  traversal: async () => {
    const s = await sendRequest("/..%2f..%2fetc%2fpasswd");
    return s === 403 ? "403 Forbidden: '..' filter caught it" : `got ${s}`;
  },
  method: async () => {
    const s = await sendRequest("/index.html", "POST");
    return s === 405 ? "405: only GET is accepted" : `got ${s}`;
  },
  missing: async () => {
    const s = await sendRequest("/admin/.env");
    return s === 404 ? "404: nothing leaked" : `got ${s}`;
  },
  flood: async () => {
    const t0 = performance.now();
    const res = await Promise.all(Array.from({ length: 500 }, (_, i) =>
      fetch("/?flood=" + i, { cache: "no-store" }).then((r) => r.ok).catch(() => false)));
    const ok = res.filter(Boolean).length;
    const ms = Math.round(performance.now() - t0);
    logLine(`<span class="c-ok">[flood]</span> ${ok}/500 served in ${ms} ms by ${stats ? stats.workers : "?"} threads`);
    return `${ok}/500 served, pool held at ${stats ? stats.workers : "N"} threads`;
  },
};
async function launchAttack(btn) {
  const name = btn.dataset.attack;
  const res = $("res-" + name);
  res.className = "result"; res.textContent = "launching...";
  btn.classList.remove("hit"); void btn.offsetWidth; btn.classList.add("hit");
  const msg = await ATTACKS[name]();
  res.textContent = msg;
  res.classList.add("blocked");
}
document.querySelectorAll(".attack").forEach((b) => b.onclick = () => launchAttack(b));

/* ---------------- flip cards ---------------- */
const QA = [
  ["Why a thread pool, not thread-per-connection?", "Thread-per-connection spawns unlimited threads under load. The pool is created once with N threads, so the cap never moves."],
  ["Why a mutex and condition variables?", "The mutex protects the shared queue. not_empty puts idle workers to sleep so they burn no CPU; not_full makes the producer wait when the queue is full."],
  ["Why pthread over std::thread?", "The project uses raw POSIX calls: pthread_create, pthread_mutex_*, pthread_cond_*, pthread_join, pthread_sigmask."],
  ["Why close(client_fd) inside the worker?", "One worker owns each connection for its whole life. Closing it sends EOF, so the client knows the response is complete."],
  ["Why reject '..' and '%2e'?", "Path traversal. /../../etc/passwd would escape the www folder. The encoded form %2e%2e is blocked too."],
  ["How does shutdown work?", "SIGINT sets a flag, accept() returns EINTR, the loop exits, a broadcast wakes all workers, they drain the queue, main joins them and closes sockets."],
  ["What happens at 1000 connections?", "The queue fills to 128, the producer sleeps on not_full and stops calling accept(), so the rest wait in the kernel backlog while workers drain."],
];
$("cards").innerHTML = QA.map(([q, a], i) => `
  <div class="card" tabindex="0">
    <div class="face front"><span>Q${i + 1}</span><h3>${q}</h3><small>click to reveal</small></div>
    <div class="face back">${a}</div>
  </div>`).join("");
document.querySelectorAll(".card").forEach((c) => {
  c.onclick = () => c.classList.toggle("flip");
  c.onkeydown = (e) => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); c.classList.toggle("flip"); } };
});

/* ---------------- copy, reveal, shortcuts ---------------- */
document.querySelectorAll(".copy").forEach((b) => b.onclick = async () => {
  const text = $(b.dataset.copy).textContent;
  try { await navigator.clipboard.writeText(text); toast("copied to clipboard"); }
  catch { toast(text); }
});

const io = new IntersectionObserver((es) => es.forEach((e) => {
  if (e.isIntersecting) { e.target.classList.add("in"); io.unobserve(e.target); }
}), { threshold: 0.08 });
document.querySelectorAll(".panel").forEach((p) => io.observe(p));

addEventListener("keydown", (e) => {
  if (e.target.tagName === "INPUT") return;
  if (e.key === "s" || e.key === "S") { $("stress").scrollIntoView(); runStress(); }
  else if (e.key === "/") { e.preventDefault(); $("console").scrollIntoView(); $("consoleInput").focus(); }
  else if (e.key === "a" || e.key === "A") {
    $("attack").scrollIntoView();
    document.querySelectorAll(".attack").forEach((b, i) => setTimeout(() => launchAttack(b), i * 500));
  }
});

poll();
