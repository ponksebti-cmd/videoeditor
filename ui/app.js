/* LUMEN Video Editor — Application UI.
 * Thin client: all heavy lifting happens in the C++ engine; LuaJIT drives
 * automation, custom effects and UI behavior. */
"use strict";

const $ = (id) => document.getElementById(id);
const S = {
  state: null,
  selectedClip: null,
  playing: false,
  zoom: 28,           // pixels per second
  previewBusy: false,
  previewDirty: true,
  dragging: null,
  thumbCache: {},
  consoleHistory: [],
  historyIdx: -1,
};

/* ---------- API ---------- */
async function api(path, opts) {
  const res = await fetch(path, opts);
  if (!res.ok) throw new Error(`${res.status} ${await res.text()}`);
  return res.json();
}
async function post(path, body) {
  return api(path, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body || {}),
  });
}
const action = (a, params) => post("/api/action", Object.assign({ action: a }, params || {}));
const fmtTime = (t) => {
  t = Math.max(0, t);
  const m = Math.floor(t / 60), s = Math.floor(t % 60), f = Math.floor((t % 1) * 24);
  return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}:${String(f).padStart(2, "0")}`;
};
function status(msg) { $("status-msg").textContent = msg; }
function toast(msg) { status(msg); }

/* ---------- State refresh ---------- */
let refreshTimer = null;
async function refresh(force) {
  try {
    const st = await api("/api/state");
    S.state = st;
    renderAll();
    if (force) S.previewDirty = true;
    schedulePreview();
  } catch (err) {
    status("refresh failed: " + err.message);
  }
}
function scheduleRefresh() {
  clearTimeout(refreshTimer);
  refreshTimer = setTimeout(() => refresh(true), 30);
}

/* ---------- Renderers ---------- */
function renderAll() {
  const st = S.state;
  if (!st) return;
  $("proj-name").value = st.name || "Untitled Project";
  $("ver").textContent = "1.0.0";
  $("dur-label").textContent = fmtTime(st.duration || 0);
  const prof = st.profile || {};
  $("profile-sel").value = `${prof.width}x${prof.height}x${Math.round(prof.fps || 24)}`;
  const stats = st.stats || {};
  $("stats").textContent = `FFmpeg ${stats.ffmpeg_version || "?"} · LuaJIT ${stats.luajit_version || "?"} · ${stats.gpu_backend || "CPU"} · ${stats.audio_backend || "none"}`;
  $("fx-backend").textContent = stats.gpu_backend || "";
  $("status-engine").textContent = `${stats.frames_rendered || 0} frames · ${(stats.pool_bytes / 1048576).toFixed(1)} MB pool`;
  renderMedia();
  renderTimeline();
  renderProps();
  renderCatalog();
  renderUiConfig();
  renderExportBar();
  updateScrub();
}

function renderMedia() {
  const grid = $("media-grid");
  const media = (S.state && S.state.media) || [];
  grid.innerHTML = "";
  for (const m of media) {
    const el = document.createElement("div");
    el.className = "media-item";
    const img = document.createElement("img");
    img.loading = "lazy";
    img.src = `/api/thumbnail?id=${encodeURIComponent(m.id)}&w=208&h=116&t=${encodeURIComponent((m.duration || 6) * 0.3)}`;
    el.appendChild(img);
    const name = document.createElement("div");
    name.className = "m-name";
    name.textContent = m.name || m.id;
    name.title = m.name || m.id;
    el.appendChild(name);
    const meta = document.createElement("div");
    meta.className = "m-meta";
    meta.textContent = `${(m.kind || "?")} · ${(m.duration || 0).toFixed(1)}s${m.width ? ` · ${m.width}×${m.height}` : ""}`;
    el.appendChild(meta);
    el.title = `Click to add at playhead\n${m.path || ""}`;
    el.onclick = async () => {
      const track = m.has_video ? 1 : 2;
      const dur = Math.min(m.duration || 5, 8);
      const r = await action("add_clip", {
        media_id: m.id, track,
        start: (S.state.playhead || 0), offset: 0, duration: dur,
      });
      if (r.ok) status(`Added ${m.name} to timeline`);
      setTimeout(() => refresh(true), 60);
    };
    grid.appendChild(el);
  }
  if (!media.length) grid.innerHTML = '<div class="hint">No media yet. Generate a clip or drop files into media/.</div>';
}

function renderTimeline() {
  const st = S.state;
  const tracksEl = $("tracks");
  const ruler = $("ruler");
  const zoom = S.zoom;
  const dur = Math.max(10, (st.duration || 0) + 4);
  const totalW = Math.ceil(dur * zoom) + 200;
  tracksEl.style.minWidth = "auto";
  tracksEl.style.width = (TRACK_HEAD_W + totalW) + "px";
  ruler.style.marginLeft = TRACK_HEAD_W + "px";
  ruler.style.width = totalW + "px";
  $("tl-inner").style.width = (TRACK_HEAD_W + totalW) + "px";
  tracksEl.innerHTML = "";
  ruler.innerHTML = "";
  // Ruler ticks
  const step = zoom >= 60 ? 1 : zoom >= 30 ? 2 : 5;
  for (let t = 0; t <= dur; t += step) {
    const tick = document.createElement("div");
    tick.className = "tick";
    tick.style.left = t * zoom + "px";
    tick.textContent = fmtTime(t);
    ruler.appendChild(tick);
  }
  ruler.onclick = (e) => seekTo(Math.max(0, e.offsetX) / zoom);

  const clips = st.clips || [];
  (st.tracks || []).forEach((tr, ti) => {
    const row = document.createElement("div");
    row.className = "track-row";
    const head = document.createElement("div");
    head.className = "track-head";
    const nm = document.createElement("div");
    nm.className = "t-name";
    nm.textContent = tr.name || `T${ti}`;
    head.appendChild(nm);
    const btns = document.createElement("div");
    btns.className = "t-btns";
    const mk = (label, title, fn) => {
      const b = document.createElement("button");
      b.textContent = label; b.title = title; b.onclick = fn;
      btns.appendChild(b);
    };
    mk(tr.kind === 1 ? (tr.muted ? "🔇" : "🔊") : (tr.hidden ? "🚫" : "👁"), "Toggle mute / hide", async () => {
      await post("/api/action", { action: "toggle_track", index: ti });
      scheduleRefresh();
    });
    mk("✕", "Remove track", async () => {
      await post("/api/action", { action: "remove_track", index: ti });
      scheduleRefresh();
    });
    head.appendChild(btns);
    row.appendChild(head);

    const lane = document.createElement("div");
    lane.className = "track-lane";
    lane.style.width = totalW + "px";
    lane.dataset.track = ti;
    for (const c of clips) {
      if (c.track !== ti) continue;
      lane.appendChild(makeClipEl(c, tr, zoom));
    }
    // drop clips on lane
    lane.ondragover = (e) => e.preventDefault();
    lane.ondrop = async (e) => {
      e.preventDefault();
      const mediaId = e.dataTransfer.getData("text/media-id");
      if (!mediaId) return;
      const rect = lane.getBoundingClientRect();
      const start = Math.max(0, (e.clientX - rect.left) / zoom);
      const r = await action("add_clip", { media_id: mediaId, track: ti, start, offset: 0, duration: 5 });
      if (r.ok) status("Clip added");
      scheduleRefresh();
    };
    row.appendChild(lane);
    tracksEl.appendChild(row);
  });
  updatePlayhead();
}

function makeClipEl(c, tr, zoom) {
  const el = document.createElement("div");
  const isAudio = tr.kind === 1;
  el.className = "clip " + (isAudio ? "audio" : "video") + (c.id === S.selectedClip ? " selected" : "");
  el.style.left = c.start * zoom + "px";
  el.style.width = Math.max(14, c.duration * zoom) + "px";
  el.dataset.clipId = c.id;
  const nm = document.createElement("div");
  nm.className = "c-name";
  nm.textContent = c.media_name || c.media_id;
  el.appendChild(nm);
  if (c.effects && c.effects.length) {
    const fx = document.createElement("div");
    fx.className = "c-fx";
    fx.textContent = "✦ " + c.effects.map((f) => f.id).join(" · ");
    el.appendChild(fx);
  }
  const tl = document.createElement("div"); tl.className = "trim l";
  const trr = document.createElement("div"); trr.className = "trim r";
  el.appendChild(tl); el.appendChild(trr);

  el.addEventListener("pointerdown", (e) => {
    if (e.target.classList.contains("trim")) return;
    S.selectedClip = c.id;
    document.querySelectorAll(".clip.selected").forEach((x) => x.classList.remove("selected"));
    el.classList.add("selected");
    renderProps();
    const startX = e.clientX, startLeft = c.start;
    S.dragging = { type: "move", clip: c, startX, startLeft };
    try { el.setPointerCapture(e.pointerId); } catch (err) { /* synthetic events */ }
    e.preventDefault();
  });
  el.addEventListener("pointermove", (e) => {
    if (!S.dragging) return;
    if (S.dragging.type === "move" && S.dragging.clip.id === c.id) {
      const dx = (e.clientX - S.dragging.startX) / S.zoom;
      el.style.left = Math.max(0, S.dragging.startLeft + dx) * S.zoom + "px";
    }
  });
  el.addEventListener("pointerup", async (e) => {
    if (!S.dragging || S.dragging.clip.id !== c.id) return;
    const d = S.dragging; S.dragging = null;
    if (d.type === "move") {
      const dx = (e.clientX - d.startX) / S.zoom;
      if (Math.abs(dx) > 0.03) {
        await action("move_clip", { id: c.id, track: c.track, start: Math.max(0, d.startLeft + dx) });
        scheduleRefresh();
      } else {
        // click = select; playhead might move with shift
      }
    }
  });

  // trimming
  for (const [handle, side] of [[tl, "l"], [trr, "r"]]) {
    handle.addEventListener("pointerdown", (e) => {
      e.stopPropagation();
      try { handle.setPointerCapture(e.pointerId); } catch (err) { /* synthetic events */ }
      S.dragging = { type: "trim" + side, clip: c, start: e.clientX, start: c.start, dur: c.duration, offset: c.offset };
    });
    handle.addEventListener("pointermove", (e) => {
      const d = S.dragging;
      if (!d || d.clip.id !== c.id || d.type !== "trim" + side) return;
      const dx = (e.clientX - d.startX) / S.zoom;
      if (side === "r") {
        el.style.width = Math.max(14, (d.dur + dx) * S.zoom) + "px";
      } else {
        const ns = Math.max(0, d.start + dx);
        el.style.left = ns * S.zoom + "px";
        el.style.width = Math.max(14, (d.dur - (ns - d.start)) * S.zoom) + "px";
      }
    });
    handle.addEventListener("pointerup", async (e) => {
      const d = S.dragging;
      if (!d || d.clip.id !== c.id || d.type !== "trim" + side) return;
      S.dragging = null;
      const dx = (e.clientX - d.startX) / S.zoom;
      if (side === "r") {
        await action("trim_clip", { id: c.id, start: d.start, duration: Math.max(0.1, d.dur + dx), offset: d.offset });
      } else {
        const ns = Math.max(0, d.start + dx);
        const shift = ns - d.start;
        await action("trim_clip", { id: c.id, start: ns, duration: Math.max(0.1, d.dur - shift), offset: Math.max(0, d.offset + shift) });
      }
      scheduleRefresh();
    });
  }
  return el;
}

/* ---------- Properties panel ---------- */
const PROP_DEFS = [
  { key: "opacity", label: "Opacity", min: 0, max: 1, step: 0.01 },
  { key: "scale", label: "Scale", min: 0.1, max: 3, step: 0.01 },
  { key: "x", label: "Position X", min: -1, max: 1, step: 0.01 },
  { key: "y", label: "Position Y", min: -1, max: 1, step: 0.01 },
  { key: "rotation", label: "Rotation°", min: -180, max: 180, step: 1 },
  { key: "fade_in", label: "Fade In (s)", min: 0, max: 3, step: 0.05 },
  { key: "fade_out", label: "Fade Out (s)", min: 0, max: 3, step: 0.05 },
  { key: "gain", label: "Gain", min: 0, max: 2, step: 0.01 },
  { key: "pan", label: "Pan", min: -1, max: 1, step: 0.01 },
  { key: "speed", label: "Speed", min: 0.25, max: 4, step: 0.01 },
];
const BLEND_MODES = ["Normal", "Add", "Multiply", "Screen", "Overlay", "Difference"];

function renderProps() {
  const body = $("props-body");
  const st = S.state;
  body.innerHTML = "";
  const clip = st && (st.clips || []).find((c) => c.id === S.selectedClip);
  if (!clip) {
    body.innerHTML = '<div class="hint">Select a clip on the timeline to edit its properties, keyframes and effects.</div>';
    const info = document.createElement("div");
    info.className = "hint";
    info.innerHTML = `Sequence: <b>${st.profile.width}×${st.profile.height}</b> @ ${st.profile.fps} fps · ${st.tracks.length} tracks · ${st.clips.length} clips`;
    body.appendChild(info);
    return;
  }
  const head = document.createElement("div");
  head.className = "prop-section";
  head.textContent = `${clip.media_name || clip.media_id} — clip #${clip.id}`;
  body.appendChild(head);

  const props = clip.props || {};
  for (const def of PROP_DEFS) {
    if (def.key === "gain" || def.key === "pan") {
      // only show for audio-track clips
      const tr = st.tracks[clip.track];
      if (!tr || tr.kind !== 1) continue;
    }
    if (def.key === "opacity" || def.key === "scale" || def.key === "rotation") {
      const tr = st.tracks[clip.track];
      if (tr && tr.kind === 1) continue;
    }
    const val = props[def.key] !== undefined ? props[def.key] : (def.key === "opacity" || def.key === "scale" || def.key === "gain" ? 1 : 0);
    const row = document.createElement("div");
    row.className = "prop-row";
    const lab = document.createElement("label"); lab.textContent = def.label;
    const inp = document.createElement("input");
    inp.type = "range"; inp.min = def.min; inp.max = def.max; inp.step = def.step; inp.value = val;
    const out = document.createElement("span"); out.className = "val"; out.textContent = Number(val).toFixed(2);
    inp.oninput = () => { out.textContent = Number(inp.value).toFixed(2); };
    inp.onchange = async () => {
      await action("set_num", { id: clip.id, key: def.key, value: Number(inp.value) });
      scheduleRefresh();
    };
    row.append(lab, inp, out);
    body.appendChild(row);
  }

  // blend mode
  {
    const row = document.createElement("div"); row.className = "prop-row";
    const lab = document.createElement("label"); lab.textContent = "Blend";
    const sel = document.createElement("select");
    BLEND_MODES.forEach((m, i) => { const o = document.createElement("option"); o.value = i; o.textContent = m; sel.appendChild(o); });
    sel.value = Math.round(props.blend || 0);
    sel.onchange = async () => { await action("set_num", { id: clip.id, key: "blend", value: Number(sel.value) }); scheduleRefresh(); };
    const sp = document.createElement("span"); sp.className = "val"; sp.textContent = "";
    row.append(lab, sel, sp);
    body.appendChild(row);
  }

  // Keyframes
  const kfHead = document.createElement("div");
  kfHead.className = "prop-section";
  kfHead.textContent = "Keyframes @ playhead";
  body.appendChild(kfHead);
  const kfRow = document.createElement("div"); kfRow.className = "kf-row";
  const kfSel = document.createElement("select");
  ["opacity", "scale", "x", "y", "rotation"].forEach((k) => { const o = document.createElement("option"); o.value = k; o.textContent = k; kfSel.appendChild(o); });
  const kfVal = document.createElement("input"); kfVal.type = "number"; kfVal.step = "0.05"; kfVal.value = "1"; kfVal.style.width = "62px";
  const kfAdd = document.createElement("button"); kfAdd.textContent = "◆ Add key";
  kfAdd.onclick = async () => {
    await action("add_keyframe", { id: clip.id, key: kfSel.value, time: (st.playhead || 0), value: Number(kfVal.value) });
    status(`Keyframe ${kfSel.value}=${kfVal.value} at ${fmtTime(st.playhead || 0)}`);
    scheduleRefresh();
  };
  const kfClear = document.createElement("button"); kfClear.textContent = "✕";
  kfClear.title = "Clear keyframes for property";
  kfClear.onclick = async () => { await action("clear_keyframes", { id: clip.id, key: kfSel.value }); scheduleRefresh(); };
  kfRow.append(kfSel, kfVal, kfAdd, kfClear);
  body.appendChild(kfRow);
  const kfs = props.keyframes || {};
  for (const [key, list] of Object.entries(kfs)) {
    const d = document.createElement("div");
    d.className = "hint";
    d.textContent = `${key}: ` + list.map((k) => `${k.t.toFixed(2)}s→${Number(k.v).toFixed(2)}`).join(", ");
    body.appendChild(d);
  }

  // Effects stack
  const fxHead = document.createElement("div");
  fxHead.className = "prop-section";
  fxHead.textContent = "Effect stack";
  body.appendChild(fxHead);
  const fx = clip.effects || [];
  if (!fx.length) {
    const h = document.createElement("div"); h.className = "hint"; h.textContent = "No effects yet — pick one from the Effects panel.";
    body.appendChild(h);
  }
  const catalog = (st.effects_catalog || []);
  fx.forEach((inst, idx) => {
    const def = catalog.find((d) => d.id === inst.id) || { name: inst.id, params: [] };
    const box = document.createElement("div");
    box.className = "fx-stack-item" + (inst.enabled === false ? " disabled" : "");
    const hd = document.createElement("div"); hd.className = "fx-head";
    const en = document.createElement("input"); en.type = "checkbox"; en.checked = inst.enabled !== false;
    en.onchange = async () => { await action("enable_effect", { id: clip.id, index: idx, enabled: en.checked }); scheduleRefresh(); };
    const nm = document.createElement("span"); nm.textContent = def.name || inst.id;
    const sp = document.createElement("span"); sp.className = "spacer";
    const rm = document.createElement("button"); rm.textContent = "✕"; rm.title = "Remove effect";
    rm.onclick = async () => { await action("remove_effect", { id: clip.id, index: idx }); scheduleRefresh(); };
    hd.append(en, nm, sp, rm);
    box.appendChild(hd);
    for (const pd of def.params || []) {
      const val = inst.params && inst.params[pd.name] !== undefined ? inst.params[pd.name] : pd.def;
      const row = document.createElement("div"); row.className = "fx-param";
      const lab = document.createElement("label"); lab.textContent = pd.label || pd.name;
      const inp = document.createElement("input");
      inp.type = "range"; inp.min = pd.min; inp.max = pd.max; inp.step = pd.step || 0.01; inp.value = val;
      const out = document.createElement("span"); out.className = "val"; out.textContent = Number(val).toFixed(2);
      inp.oninput = () => { out.textContent = Number(inp.value).toFixed(2); };
      inp.onchange = async () => {
        await action("set_effect_param", { id: clip.id, index: idx, param: pd.name, value: Number(inp.value) });
        scheduleRefresh();
      };
      row.append(lab, inp, out);
      box.appendChild(row);
    }
    body.appendChild(box);
  });
}

