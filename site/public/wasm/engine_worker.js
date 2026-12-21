"use strict";

// Emscripten spawns pthread sub-workers with `new Worker(self.location.href, { name: "em-pthread" })`.
// When invoked as a pthread worker, load the MT module directly so it joins the pthread pool.
if (self.name === "em-pthread") {
  importScripts("./mmchess_wasm_mt.js");
} else {

// Browser Web Worker running MMChess 4.14 MMNNUE05 in WebAssembly (zero server CPU).
// Automatically selects multi-threaded SIMD128 (when crossOriginIsolated) or single-threaded SIMD128.

const WDL_PARAM_KNOTS = [
  [8.0, 415.0, 140.0],
  [11.0, 380.0, 158.0],
  [14.0, 315.0, 175.0],
  [18.0, 260.0, 200.0],
  [23.0, 212.0, 220.0],
  [28.0, 188.0, 230.0],
  [34.0, 160.0, 218.0],
  [40.0, 137.0, 205.0],
];

function interpA(pieceCount) {
  const x = Number(pieceCount) || 24;
  if (x <= WDL_PARAM_KNOTS[0][0]) return WDL_PARAM_KNOTS[0][1];
  if (x >= WDL_PARAM_KNOTS[WDL_PARAM_KNOTS.length - 1][0]) {
    return WDL_PARAM_KNOTS[WDL_PARAM_KNOTS.length - 1][1];
  }
  for (let i = 0; i < WDL_PARAM_KNOTS.length - 1; i++) {
    const [x0, a0] = WDL_PARAM_KNOTS[i];
    const [x1, a1] = WDL_PARAM_KNOTS[i + 1];
    if (x >= x0 && x <= x1) {
      return a0 + ((x - x0) / (x1 - x0)) * (a1 - a0);
    }
  }
  return 212.0;
}

function normalizeRawCp(rawCp, pieceCount) {
  const a = interpA(pieceCount);
  return Math.round((100.0 * rawCp) / a);
}

function formatCpWhite(cp) {
  const h = Math.round(cp);
  if (h === 0) return "0.00";
  return `${h > 0 ? "+" : ""}${(h / 100).toFixed(2)}`;
}

function cpToWhitePct(cp) {
  const x = Math.max(-2500, Math.min(2500, cp));
  const expScore = 1.0 / (1.0 + Math.exp(-0.00368208 * x));
  return Math.round(Math.max(4.0, Math.min(96.0, 100.0 * expScore)) * 10) / 10;
}

let wasmMod = null;
let isThreaded = false;
let initialized = false;
let initPromise = null;
let activeSearch = null; // { id, stmSign, pieceCount, multipv, curDepth, linesByIdx, prevLines, lastNodes, lastTimeMs, cancelled }
let pendingSearch = null; // latest queued search message waiting for activeSearch to emit bestmove
let pendingOptions = null; // latest setOptions message queued while activeSearch is running
let pendingClearTT = false;
let drainTimer = null;

function scheduleDrain() {
  if (drainTimer != null) return;
  drainTimer = setTimeout(() => {
    drainTimer = null;
    drainPending();
  }, 0);
}

function drainPending() {
  if (activeSearch || !wasmMod) return;
  if (pendingOptions) {
    const opts = pendingOptions;
    pendingOptions = null;
    const t = isThreaded ? Math.max(1, Math.min(8, Number(opts.threads) || 1)) : 1;
    const h = Math.max(4, Math.min(64, Number(opts.hashMb) || 32));
    wasmMod.ccall("wasm_set_options", null, ["number", "number"], [t, h]);
  }
  if (pendingClearTT) {
    pendingClearTT = false;
    wasmMod.ccall("wasm_clear_tt", null, [], []);
  }
  if (pendingSearch) {
    const next = pendingSearch;
    pendingSearch = null;
    startSearchNow(next);
  }
}

function stmSortKey(item, stmSign) {
  if (item.mate != null) {
    const sm = stmSign * item.mate;
    return sm > 0 ? [4, -sm, item.depth, -item.multipv] : [0, Math.abs(sm), item.depth, -item.multipv];
  }
  const raw = item.rawCp != null ? item.rawCp : (item.cp || 0);
  return [2, stmSign * raw, item.depth, -item.multipv];
}

function cmpKeys(a, b) {
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return a[i] > b[i] ? 1 : -1;
  }
  return 0;
}