function renderCatalog() {
  const cat = (S.state && S.state.effects_catalog) || [];
  const el = $("fx-catalog");
  el.innerHTML = "";
  const groups = {};
  for (const d of cat) (groups[d.category || "Other"] = groups[d.category || "Other"] || []).push(d);
  for (const [g, defs] of Object.entries(groups)) {
    const h = document.createElement("div"); h.className = "fx-cat"; h.textContent = g;
    el.appendChild(h);
    for (const d of defs) {
      const chip = document.createElement("span");
      chip.className = "fx-chip" + (d.category === "Lua" ? " lua" : "");
      chip.textContent = d.name;
      chip.title = d.description || d.name;
      chip.onclick = async () => {
        if (!S.selectedClip) { status("Select a clip first, then click an effect to add it."); return; }
        const r = await action("add_effect", { id: S.selectedClip, effect: d.id });
        if (r.ok) status(`Added effect: ${d.name}`);
        scheduleRefresh();
      };
      el.appendChild(chip);
    }
  }
}

function renderUiConfig() {
  const cfg = (S.state && S.state.ui) || {};
  // handlers is a list of Lua function names exported by ui.config.handlers
  let handlers = cfg.handlers || [];
  if (!Array.isArray(handlers)) handlers = Object.keys(handlers).map((k) => handlers[k]);
  const btns = $("automation-btns");
  btns.innerHTML = "";
  const labels = {
    auto_intro: "⚡ Auto Intro", apply_film_grade: "🎞 Film Grade", beat_grid: "🥁 Beat Grid",
    export_1080p: "⬆ 1080p", render_still: "🖼 Still", vhs_all: "📼 VHS All",
  };
  for (const fn of handlers) {
    const b = document.createElement("button");
    b.textContent = labels[fn] || fn;
    b.title = `Lua handler: ${fn}()`;
    b.onclick = async () => {
      const r = await post("/api/lua/call", { function: fn, args: {} });
      status(r.ok ? `Lua ${fn}: ${JSON.stringify(r.result)}` : `Lua error: ${r.error}`);
      setTimeout(() => refresh(true), 80);
    };
    btns.appendChild(b);
  }
}