function mergeLines(curMap, prevList, limit, stmSign) {
  const out = [];
  const seen = new Set();
  for (const k of Object.keys(curMap).map(Number).sort((a, b) => a - b)) {
    const item = curMap[k];
    const mv = item.pv && item.pv[0];
    if (mv) seen.add(mv);
    out.push(item);
    if (out.length >= limit) break;
  }
  if (out.length < limit) {
    for (const item of prevList) {
      const mv = item.pv && item.pv[0];
      if (mv && seen.has(mv)) continue;
      if (mv) seen.add(mv);
      out.push(item);
      if (out.length >= limit) break;
    }
  }
  out.sort((a, b) => cmpKeys(stmSortKey(b, stmSign), stmSortKey(a, stmSign)));
  return out.map((item, idx) => ({ ...item, multipv: idx + 1 }));
}

function parseInfoLine(line, stmSign, pieceCount) {
  if (!line.startsWith("info ") || !line.includes(" score ") || !line.includes(" pv ")) return null;
  const dm = line.match(/\bdepth\s+(\d+)/);
  const mpvm = line.match(/\bmultipv\s+(\d+)/);
  const nm = line.match(/\bnodes\s+(\d+)/);
  const tm = line.match(/\btime\s+(\d+)/);
  const depth = dm ? parseInt(dm[1], 10) : 1;
  const multipv = mpvm ? parseInt(mpvm[1], 10) : 1;
  const nodes = nm ? parseInt(nm[1], 10) : 0;
  const timeMs = tm ? parseInt(tm[1], 10) : 0;

  const scorePart = line.split(" score ", 2)[1].split(" nodes ", 2)[0].trim();
  const pvPart = line.split(" pv ", 2)[1].trim();
  const pvTokens = pvPart.split(/\s+/).filter(t => t && t !== "(tb)" && t !== "(tb5-only)");
  if (!pvTokens.length) return null;

  let cp = null;
  let rawCp = null;
  let mate = null;
  let display = "0.00";
  let whitePct = 50.0;

  if (scorePart.startsWith("mate ")) {
    const rawM = parseInt(scorePart.split(/\s+/)[1], 10);
    mate = stmSign * rawM;
    display = mate > 0 ? `M${mate}` : `-M${Math.abs(mate)}`;
    whitePct = mate > 0 ? 100.0 : 0.0;
  } else {
    const m = scorePart.match(/cp\s+(-?\d+)/);
    const rawStm = m ? parseInt(m[1], 10) : 0;
    rawCp = stmSign * rawStm;
    cp = normalizeRawCp(rawCp, pieceCount);
    display = formatCpWhite(cp);
    whitePct = cpToWhitePct(cp);
  }

  return { depth, multipv, nodes, timeMs, cp, rawCp, mate, tb: null, display, whitePct, pv: pvTokens };
}

function startSearchNow(msg) {
  const multipv = Math.max(1, Math.min(5, Number(msg.multipv) || 1));
  const movetime = Math.max(0, Number(msg.movetime) || 0);
  const maxDepth = Math.max(0, Number(msg.maxDepth) || 0);
  const maxNodes = Math.max(0, Number(msg.maxNodes) || 0);
  const pieceCount = Number(msg.pieceCount) || 24;
  const stmSign = msg.stmSign === -1 ? -1 : 1;
  const id = Number(msg.id) || 1;
  const fen = String(msg.fen || "");
  const movesStr = Array.isArray(msg.moves) ? msg.moves.join(" ") : String(msg.moves || "");

  if (msg.threads != null && isThreaded) {
    const t = Math.max(1, Math.min(8, Number(msg.threads) || 1));
    const h = Math.max(4, Math.min(64, Number(msg.hashMb) || 32));
    wasmMod.ccall("wasm_set_options", null, ["number", "number"], [t, h]);
  }

  activeSearch = {
    id,
    stmSign,
    pieceCount,
    multipv,
    curDepth: 0,
    linesByIdx: {},
    prevLines: [],
    lastNodes: 0,
    lastTimeMs: 0,
    cancelled: false,
  };
  wasmMod.ccall(
    "wasm_start_search",
    null,
    ["string", "string", "number", "number", "number", "number", "number"],
    [fen, movesStr, multipv, movetime, maxDepth, maxNodes, id]
  );
}

function handleStdoutLine(text) {
  const line = String(text || "").trim();
  if (!line) return;

  if (line.startsWith("bestmove ")) {
    const parts = line.split(/\s+/);
    const move = parts[1] || "0000";
    const idIdx = parts.indexOf("id");
    const msgId = idIdx >= 0 && parts[idIdx + 1] ? parseInt(parts[idIdx + 1], 10) : (activeSearch ? activeSearch.id : 0);
    if (activeSearch && activeSearch.id === msgId) {
      const finished = activeSearch;
      activeSearch = null;
      if (!finished.cancelled) {
        const ordered = mergeLines(finished.linesByIdx, finished.prevLines, finished.multipv, finished.stmSign);
        self.postMessage({
          type: "bestmove",
          id: msgId,
          move,
          depth: finished.curDepth,
          nodes: finished.lastNodes,
          timeMs: finished.lastTimeMs,
          lines: ordered,
        });
      }
      if (pendingSearch || pendingOptions || pendingClearTT) {
        scheduleDrain();
      }
    }
    return;
  }

  if (!activeSearch || activeSearch.cancelled) return;
  const parsed = parseInfoLine(line, activeSearch.stmSign, activeSearch.pieceCount);
  if (!parsed) return;
  if (parsed.depth > activeSearch.curDepth) {
    if (Object.keys(activeSearch.linesByIdx).length > 0) {
      activeSearch.prevLines = mergeLines(activeSearch.linesByIdx, activeSearch.prevLines, activeSearch.multipv, activeSearch.stmSign);
    }
    activeSearch.curDepth = parsed.depth;
    activeSearch.linesByIdx = {};
  } else if (parsed.depth < activeSearch.curDepth) {
    return;
  }
  activeSearch.linesByIdx[parsed.multipv] = parsed;
  activeSearch.lastNodes = parsed.nodes;
  activeSearch.lastTimeMs = parsed.timeMs;
  const ordered = mergeLines(activeSearch.linesByIdx, activeSearch.prevLines, activeSearch.multipv, activeSearch.stmSign);
  self.postMessage({
    type: "info",
    id: activeSearch.id,
    depth: activeSearch.curDepth,
    nodes: activeSearch.lastNodes,
    timeMs: activeSearch.lastTimeMs,
    lines: ordered,
  });
}