/* ---------- Preview ---------- */
function schedulePreview() {
  if (S.previewBusy) { S.previewDirty = true; return; }
  if (!S.previewDirty) return;
  S.previewDirty = false;
  S.previewBusy = true;
  const st = S.state;
  const t = st ? st.playhead || 0 : 0;
  const w = 640, h = 360;
  const img = new Image();
  const url = `/api/frame?time=${t.toFixed(3)}&w=${w}&h=${h}&q=80&_=${Date.now()}`;
  img.onload = () => {
    $("preview-img").src = url;
    $("preview-empty").style.display = "none";
    S.previewBusy = false;
    if (S.previewDirty) schedulePreview();
  };
  img.onerror = () => {
    S.previewBusy = false;
    $("preview-empty").style.display = "";
  };
  img.src = url;
}

async function seekTo(t) {
  S.state.playhead = Math.max(0, t);
  await post("/api/playhead", { time: S.state.playhead, playing: S.playing });
  updatePlayhead();
  updateScrub();
  schedulePreview();
}

let playing = false, playTimer = null;
async function togglePlay() {
  playing = !playing;
  S.playing = playing;
  $("btn-play").textContent = playing ? "⏸" : "▶";
  await post("/api/playhead", { time: S.state.playhead || 0, playing });
  if (playing) {
    const fps = (S.state.profile && S.state.profile.fps) || 24;
    const startWall = performance.now();
    const startT = S.state.playhead || 0;
    const dur = S.state.duration || 0;
    clearInterval(playTimer);
    playTimer = setInterval(() => {
      const t = startT + (performance.now() - startWall) / 1000;
      if (t >= dur) { togglePlay(); return; }
      S.state.playhead = t;
      updatePlayhead(); updateScrub();
      S.previewDirty = true;
      schedulePreview();
    }, 1000 / Math.min(fps, 16));
  } else {
    clearInterval(playTimer);
  }
}

const TRACK_HEAD_W = 120;
function updatePlayhead() {
  const st = S.state; if (!st) return;
  $("playhead").style.left = (TRACK_HEAD_W + (st.playhead || 0) * S.zoom) + "px";
  $("timecode").textContent = fmtTime(st.playhead || 0);
}
function updateScrub() {
  const st = S.state; if (!st) return;
  const dur = Math.max(st.duration || 0, 1);
  $("scrub").max = dur;
  $("scrub").value = Math.min(dur, st.playhead || 0);
}

function renderExportBar() {
  const ex = (S.state && S.state.export) || {};
  const bar = $("export-bar");
  if (ex.active) {
    bar.classList.remove("hidden");
    $("export-fill").style.width = `${Math.round((ex.progress || 0) * 100)}%`;
    $("export-status").textContent = `${Math.round((ex.progress || 0) * 100)}% — ${ex.status || ""}`;
  } else {
    bar.classList.add("hidden");
  }
}

let exportPoll = null;
function startExportPolling() {
  clearInterval(exportPoll);
  exportPoll = setInterval(async () => {
    try {
      const p = await api("/api/export/progress");
      const bar = $("export-bar");
      if (p.active) {
        bar.classList.remove("hidden");
        $("export-fill").style.width = `${Math.round((p.progress || 0) * 100)}%`;
        $("export-status").textContent = `${Math.round((p.progress || 0) * 100)}% — ${p.status || ""}`;
      } else {
        clearInterval(exportPoll);
        const lastStatus = p.status;
        bar.classList.add("hidden");
        if (p.error) status("Export failed: " + p.error);
        else if (lastStatus === "done") {
          status("Export complete: " + (p.path || ""));
          S.lastExport = p.path;
          refresh(false);
        }
      }
    } catch (e) { /* ignore */ }
  }, 400);
}