async function ensureInit(opts = {}) {
  if (initialized) return;
  if (initPromise) return initPromise;

  initPromise = (async () => {
    const canThreads = Boolean(self.crossOriginIsolated && typeof SharedArrayBuffer !== "undefined");
    self.postMessage({ type: "status", status: "loading", message: canThreads ? "Loading WASM engine (multi-thread SIMD)…" : "Loading WASM engine (single-thread SIMD)…" });

    let mod;
    let weightRes;
    const weightPromise = fetch("./nnue_v2_best.bin");
    if (canThreads) {
      try {
        importScripts("./mmchess_wasm_mt.js");
        mod = await self.createMMChessWasmMT({
          print: handleStdoutLine,
          printErr: (t) => console.warn("[wasm-mt]", t),
          locateFile: (p) => `./${p}`,
        });
        isThreaded = true;
      } catch (err) {
        console.warn("MT WASM load failed, falling back to ST:", err);
        self.postMessage({ type: "status", status: "loading", message: "Loading WASM engine (single-thread SIMD)…" });
        importScripts("./mmchess_wasm_st.js");
        mod = await self.createMMChessWasmST({
          print: handleStdoutLine,
          printErr: (t) => console.warn("[wasm-st]", t),
          locateFile: (p) => `./${p}`,
        });
        isThreaded = false;
      }
    } else {
      importScripts("./mmchess_wasm_st.js");
      mod = await self.createMMChessWasmST({
        print: handleStdoutLine,
        printErr: (t) => console.warn("[wasm-st]", t),
        locateFile: (p) => `./${p}`,
      });
      isThreaded = false;
    }
    weightRes = await weightPromise;

    if (!weightRes.ok) throw new Error(`Failed to fetch NNUE weights (HTTP ${weightRes.status})`);
    const weightBytes = new Uint8Array(await weightRes.arrayBuffer());
    mod.FS.writeFile("/nnue.bin", weightBytes);

    const hashMb = Math.max(4, Math.min(64, Number(opts.hashMb) || 32));
    const ok = mod.ccall("wasm_init", "number", ["string", "number"], ["/nnue.bin", hashMb]);
    if (!ok) throw new Error("wasm_init failed to load MMNNUE05 weights");

    const maxThreads = isThreaded ? Math.max(1, Math.min(8, Number(opts.threads) || 2)) : 1;
    mod.ccall("wasm_set_options", null, ["number", "number"], [maxThreads, hashMb]);

    wasmMod = mod;
    initialized = true;
    self.postMessage({
      type: "ready",
      threaded: isThreaded,
      threads: maxThreads,
      hashMb,
    });
  })().catch((err) => {
    initPromise = null;
    self.postMessage({ type: "error", message: err?.message || String(err) });
    throw err;
  });

  return initPromise;
}

self.onmessage = async (ev) => {
  const msg = ev.data;
  if (!msg || !msg.type) return;

  try {
    if (msg.type === "init") {
      await ensureInit(msg);
      return;
    }

    if (msg.type === "stop") {
      pendingSearch = null;
      if (activeSearch) activeSearch.cancelled = true;
      if (wasmMod) wasmMod.ccall("wasm_request_stop", null, [], []);
      return;
    }

    if (msg.type === "setOptions") {
      await ensureInit(msg);
      if (activeSearch || drainTimer != null) {
        pendingOptions = msg;
        return;
      }
      const t = isThreaded ? Math.max(1, Math.min(8, Number(msg.threads) || 1)) : 1;
      const h = Math.max(4, Math.min(64, Number(msg.hashMb) || 32));
      wasmMod.ccall("wasm_set_options", null, ["number", "number"], [t, h]);
      return;
    }

    if (msg.type === "clearTT") {
      await ensureInit(msg);
      if (activeSearch || drainTimer != null) {
        pendingClearTT = true;
        return;
      }
      wasmMod.ccall("wasm_clear_tt", null, [], []);
      return;
    }

    if (msg.type === "search") {
      await ensureInit(msg);
      if (activeSearch) {
        activeSearch.cancelled = true;
        pendingSearch = msg;
        if (wasmMod) wasmMod.ccall("wasm_request_stop", null, [], []);
        return;
      }
      if (drainTimer != null || pendingOptions || pendingClearTT) {
        pendingSearch = msg;
        scheduleDrain();
        return;
      }
      startSearchNow(msg);
    }
  } catch (err) {
    self.postMessage({ type: "error", message: err?.message || String(err), id: msg.id });
  }
};

} // end non-pthread worker guard