/* ---------- Console ---------- */
async function runLua() {
  const code = $("console-input").value;
  if (!code.trim()) return;
  S.consoleHistory.push(code);
  S.historyIdx = S.consoleHistory.length;
  const out = $("console-output");
  out.textContent += `\n> ${code.split("\n")[0]}\n`;
  try {
    const r = await post("/api/console", { code });
    if (r.output) out.textContent += r.output + "\n";
    if (!r.ok) out.textContent += `error: ${r.error}\n`;
    out.scrollTop = out.scrollHeight;
    refresh(true);
  } catch (e) {
    out.textContent += `network error: ${e.message}\n`;
  }
}

/* ---------- Export ---------- */
async function doExport() {
  const name = `lumen-${Date.now()}.mp4`;
  status("Starting export…");
  const r = await post("/api/export", { path: "exports/" + name, width: 0, height: 0 });
  if (!r.ok) { status("Export failed: " + (r.error || "")); return; }
  $("export-bar").classList.remove("hidden");
  $("export-fill").style.width = "0%";
  startExportPolling();
}

/* ---------- Global events ---------- */
function bindEvents() {
  $("btn-play").onclick = togglePlay;
  $("btn-home").onclick = () => seekTo(0);
  $("btn-end").onclick = () => seekTo(S.state ? S.state.duration || 0 : 0);
  $("scrub").oninput = () => seekTo(Number($("scrub").value));
  $("zoom").oninput = () => { S.zoom = Number($("zoom").value); renderTimeline(); updatePlayhead(); };

  $("btn-undo").onclick = async () => { await action("undo"); scheduleRefresh(); };
  $("btn-redo").onclick = async () => { await action("redo"); scheduleRefresh(); };
  $("btn-export").onclick = doExport;
  $("btn-export-cancel").onclick = async () => { await post("/api/export/cancel", {}); status("Export cancelled"); };
  $("btn-split").onclick = async () => {
    if (!S.selectedClip) { status("Select a clip to split"); return; }
    const r = await action("split_clip", { id: S.selectedClip, at: (S.state.playhead || 0) - (S.state.clips.find(c => c.id === S.selectedClip)?.start || 0) });
    if (r.ok) status("Clip split at playhead");
    scheduleRefresh();
  };
  $("btn-dup").onclick = async () => {
    if (!S.selectedClip) return;
    await action("duplicate_clip", { id: S.selectedClip });
    scheduleRefresh();
  };
  $("btn-del").onclick = async () => {
    if (!S.selectedClip) return;
    await action("remove_clip", { id: S.selectedClip });
    S.selectedClip = null;
    scheduleRefresh();
  };
  $("btn-addtrack").onclick = async () => {
    await action("add_track", { kind: 0, name: "V" + (S.state.tracks.length + 1) });
    scheduleRefresh();
  };
  $("btn-save").onclick = async () => {
    const name = prompt("Save project as (name in projects/):", "my-project.lumen.json");
    if (!name) return;
    const r = await action("save_project", { path: name });
    status(r.ok ? `Saved to projects/${name}` : "Save failed");
  };
  $("btn-load").onclick = async () => {
    const name = prompt("Load project from projects/:", "my-project.lumen.json");
    if (!name) return;
    const r = await action("load_project", { path: name });
    status(r.ok ? `Loaded ${name}` : "Load failed");
    scheduleRefresh();
  };
  $("btn-import").onclick = async () => {
    const path = prompt("Absolute path or filename in media/ to import:");
    if (!path) return;
    const r = await post("/api/import", { path });
    status(r.ok ? `Imported ${r.id}` : "Import failed: " + (r.error || ""));
    refresh(true);
  };
  $("btn-scan").onclick = async () => { await action("scan"); status("Rescanned media/"); refresh(true); };
  $("btn-generate").onclick = async () => {
    const kind = $("gen-kind").value;
    status(`Generating ${kind} clip… (FFmpeg encode in C++)`);
    const r = await action("generate", { kind, name: kind, duration: 5 });
    status(r.ok ? `Generated ${kind} clip` : "Generation failed");
    refresh(true);
  };
  $("btn-run-lua").onclick = runLua;
  $("console-input").onkeydown = (e) => {
    if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) { e.preventDefault(); runLua(); }
    if (e.key === "ArrowUp" && (e.ctrlKey || e.metaKey)) {
      e.preventDefault();
      if (S.historyIdx > 0) { S.historyIdx--; $("console-input").value = S.consoleHistory[S.historyIdx]; }
    }
    if (e.key === "ArrowDown" && (e.ctrlKey || e.metaKey)) {
      e.preventDefault();
      if (S.historyIdx < S.consoleHistory.length - 1) { S.historyIdx++; $("console-input").value = S.consoleHistory[S.historyIdx]; }
      else { S.historyIdx = S.consoleHistory.length; $("console-input").value = ""; }
    }
  };
  $("btn-reload-lua").onclick = async () => {
    const r = await post("/api/lua/reload", {});
    status(r.ok ? "Lua scripts reloaded" : "Reload failed: " + (r.error || ""));
    refresh(true);
  };
  $("proj-name").onchange = async () => {
    await post("/api/console", { code: `ve.project.name(${JSON.stringify($("proj-name").value)})` });
    scheduleRefresh();
  };
  $("profile-sel").onchange = async () => {
    const [w, h, fps] = $("profile-sel").value.split("x").map(Number);
    await action("set_profile", { width: w, height: h, fps, sample_rate: 44100 });
    scheduleRefresh();
  };

  // keyboard shortcuts
  window.addEventListener("keydown", (e) => {
    const tag = (e.target.tagName || "").toLowerCase();
    if (tag === "input" || tag === "textarea" || tag === "select") return;
    if (e.key === " ") { e.preventDefault(); togglePlay(); }
    else if (e.key === "b" || e.key === "B") $("btn-split").click();
    else if (e.key === "Delete" || e.key === "Backspace") $("btn-del").click();
    else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "z") { e.preventDefault(); e.shiftKey ? $("btn-redo").click() : $("btn-undo").click(); }
    else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "d") { e.preventDefault(); $("btn-dup").click(); }
    else if (e.key === "ArrowLeft") seekTo((S.state.playhead || 0) - (1 / 24));
    else if (e.key === "ArrowRight") seekTo((S.state.playhead || 0) + (1 / 24));
    else if (e.key === "Home") seekTo(0);
  });
  window.addEventListener("resize", () => { renderTimeline(); updatePlayhead(); });
}

/* ---------- Boot ---------- */
async function boot() {
  bindEvents();
  await refresh(true);
  // Periodic light refresh to pick up Lua toasts & export state
  setInterval(async () => {
    try {
      const st = await api("/api/state");
      if (!S.state || st.duration !== S.state.duration || (st.clips || []).length !== (S.state.clips || []).length) {
        S.state = st; renderAll();
      } else {
        S.state = st;
      }
    } catch (e) { /* engine restarting */ }
  }, 2000);
}
boot();
