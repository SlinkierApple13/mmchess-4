"use strict";

const chess = MMChess4;
const analysisLib = typeof MMChessAnalysis !== "undefined" ? MMChessAnalysis : null;
const tb = typeof MMChessTB !== "undefined" ? MMChessTB : null;
const $ = id => document.getElementById(id);

const ASSETS = { K: "king", Q: "queen", S: "spearman", R: "rook", M: "marquis", B: "bishop", N: "knight", C: "catapult", P: "pawn" };
const ROYALS_FEN = "3qk4/9/9/9/9/9/9/9/9/3QK4 w - - 0 1";
const MARK_COLORS = ["#15781b", "#a3272b", "#2458a5", "#bd7600"];
const AI_LEVELS = {
  1: { label: "Beginner", movetime: 150, maxDepth: 4 },
  2: { label: "Casual", movetime: 300, maxDepth: 6 },
  3: { label: "Club", movetime: 700, maxDepth: 0 },
  4: { label: "Master", movetime: 1800, maxDepth: 0 },
  5: { label: "Max (WASM)", movetime: 4000, maxDepth: 0 },
};

// Persistent settings
const STORE = {
  theme: "mmchess-theme",
  sound: "mmchess4-sound",
  guest: "mmchess-guest-name",
  threads: "mmchess-wasm-threads",
  seatPrefix: "mmchess-seat-",
  activeGame: "mmchess-active-game",
};

// Global state
let currentUser = null;
let guestName = "Guest";
let soundEnabled = true;
let theme = document.documentElement.dataset.theme === "light" ? "light" : "dark";
let view = "lobby"; // lobby | players | workspace
let mode = "local"; // local | ai | online | spectate | analysis | editor

// WebSocket / Lobby state
let ws = null;
let wsReconnectMs = 1000;
let wsConnected = false;
let lobbyState = { onlineCount: 0, seeks: [], ongoing: [], stats: { users: 0, finishedGames: 0 } };
let mySeekId = null;
let myInviteCode = null;
let qpRated = false;
let cgRated = false;
let cgColor = "random";
let authTab = "login";
let activeProfileUser = null;
let profileGamesOffset = 0;
let profileGamesTotal = 0;
let profileLoadingMore = false;

// Board / game state
let game = chess.startGame();
let cursor = 0;
let flipped = false;
let selection = null;
let focusedSquare = 0;
let dragSource = null;
let dragTarget = null;
let markGesture = null;
let finishMovement = null;
let suppressClickUntil = 0;
let lastDraggedOnlineMove = null;
const marks = new Map();
const cells = [];
const fileLabels = [];
const rankLabels = [];
const sounds = {};
let notationFormat = "fen";

// Online game state
let onlineGame = null;      // snapshot from server
let onlineLocalSide = null; // 'w' | 'b' | null
let clockSyncBase = 0;      // performance.now() when snapshot received
let resumeGameInfo = null;
let pendingJoinGameId = null;

function setStoredActiveGame(gameId) {
  try {
    if (gameId) localStorage.setItem(STORE.activeGame, gameId);
    else localStorage.removeItem(STORE.activeGame);
  } catch {}
}

function syncActiveGameTracking(snap, side) {
  if (!snap) return;
  if (snap.status === "playing" && side) {
    setStoredActiveGame(snap.id);
    resumeGameInfo = {
      id: snap.id,
      side,
      opponent: side === "w" ? snap.black.name : snap.white.name,
      tcBaseMs: snap.tcBaseMs,
      tcIncMs: snap.tcIncMs,
      rated: snap.rated,
      yourTurn: snap.turn === side,
    };
  } else if (snap.status !== "playing") {
    if (resumeGameInfo?.id === snap.id) resumeGameInfo = null;
    try {
      if (localStorage.getItem(STORE.activeGame) === snap.id) setStoredActiveGame(null);
    } catch {}
  }
}

function renderResumeGameBar() {
  const bar = $("resume-game-bar");
  if (!bar) return;
  const active = (onlineGame && onlineGame.status === "playing" && onlineLocalSide)
    ? {
        id: onlineGame.id,
        opponent: onlineLocalSide === "w" ? onlineGame.black.name : onlineGame.white.name,
        tcBaseMs: onlineGame.tcBaseMs,
        tcIncMs: onlineGame.tcIncMs,
        yourTurn: onlineGame.turn === onlineLocalSide,
      }
    : resumeGameInfo;
  const viewingIt = Boolean(active && view === "workspace" && mode === "online" && onlineGame?.id === active.id);
  bar.hidden = !active || viewingIt;
  if (!bar.hidden) {
    const tcPart = active.tcBaseMs != null ? ` (${fmtTC(active.tcBaseMs, active.tcIncMs)})` : "";
    const text = active.label
      ? active.label
      : `Live game vs ${active.opponent || "opponent"}${tcPart}${active.yourTurn ? " · Your turn" : ""}`;
    $("resume-game-text").textContent = text;
  }
}

function resumeActiveOnlineGame() {
  const activeId = (onlineGame?.status === "playing" && onlineLocalSide) ? onlineGame.id : resumeGameInfo?.id;
  if (!activeId) return;
  if (onlineGame?.id === activeId && onlineGame.status === "playing" && onlineLocalSide) {
    switchPanel("online");
    history.replaceState(null, "", `/?game=${encodeURIComponent(activeId)}`);
    showView("workspace");
    renderWorkspace();
    renderResumeGameBar();
  } else {
    joinGameById(activeId);
  }
}

// AI game state
let aiSide = "b";           // side controlled by WASM
let aiLevel = 3;
let aiThinking = false;
let aiSearchId = 0;

// Editor state
let editor = chess.startPosition();
let editorSource = null;
let editorTool = { kind: "move" };
let editorHistory = [];
let editorHistoryIndex = -1;
let editorDrag = null;
let editorHoverCell = null;

// Analysis state
let analysisRoot = analysisLib ? analysisLib.createTree(chess.startPosition(), chess) : null;
let analysisNode = analysisRoot;
let analysisEnabled = true;
let analysisMultiPv = 3;
let analysisMovetime = 8000;
let analysisThreads = Math.min(4, Math.max(1, navigator.hardwareConcurrency || 2));
let analysisShowArrows = true;
let analysisLines = [];
let analysisLinesNode = null;
let analysisDepth = 0;
let analysisNodes = 0;
let analysisRunning = false;
let analysisDeepening = false;
let analysisHoverArrow = null;
let analysisSearchId = 0;
let analysisDebounce = null;
let treeMenuNode = null;
let bulkAnnotate = null; // { queue, index, total, movetime, waitingReady }
let analysisHeaders = {};

// Eval bar state
let evalBarTargetPct = 50;
let evalBarDisplayPct = 50;
let evalBarVel = 0;
let evalBarLabel = "0.00";
let evalBarWhiteAdv = true;
let evalBarInitialized = false;
let evalBarRaf = 0;
let evalBarLastTs = 0;

// Tablebase state
let bookOpen = false;
let bookReqId = 0;
let bookHoverMark = null;
let tbReader = null;
let tbInitPromise = null;
let tbStatusMsg = "";
let tbServerAvailable = null; // null = untested, true = server API ok, false = fallback HTTP range
let tbLocalOverride = false;
const tbProbeCache = new Map();
const tbProbeInFlight = new Map();

function cacheTbResult(key, val) {
  if (tbProbeCache.has(key)) tbProbeCache.delete(key);
  else if (tbProbeCache.size >= 512) {
    const oldest = tbProbeCache.keys().next().value;
    tbProbeCache.delete(oldest);
  }
  tbProbeCache.set(key, val);
}

// Per-panel isolated state (prevents cross-panel interference)
const panelStore = {
  local: { game: chess.startGame(), cursor: 0, flipped: false, bookOpen: false, notationFormat: "fen", marks: new Map() },
  ai: { initialized: false, game: chess.startGame(), cursor: 0, flipped: false, bookOpen: false, notationFormat: "fen", marks: new Map(), aiSide: "b", aiLevel: 3 },
  online: { game: chess.startGame(), cursor: 0, flipped: false, bookOpen: false, notationFormat: "fen", marks: new Map() },
  analysis: { flipped: false, bookOpen: false, notationFormat: "fen", marks: new Map() },
  editor: { flipped: false, notationFormat: "fen", marks: new Map() },
};

function panelKey(m = mode) {
  return m === "spectate" ? "online" : m;
}

function saveCurrentPanel() {
  const key = panelKey(mode);
  const slot = panelStore[key];
  if (!slot) return;
  slot.flipped = flipped;
  slot.notationFormat = notationFormat;
  slot.marks = new Map(marks);
  if (key !== "editor") slot.bookOpen = bookOpen;
  if (key === "local" || key === "ai" || key === "online") {
    slot.game = game;
    slot.cursor = cursor;
  }
  if (key === "ai") {
    slot.aiSide = aiSide;
    slot.aiLevel = aiLevel;
  }
}

function loadPanelState(key) {
  const slot = panelStore[key];
  if (!slot) return;
  flipped = Boolean(slot.flipped);
  notationFormat = slot.notationFormat || "fen";
  marks.clear();
  if (slot.marks) {
    for (const [k, v] of slot.marks.entries()) marks.set(k, v);
  }
  if (key !== "editor") bookOpen = Boolean(slot.bookOpen);
  if (key === "local" || key === "ai" || key === "online") {
    game = slot.game;
    cursor = slot.cursor;
  }
  if (key === "ai") {
    aiSide = slot.aiSide || "b";
    aiLevel = slot.aiLevel || 3;
    if ($("ai-level")) $("ai-level").value = String(aiLevel);
  }
}

function switchPanel(nextMode) {
  cancelAllInteractions();
  stopBulkAnnotate();
  stopEngineSearch();
  saveCurrentPanel();
  mode = nextMode;
  loadPanelState(panelKey(nextMode));
  selection = null;
}

// WASM Engine worker state
let engineWorker = null;
let engineReady = false;
let engineThreaded = false;
let engineStatusMsg = "Engine idle";
let engineReqCounter = 1;
let activeWorkerReq = null; // { id, kind: 'analysis' | 'ai', ... }

// Load saved settings
try {
  soundEnabled = localStorage.getItem(STORE.sound) !== "off";
  const savedGuest = localStorage.getItem(STORE.guest);
  if (savedGuest) guestName = savedGuest;
  const savedThr = parseInt(localStorage.getItem(STORE.threads) || "", 10);
  if (Number.isFinite(savedThr) && savedThr >= 1 && savedThr <= 8) analysisThreads = savedThr;
} catch {}

const board = $("board");
const tableEl = document.querySelector(".table");
const markLayer = $("board-marks");
const toastEl = $("toast-banner");
let toastTimer = null;

function toast(msg, isError = false, ms = 3600) {
  toastEl.textContent = msg;
  toastEl.classList.toggle("error", isError);
  toastEl.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { toastEl.hidden = true; }, ms);
}

function el(tag, className, text) {
  const n = document.createElement(tag);
  if (className) n.className = className;
  if (text !== undefined) n.textContent = text;
  return n;
}

function svgIcon(id) {
  const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
  svg.setAttribute("class", "icon");
  svg.setAttribute("aria-hidden", "true");
  const use = document.createElementNS("http://www.w3.org/2000/svg", "use");
  use.setAttribute("href", `#${id}`);
  svg.append(use);
  return svg;
}

const assetPath = (side, type) => `images/${ASSETS[type]}_${side === "w" ? "light" : "dark"}.svg`;
function pieceImage(side, type) {
  const img = el("img", "piece");
  img.src = assetPath(side, type);
  img.alt = "";
  img.draggable = false;
  return img;
}

function pressed(btn, on) {
  if (btn) btn.setAttribute("aria-pressed", String(Boolean(on)));
}

function fmtTC(baseMs, incMs) {
  const m = Math.round((baseMs || 0) / 60000);
  const s = Math.round((incMs || 0) / 1000);
  return `${m}+${s}`;
}

function fmtClock(ms) {
  const clamped = Math.max(0, ms);
  const totalSec = Math.floor(clamped / 1000);
  const h = Math.floor(totalSec / 3600);
  const m = Math.floor((totalSec % 3600) / 60);
  const s = totalSec % 60;
  if (h > 0) return `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
  if (clamped < 20000) {
    const tenths = Math.floor((clamped % 1000) / 100);
    return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}.${tenths}`;
  }
  return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
}

function fmtDate(ts) {
  if (!ts) return "";
  try {
    return new Date(ts).toLocaleDateString(undefined, { month: "short", day: "numeric" });
  } catch {
    return "";
  }
}

function coordAction(action) {
  let s = chess.squareName(action.from) + chess.squareName(action.to);
  if (action.lunge) s += "*";
  if (action.promote) s += `:${action.promote}`;
  return s;
}

function findCoordAction(position, text) {
  for (const a of chess.legalActions(position)) {
    if (coordAction(a) === text) return a;
  }
  return null;
}

// === AUDIO ===
function loadSounds() {
  const files = {
    move: "move.mp3",
    capture: "capture.mp3",
    check: "move.mp3",
    gameover: "game-end.mp3",
  };
  for (const [name, file] of Object.entries(files)) {
    const a = new Audio(`sounds/${file}`);
    a.preload = "auto";
    sounds[name] = a;
  }
}
function playSound(name) {
  if (!soundEnabled || !sounds[name]) return;
  try {
    sounds[name].currentTime = 0;
    sounds[name].play().catch(() => {});
  } catch {}
}
function renderSoundToggles() {
  const icon = soundEnabled ? "icon-sound" : "icon-muted";
  const label = soundEnabled ? "Mute sound" : "Enable sound";
  for (const id of ["sound-toggle", "analysis-sound-toggle"]) {
    const btn = $(id);
    if (!btn) continue;
    pressed(btn, soundEnabled);
    btn.title = label;
    btn.replaceChildren(svgIcon(icon));
  }
}

// === THEME ===
function applyTheme(next) {
  theme = next === "light" ? "light" : "dark";
  if (theme === "light") document.documentElement.dataset.theme = "light";
  else delete document.documentElement.dataset.theme;
  try { localStorage.setItem(STORE.theme, theme); } catch {}
  $("theme-toggle").replaceChildren(svgIcon(theme === "light" ? "icon-moon" : "icon-sun"));
}

// === WASM ENGINE WORKER ===
function ensureEngineWorker() {
  if (engineWorker) return engineWorker;
  engineStatusMsg = "Loading WASM…";
  updateEngineMeta();
  engineWorker = new Worker("wasm/engine_worker.js");
  engineWorker.onmessage = (ev) => {
    const msg = ev.data;
    if (!msg || !msg.type) return;
    if (msg.type === "status") {
      engineStatusMsg = msg.message || "Loading WASM…";
      updateEngineMeta();
    } else if (msg.type === "ready") {
      engineReady = true;
      engineThreaded = Boolean(msg.threaded);
      if (!engineThreaded) {
        analysisThreads = 1;
        $("analysis-threads").value = "1";
        $("analysis-threads").disabled = true;
        $("analysis-threads").title = "Single-thread mode (cross-origin isolation unavailable)";
      } else {
        $("analysis-threads").disabled = false;
      }
      engineStatusMsg = engineThreaded ? `WASM SIMD · ${msg.threads}T` : "WASM SIMD · 1T";
      updateEngineMeta();
      if (bulkAnnotate?.waitingReady && mode === "analysis" && view === "workspace") {
        bulkAnnotate.waitingReady = false;
        runNextBulkNode();
      } else if (mode === "analysis" && analysisEnabled && view === "workspace") {
        triggerAnalysis();
      }
      if (mode === "ai" && isAiTurn()) maybeTriggerAiMove();
    } else if (msg.type === "info") {
      if (activeWorkerReq && activeWorkerReq.id === msg.id && activeWorkerReq.kind === "analysis") {
        const targetNode = activeWorkerReq.targetNode;
        if (targetNode && (!activeWorkerReq.preserveExisting || msg.depth > activeWorkerReq.minDepth)) {
          targetNode.eval = {
            depth: msg.depth,
            nodes: msg.nodes,
            timeMs: msg.timeMs,
            movetime: activeWorkerReq.movetime,
            multipv: activeWorkerReq.multipv,
            lines: msg.lines,
            complete: false,
          };
          if (analysisNode === targetNode && mode === "analysis" && view === "workspace") {
            analysisLines = msg.lines;
            analysisLinesNode = targetNode;
            analysisDepth = msg.depth;
            analysisNodes = msg.nodes;
            renderEnginePanel();
            renderMarks();
          }
          if (mode === "analysis" && view === "workspace") refreshNodeAnnotations(targetNode);
        }
      } else if (activeWorkerReq && activeWorkerReq.id === msg.id && activeWorkerReq.kind === "annotate") {
        const targetNode = activeWorkerReq.targetNode;
        if (targetNode && msg.lines?.length) {
          targetNode.eval = {
            depth: msg.depth,
            nodes: msg.nodes,
            timeMs: msg.timeMs,
            movetime: activeWorkerReq.movetime,
            multipv: 1,
            lines: msg.lines,
            complete: false,
          };
        }
      }
    } else if (msg.type === "bestmove") {
      const req = activeWorkerReq;
      if (req && req.id === msg.id) {
        activeWorkerReq = null;
        if (req.kind === "analysis") {
          analysisRunning = false;
          analysisDeepening = false;
          if (req.targetNode) {
            if (msg.lines?.length) {
              req.targetNode.eval = {
                depth: msg.depth,
                nodes: msg.nodes,
                timeMs: msg.timeMs,
                movetime: req.movetime,
                multipv: req.multipv,
                lines: msg.lines,
                complete: true,
              };
            } else if (req.targetNode.eval) {
              req.targetNode.eval.complete = true;
            }
          }
          if (mode === "analysis" && view === "workspace") {
            if (req.targetNode === analysisNode && req.targetNode?.eval?.lines?.length) {
              analysisLines = req.targetNode.eval.lines.slice(0, analysisMultiPv);
              analysisLinesNode = req.targetNode;
              analysisDepth = req.targetNode.eval.depth || analysisDepth;
              analysisNodes = req.targetNode.eval.nodes || analysisNodes;
            }
            renderEnginePanel();
            if (req.targetNode) refreshNodeAnnotations(req.targetNode);
          }
        } else if (req.kind === "annotate") {
          const targetNode = req.targetNode;
          if (targetNode) {
            if (msg.lines?.length) {
              targetNode.eval = {
                depth: msg.depth,
                nodes: msg.nodes,
                timeMs: msg.timeMs,
                movetime: req.movetime,
                multipv: 1,
                lines: msg.lines,
                complete: true,
              };
            } else if (targetNode.eval) {
              targetNode.eval.complete = true;
            }
          }
          if (mode === "analysis" && view === "workspace") {
            if (targetNode) refreshNodeAnnotations(targetNode);
            if (bulkAnnotate && bulkAnnotate.active) {
              bulkAnnotate.index++;
              runNextBulkNode();
            }
          }
        } else if (req.kind === "ai") {
          aiThinking = false;
          if (mode === "ai" && view === "workspace" && req.gameRef === game && req.ply === game.length - 1 && isAiTurn()) {
            const act = findCoordAction(currentPosition(), msg.move);
            if (act) makeAction(act, { fromAi: true, animate: true });
            else renderPlayers();
          } else if (mode === "ai" && view === "workspace") {
            renderPlayers();
          }
        }
      }
    } else if (msg.type === "error") {
      engineStatusMsg = `WASM error: ${msg.message}`;
      analysisRunning = false;
      aiThinking = false;
      activeWorkerReq = null;
      if (bulkAnnotate) stopBulkAnnotate();
      updateEngineMeta();
      toast(engineStatusMsg, true);
    }
  };
  engineWorker.postMessage({
    type: "init",
    threads: analysisThreads,
    hashMb: 32,
  });
  return engineWorker;
}

function stopEngineSearch() {
  clearTimeout(analysisDebounce);
  analysisDebounce = null;
  aiSearchId++;
  analysisSearchId++;
  if (engineWorker) engineWorker.postMessage({ type: "stop" });
  if (activeWorkerReq?.kind === "analysis" || activeWorkerReq?.kind === "ai") {
    activeWorkerReq = null;
  }
  aiThinking = false;
  analysisRunning = false;
  analysisDeepening = false;
}

function updateEngineMeta() {
  const meta = $("analysis-meta");
  if (!meta) return;
  if (!analysisEnabled) {
    meta.textContent = "Engine paused";
    return;
  }
  if (!analysisRunning && analysisNode?.eval?.source === "tb") {
    meta.textContent = "TB · 3–4pc exact";
    return;
  }
  if (!engineReady) {
    meta.textContent = engineStatusMsg;
    return;
  }
  const parts = [engineThreaded ? `${analysisThreads}T` : "1T"];
  if (analysisDepth > 0) parts.push(`d=${analysisDepth}`);
  if (analysisNodes > 0) parts.push(`${(analysisNodes / 1000).toFixed(analysisNodes >= 10000 ? 0 : 1)}k n`);
  if (analysisRunning) parts.push(analysisDeepening ? "deeper…" : "searching…");
  meta.textContent = parts.join(" · ");
}

// === AUTH & API ===
async function apiFetch(url, opts = {}) {
  const res = await fetch(url, {
    credentials: "same-origin",
    headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
    ...opts,
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data;
}

function renderAuthUI() {
  const area = $("auth-area");
  if (currentUser) {
    const btn = el("button", "button small auth-user-btn");
    btn.append(el("span", "", currentUser.username), el("span", "rating-pill", String(currentUser.rating)));
    btn.addEventListener("click", () => openPlayerProfile(currentUser.username));
    area.replaceChildren(btn);

    $("guest-card-body").hidden = true;
    $("user-card-body").hidden = false;
    $("user-card-name").textContent = currentUser.username;
    $("user-card-rating").textContent = String(currentUser.rating);
    $("user-card-record").textContent = `${currentUser.gamesPlayed} games · ${currentUser.wins}W / ${currentUser.draws}D / ${currentUser.losses}L`;
    $("qp-hint").textContent = "Elo rating updated automatically";
  } else {
    const btn = el("button", "button primary small", "Sign in");
    btn.addEventListener("click", () => openAuthDialog("login"));
    area.replaceChildren(btn);

    $("guest-card-body").hidden = false;
    $("user-card-body").hidden = true;
    $("guest-name-input").value = guestName === "Guest" ? "" : guestName;
    if (qpRated) {
      qpRated = false;
      pressed($("qp-casual"), true);
      pressed($("qp-rated"), false);
    }
    $("qp-hint").textContent = "Sign in to play Rated";
  }
}

function openAuthDialog(tab = "login") {
  authTab = tab;
  $("auth-error").hidden = true;
  const isReg = tab === "register";
  $("auth-dialog-title").textContent = isReg ? "Create account" : "Sign in";
  $("auth-submit-btn").textContent = isReg ? "Register" : "Sign in";
  $("auth-password").autocomplete = isReg ? "new-password" : "current-password";
  pressed($("auth-tab-login"), !isReg);
  pressed($("auth-tab-register"), isReg);
  if (!$("auth-dialog").open) $("auth-dialog").showModal();
  setTimeout(() => $("auth-username").focus(), 20);
}

async function refreshMe() {
  try {
    const data = await apiFetch("/api/auth/me");
    currentUser = data.user || null;
  } catch {
    currentUser = null;
  }
  renderAuthUI();
}

// === WEBSOCKET ===
function connectWS() {
  if (ws && (ws.readyState === WebSocket.OPEN || ws.readyState === WebSocket.CONNECTING)) return;
  const proto = location.protocol === "https:" ? "wss:" : "ws:";
  ws = new WebSocket(`${proto}//${location.host}/ws`);
  const dot = $("conn-dot");

  ws.onopen = () => {
    wsConnected = true;
    wsReconnectMs = 1000;
    dot.className = "conn-dot online";
    dot.title = "Connected";
    if (guestName && guestName !== "Guest") wsSend({ type: "set_guest_name", name: guestName });
    wsSend({ type: "lobby_subscribe" });
    const inv = new URLSearchParams(location.search).get("invite");
    if (inv) {
      wsSend({ type: "invite_join", code: inv, guestName });
      history.replaceState(null, "", "/");
    } else if (pendingJoinGameId) {
      let tok = null;
      try { tok = localStorage.getItem(STORE.seatPrefix + pendingJoinGameId); } catch {}
      wsSend({ type: "game_join", gameId: pendingJoinGameId, seatToken: tok });
    } else if (onlineGame?.id && (mode === "online" || mode === "spectate" || (onlineGame.status === "playing" && onlineLocalSide))) {
      let tok = null;
      try { tok = localStorage.getItem(STORE.seatPrefix + onlineGame.id); } catch {}
      wsSend({ type: "game_join", gameId: onlineGame.id, seatToken: tok });
    }
  };

  ws.onclose = () => {
    wsConnected = false;
    dot.className = "conn-dot offline";
    dot.title = "Disconnected — reconnecting…";
    setTimeout(connectWS, wsReconnectMs);
    wsReconnectMs = Math.min(10000, wsReconnectMs * 1.5);
  };

  ws.onmessage = (ev) => {
    let msg;
    try { msg = JSON.parse(ev.data); } catch { return; }
    handleWsMessage(msg);
  };
}

function wsSend(obj) {
  if (ws && ws.readyState === WebSocket.OPEN) {
    ws.send(JSON.stringify(obj));
    return true;
  }
  return false;
}

function reconnectWS() {
  if (ws) {
    const old = ws;
    ws = null;
    old.onclose = null;
    old.close();
  }
  connectWS();
}

function handleWsMessage(msg) {
  if (msg.type === "hello") {
    if (msg.user !== undefined) {
      currentUser = msg.user;
      renderAuthUI();
    }
    if (Array.isArray(msg.activeGames) && msg.activeGames.length) {
      resumeGameInfo = msg.activeGames[0];
      setStoredActiveGame(resumeGameInfo.id);
      renderResumeGameBar();
    } else if (!onlineGame && !pendingJoinGameId) {
      let savedId = null;
      try { savedId = localStorage.getItem(STORE.activeGame); } catch {}
      if (savedId) {
        apiFetch(`/api/games/${encodeURIComponent(savedId)}`).then(({ game: g }) => {
          if (g && g.status === "playing") {
            let hasSeat = false;
            try { hasSeat = Boolean(localStorage.getItem(STORE.seatPrefix + savedId)); } catch {}
            if (hasSeat) {
              resumeGameInfo = {
                id: g.id,
                opponent: `${g.white.name} vs ${g.black.name}`,
                label: `Live game (${g.white.name} vs ${g.black.name} · ${fmtTC(g.tcBaseMs, g.tcIncMs)})`,
                tcBaseMs: g.tcBaseMs,
                tcIncMs: g.tcIncMs,
                yourTurn: false,
              };
              renderResumeGameBar();
            } else {
              setStoredActiveGame(null);
            }
          } else {
            setStoredActiveGame(null);
          }
        }).catch(() => setStoredActiveGame(null));
      }
    }
  } else if (msg.type === "auth_update") {
    currentUser = msg.user;
    renderAuthUI();
  } else if (msg.type === "lobby_state") {
    lobbyState = msg;
    renderLobby();
  } else if (msg.type === "seek_created") {
    mySeekId = msg.seekId;
    $("qp-status").hidden = false;
    $("qp-status-text").textContent = "Waiting in lobby for an opponent…";
    renderLobby();
  } else if (msg.type === "seek_cancelled") {
    mySeekId = null;
    $("qp-status").hidden = true;
    renderLobby();
  } else if (msg.type === "invite_created") {
    myInviteCode = msg.code;
    const url = `${location.origin}/?invite=${msg.code}`;
    $("invite-url-input").value = url;
    if (!$("invite-dialog").open) $("invite-dialog").showModal();
  } else if (msg.type === "invite_cancelled") {
    myInviteCode = null;
  } else if (msg.type === "game_matched") {
    mySeekId = null;
    myInviteCode = null;
    $("qp-status").hidden = true;
    if ($("invite-dialog").open) $("invite-dialog").close();
    try { localStorage.setItem(STORE.seatPrefix + msg.gameId, msg.seatToken); } catch {}
    openOnlineGame(msg.game, msg.side);
    history.replaceState(null, "", `/?game=${encodeURIComponent(msg.gameId)}`);
  } else if (msg.type === "game_state") {
    if (msg.game) {
      const prevPly = onlineGame?.id === msg.game.id ? onlineGame.ply : msg.game.ply;
      const prevStatus = onlineGame?.id === msg.game.id ? onlineGame.status : msg.game.status;
      applyOnlineGameSnapshot(msg.game, prevPly, prevStatus);
      if (msg.game.rematchGameId && (onlineLocalSide === "w" || onlineLocalSide === "b") && msg.game.id === onlineGame?.id) {
        wsSend({ type: "game_join", gameId: msg.game.rematchGameId });
        history.replaceState(null, "", `/?game=${encodeURIComponent(msg.game.rematchGameId)}`);
      }
    }
  } else if (msg.type === "rematch_ready" && msg.gameId) {
    wsSend({ type: "game_join", gameId: msg.gameId });
    history.replaceState(null, "", `/?game=${encodeURIComponent(msg.gameId)}`);
  } else if (msg.type === "move_rejected") {
    toast(msg.message || "Move rejected.", true);
  } else if (msg.type === "error") {
    toast(msg.message || "Action failed.", true);
  }
}

// === LOBBY & PLAYERS ===
async function loadRecentGames() {
  try {
    const { games } = await apiFetch("/api/games/recent?limit=10");
    const wrap = $("recent-games-list");
    if (!games?.length) {
      wrap.replaceChildren(el("p", "empty-list", "No finished games yet. Start the first one!"));
      return;
    }
    wrap.replaceChildren(...games.map(g => {
      const btn = el("button", "lobby-row lobby-row-btn");
      btn.type = "button";
      const main = el("div", "lobby-row-main");
      const wTxt = g.white.rating ? `${g.white.name} (${g.white.rating})` : g.white.name;
      const bTxt = g.black.rating ? `${g.black.name} (${g.black.rating})` : g.black.name;
      main.append(el("strong", "", `${wTxt} vs ${bTxt}`), el("span", "lobby-row-meta", `${fmtTC(g.tcBaseMs, g.tcIncMs)} · ${g.plyCount} plies · ${g.reason || g.result}`));
      const right = el("div", "lobby-row-right");
      right.append(el("span", `mode-tag${g.rated ? " rated" : ""}`, g.rated ? "Rated" : "Casual"), el("strong", "", g.result));
      btn.append(main, right);
      btn.addEventListener("click", () => joinGameById(g.id));
      return btn;
    }));
  } catch {}
}

async function loadLeaderboard() {
  try {
    const { players, counts } = await apiFetch("/api/leaderboard?limit=50");
    if (counts) {
      $("stat-total").textContent = String(counts.finishedGames);
      $("lb-subtitle").textContent = `${counts.users} registered players · ${counts.finishedGames} finished games`;
    }
    const mini = $("lobby-top-players");
    if (!players?.length) {
      mini.replaceChildren(el("p", "empty-list", "No rated players yet."));
    } else {
      mini.replaceChildren(...players.slice(0, 6).map((p, i) => {
        const b = el("button", "mini-lb-row");
        b.type = "button";
        b.append(el("span", "", `${i + 1}. ${p.username}`), el("span", "", String(p.rating)));
        b.addEventListener("click", () => openPlayerProfile(p.username));
        return b;
      }));
    }

    const tbody = $("leaderboard-body");
    if (!players?.length) {
      tbody.replaceChildren(el("tr"));
      tbody.firstChild.append(Object.assign(el("td", "empty-cell", "No players registered yet."), { colSpan: 5 }));
      return;
    }
    tbody.replaceChildren(...players.map((p, i) => {
      const tr = el("tr");
      const nameTd = el("td");
      const link = el("button", "link-btn", p.username);
      link.addEventListener("click", () => openPlayerProfile(p.username));
      nameTd.append(link);
      tr.append(
        el("td", "", String(i + 1)),
        nameTd,
        el("td", "", String(p.rating)),
        el("td", "", String(p.games_played)),
        el("td", "", `${p.wins} / ${p.draws} / ${p.losses}`)
      );
      return tr;
    }));
  } catch {}
}

function buildProfileGameRow(g, user) {
  const tr = el("tr");
  const match = `${g.white.name}${g.white.rating ? ` (${g.white.rating})` : ""} vs ${g.black.name}${g.black.rating ? ` (${g.black.rating})` : ""}`;
  const isW = g.white.userId === user.id;
  const myDelta = isW ? g.white.delta : g.black.delta;
  const resTd = el("td", "", g.result);
  if (myDelta != null) {
    resTd.append(el("span", myDelta >= 0 ? " delta-pos" : " delta-neg", ` (${myDelta >= 0 ? "+" : ""}${myDelta})`));
  }
  const actTd = el("td");
  const replay = el("button", "button small", "Replay");
  replay.addEventListener("click", () => joinGameById(g.id));
  actTd.append(replay);
  tr.append(
    el("td", "", fmtDate(g.endedAt || g.createdAt)),
    el("td", "", match),
    el("td", "", `${fmtTC(g.tcBaseMs, g.tcIncMs)} · ${g.rated ? "Rated" : "Casual"}`),
    resTd,
    actTd
  );
  return tr;
}

async function openPlayerProfile(username) {
  showView("players");
  $("leaderboard-section").hidden = true;
  $("profile-section").hidden = false;
  $("profile-name").textContent = username;
  $("profile-summary").textContent = "Loading…";
  $("profile-games-title").textContent = "Games";
  $("profile-games-footer").hidden = true;
  profileGamesOffset = 0;
  profileGamesTotal = 0;
  profileLoadingMore = false;
  history.replaceState(null, "", `/?player=${encodeURIComponent(username)}`);
  try {
    const { user, games, totalGames, hasMore } = await apiFetch(`/api/players/${encodeURIComponent(username)}?limit=50&offset=0`);
    activeProfileUser = user;
    profileGamesTotal = typeof totalGames === "number" ? totalGames : (games?.length || 0);
    profileGamesOffset = games?.length || 0;
    $("profile-name").textContent = user.username;
    $("profile-summary").textContent = `Joined ${fmtDate(user.createdAt)}`;
    $("profile-games-title").textContent = `Games (${profileGamesTotal})`;
    $("profile-stats").replaceChildren(
      statCell("Rating", String(user.rating)),
      statCell("Games", String(user.gamesPlayed)),
      statCell("Wins", String(user.wins)),
      statCell("Draws / Losses", `${user.draws} / ${user.losses}`)
    );
    const tbody = $("profile-games-body");
    if (!games?.length) {
      const tr = el("tr");
      tr.append(Object.assign(el("td", "empty-cell", "No completed games yet."), { colSpan: 5 }));
      tbody.replaceChildren(tr);
      return;
    }
    tbody.replaceChildren(...games.map(g => buildProfileGameRow(g, user)));
    $("profile-games-footer").hidden = !hasMore;
    $("profile-load-more").disabled = false;
    $("profile-load-more").textContent = "Load more games";
  } catch (err) {
    $("profile-summary").textContent = err.message;
  }
}

async function loadMoreProfileGames() {
  if (!activeProfileUser || profileLoadingMore) return;
  profileLoadingMore = true;
  const btn = $("profile-load-more");
  btn.disabled = true;
  btn.textContent = "Loading…";
  try {
    const { games, totalGames, hasMore } = await apiFetch(
      `/api/players/${encodeURIComponent(activeProfileUser.username)}?limit=50&offset=${profileGamesOffset}`
    );
    if (typeof totalGames === "number") {
      profileGamesTotal = totalGames;
      $("profile-games-title").textContent = `Games (${profileGamesTotal})`;
    }
    if (games?.length) {
      profileGamesOffset += games.length;
      const tbody = $("profile-games-body");
      for (const g of games) tbody.append(buildProfileGameRow(g, activeProfileUser));
    }
    $("profile-games-footer").hidden = !hasMore;
    btn.disabled = false;
    btn.textContent = "Load more games";
  } catch (err) {
    toast(err.message || "Failed to load more games.", true);
    btn.disabled = false;
    btn.textContent = "Load more games";
  } finally {
    profileLoadingMore = false;
  }
}

function statCell(label, val) {
  const d = el("div");
  d.append(el("strong", "", val), el("span", "", label));
  return d;
}

function renderLobby() {
  $("stat-online").textContent = String(lobbyState.onlineCount || 0);
  $("stat-active").textContent = String(lobbyState.ongoing?.length || 0);
  if (lobbyState.stats?.finishedGames != null) {
    $("stat-total").textContent = String(lobbyState.stats.finishedGames);
  }
  $("seek-count-badge").textContent = String(lobbyState.seeks?.length || 0);
  $("ongoing-count-badge").textContent = String(lobbyState.ongoing?.length || 0);

  const seeksWrap = $("seeks-list");
  if (!lobbyState.seeks?.length) {
    seeksWrap.replaceChildren(el("p", "empty-list", "No open challenges right now. Create one or pick a Quick pairing pool."));
  } else {
    seeksWrap.replaceChildren(...lobbyState.seeks.map(s => {
      const mine = s.id === mySeekId;
      const row = el("div", `lobby-row${mine ? "" : " lobby-row-btn"}`);
      const main = el("div", "lobby-row-main");
      const nameTxt = s.creatorRating ? `${s.creatorName} (${s.creatorRating})` : s.creatorName;
      main.append(el("strong", "", nameTxt), el("span", "lobby-row-meta", `${s.baseSec / 60}+${s.incSec} · Color: ${s.color}`));
      const right = el("div", "lobby-row-right");
      right.append(el("span", `mode-tag${s.rated ? " rated" : ""}`, s.rated ? "Rated" : "Casual"));
      if (mine) {
        const cancel = el("button", "button small", "Cancel");
        cancel.addEventListener("click", (e) => { e.stopPropagation(); wsSend({ type: "seek_cancel", seekId: s.id }); });
        right.append(cancel);
      } else {
        const join = el("button", "button primary small", "Join");
        join.addEventListener("click", (e) => {
          e.stopPropagation();
          if (s.rated && !currentUser) { openAuthDialog("login"); return; }
          wsSend({ type: "seek_accept", seekId: s.id, guestName });
        });
        right.append(join);
      }
      row.append(main, right);
      return row;
    }));
  }

  const ongWrap = $("ongoing-list");
  if (!lobbyState.ongoing?.length) {
    ongWrap.replaceChildren(el("p", "empty-list", "No live games right now."));
  } else {
    ongWrap.replaceChildren(...lobbyState.ongoing.map(g => {
      const btn = el("button", "lobby-row lobby-row-btn");
      btn.type = "button";
      const main = el("div", "lobby-row-main");
      const wTxt = g.whiteRating ? `${g.whiteName} (${g.whiteRating})` : g.whiteName;
      const bTxt = g.blackRating ? `${g.blackName} (${g.blackRating})` : g.blackName;
      main.append(el("strong", "", `${wTxt} vs ${bTxt}`), el("span", "lobby-row-meta", `${fmtTC(g.tcBaseMs, g.tcIncMs)} · ${g.ply} plies · ${g.spectators} watching`));
      const right = el("div", "lobby-row-right");
      right.append(el("span", `mode-tag${g.rated ? " rated" : ""}`, g.rated ? "Rated" : "Casual"), el("span", "", "Watch →"));
      btn.append(main, right);
      btn.addEventListener("click", () => joinGameById(g.id));
      return btn;
    }));
  }
}

// === VIEW / MODE NAVIGATION ===
function setNavActive(id) {
  for (const nid of ["nav-lobby", "nav-ai", "nav-analysis", "nav-editor", "nav-players"]) {
    const b = $(nid);
    const active = nid === id;
    b.classList.toggle("active", active);
    pressed(b, active);
  }
}

function showView(next) {
  finishMovement?.();
  if (next !== "workspace") {
    cancelAllInteractions();
    stopBulkAnnotate();
    stopEngineSearch();
  }
  view = next;
  $("lobby-view").hidden = next !== "lobby";
  $("players-view").hidden = next !== "players";
  $("workspace-view").hidden = next !== "workspace";
  if (next === "lobby") {
    setNavActive("nav-lobby");
    loadRecentGames();
    loadLeaderboard();
  } else if (next === "players") {
    setNavActive("nav-players");
    $("leaderboard-section").hidden = false;
    $("profile-section").hidden = true;
    loadLeaderboard();
  } else {
    if (mode === "ai") setNavActive("nav-ai");
    else if (mode === "analysis") setNavActive("nav-analysis");
    else if (mode === "editor") setNavActive("nav-editor");
    else setNavActive("nav-lobby");
  }
  renderResumeGameBar();
}

function onlinePlaying() {
  return (mode === "online" || mode === "spectate") && onlineGame?.status === "playing";
}

function isAiTurn() {
  return mode === "ai" && cursor === game.length - 1 && game[cursor].status.result === "*" && game[cursor].position.side === aiSide;
}

function humanTurn() {
  if (mode === "analysis") return true;
  if (mode === "editor") return false;
  if (mode === "local") return true;
  if (mode === "ai") return game[cursor].status.result === "*" && game[cursor].position.side !== aiSide;
  if (mode === "online") {
    return Boolean(onlineLocalSide) && onlineGame?.status === "playing" &&
      cursor === game.length - 1 && game[cursor].position.side === onlineLocalSide;
  }
  return false;
}

function currentEntry() {
  return mode === "analysis" ? analysisNode : game[cursor];
}
function currentPosition() {
  return mode === "editor" ? editor : currentEntry().position;
}

function joinGameById(gameId) {
  pendingJoinGameId = gameId;
  let tok = null;
  try { tok = localStorage.getItem(STORE.seatPrefix + gameId); } catch {}
  if (!wsConnected) {
    apiFetch(`/api/games/${encodeURIComponent(gameId)}`).then(({ game: g }) => {
      openOnlineGame(g, null);
    }).catch(err => toast(err.message, true));
  }
  wsSend({ type: "game_join", gameId, seatToken: tok });
  history.replaceState(null, "", `/?game=${encodeURIComponent(gameId)}`);
}

function openOnlineGame(snap, forcedSide = null) {
  const targetMode = (forcedSide != null ? forcedSide : snap.yourSide) ? "online" : "spectate";
  switchPanel(targetMode);
  onlineGame = snap;
  onlineLocalSide = forcedSide != null ? forcedSide : snap.yourSide;
  if (pendingJoinGameId === snap.id && (wsConnected || forcedSide != null)) {
    pendingJoinGameId = null;
  }
  clockSyncBase = performance.now();
  flipped = onlineLocalSide === "b";
  bookOpen = false;
  syncActiveGameTracking(snap, onlineLocalSide);
  const pos = snap.initialFen ? chess.parseFEN(snap.initialFen) : chess.startPosition();
  let entries = chess.startGame(pos);
  for (const mv of snap.moves || []) {
    const act = findCoordAction(entries.at(-1).position, mv);
    if (!act) break;
    entries = chess.play(entries, act);
  }
  if (
    snap.status === "finished" &&
    entries.at(-1).status.result === "*" &&
    (snap.result === "1-0" || snap.result === "0-1" || snap.result === "1/2-1/2")
  ) {
    const last = entries.at(-1);
    entries = [
      ...entries.slice(0, -1),
      { ...last, status: { ...last.status, result: snap.result, reason: snap.reason || last.status.reason } },
    ];
  }
  game = entries;
  cursor = game.length - 1;
  panelStore.online.game = game;
  panelStore.online.cursor = cursor;
  panelStore.online.flipped = flipped;
  panelStore.online.bookOpen = false;
  selection = null;
  marks.clear();
  showView("workspace");
  renderWorkspace();
  renderResumeGameBar();
}

function applyOnlineGameSnapshot(snap, prevPly, prevStatus) {
  const inOnlinePanel = view === "workspace" && (mode === "online" || mode === "spectate");
  const wasSame = onlineGame && onlineGame.id === snap.id;
  const prevCursor = inOnlinePanel ? cursor : panelStore.online.cursor;
  const prevLen = inOnlinePanel ? game.length : panelStore.online.game.length;
  const atLatest = !wasSame || prevCursor === prevLen - 1;
  const advanced = wasSame && snap.ply > prevPly;
  const statusEnded = wasSame && prevStatus === "playing" && snap.status !== "playing";
  if (inOnlinePanel && (advanced || statusEnded)) cancelPieceDrag();

  const prevLocalSide = onlineLocalSide;
  onlineGame = snap;
  if (snap.yourSide != null) onlineLocalSide = snap.yourSide;
  clockSyncBase = performance.now();
  syncActiveGameTracking(snap, onlineLocalSide);

  if (pendingJoinGameId === snap.id) {
    pendingJoinGameId = null;
    openOnlineGame(snap, onlineLocalSide);
    return;
  }

  const pos = snap.initialFen ? chess.parseFEN(snap.initialFen) : chess.startPosition();
  let entries = chess.startGame(pos);
  for (const mv of snap.moves || []) {
    const act = findCoordAction(entries.at(-1).position, mv);
    if (!act) break;
    entries = chess.play(entries, act);
  }
  if (
    snap.status === "finished" &&
    entries.at(-1).status.result === "*" &&
    (snap.result === "1-0" || snap.result === "0-1" || snap.result === "1/2-1/2")
  ) {
    const last = entries.at(-1);
    entries = [
      ...entries.slice(0, -1),
      { ...last, status: { ...last.status, result: snap.result, reason: snap.reason || last.status.reason } },
    ];
  }
  const nextCursor = atLatest ? entries.length - 1 : Math.min(prevCursor, entries.length - 1);
  panelStore.online.game = entries;
  panelStore.online.cursor = nextCursor;

  if (!inOnlinePanel) {
    if (advanced && onlineLocalSide && snap.status === "playing" && snap.turn === onlineLocalSide) {
      playSound("move");
    }
    renderResumeGameBar();
    return;
  }

  if (prevLocalSide == null && onlineLocalSide != null) {
    flipped = onlineLocalSide === "b";
    panelStore.online.flipped = flipped;
  }
  mode = onlineLocalSide ? "online" : "spectate";
  game = entries;
  cursor = nextCursor;

  if (advanced) {
    const last = game.at(-1);
    playSound(last.status.check ? "check" : last.action?.capture ? "capture" : "move");
  }
  if (statusEnded) {
    playSound("gameover");
  }

  let transition = null;
  if (wasSame && atLatest && snap.ply === prevPly + 1 && view === "workspace") {
    const lastEntry = entries.at(-1);
    const lastCoord = snap.moves?.at(-1);
    if (
      lastDraggedOnlineMove &&
      lastDraggedOnlineMove.gameId === snap.id &&
      lastDraggedOnlineMove.ply === snap.ply &&
      lastDraggedOnlineMove.move === lastCoord
    ) {
      lastDraggedOnlineMove = null;
    } else if (lastEntry?.action) {
      transition = { action: lastEntry.action };
    }
  } else if (lastDraggedOnlineMove && (!wasSame || snap.ply >= lastDraggedOnlineMove.ply)) {
    lastDraggedOnlineMove = null;
  }

  renderWorkspace(transition);
  renderResumeGameBar();
}

function startNewAiGame(startFen = null) {
  switchPanel("ai");
  const sideSel = $("ai-side").value;
  const userSide = sideSel === "random" ? (Math.random() < 0.5 ? "w" : "b") : sideSel;
  aiSide = chess.opposite(userSide);
  aiLevel = Number($("ai-level").value) || 3;
  flipped = userSide === "b";
  const pos = startFen ? chess.parseFEN(startFen) : chess.startPosition();
  game = chess.startGame(pos);
  cursor = 0;
  selection = null;
  aiThinking = false;
  marks.clear();
  panelStore.ai.initialized = true;
  saveCurrentPanel();
  showView("workspace");
  ensureEngineWorker();
  renderWorkspace();
  maybeTriggerAiMove();
}

function resumeAiPanel() {
  if (!panelStore.ai.initialized) {
    startNewAiGame();
    return;
  }
  switchPanel("ai");
  showView("workspace");
  ensureEngineWorker();
  renderWorkspace();
  maybeTriggerAiMove();
}

function pieceCountOf(pos) {
  let n = 0;
  for (const p of pos.board) if (p) n++;
  return n;
}

async function probeTablebaseUnified(pos, { pvPlies = 0 } = {}) {
  if (!tb) return null;
  const pc = pieceCountOf(pos);
  if (pc < 2 || pc > 6) return null;
  if (pc > 4 && !tbLocalOverride) return null;

  const fen = chess.fen(pos);
  const reqKey = pvPlies > 0 ? `${fen}|pv${pvPlies}` : fen;
  if (tbProbeCache.has(reqKey)) {
    const cached = tbProbeCache.get(reqKey);
    cacheTbResult(reqKey, cached);
    return cached;
  }
  const pv6Key = `${fen}|pv6`;
  if (pvPlies === 0 && tbProbeCache.has(pv6Key)) {
    const cached = tbProbeCache.get(pv6Key);
    cacheTbResult(pv6Key, cached);
    return cached;
  }
  if (tbProbeInFlight.has(reqKey)) return tbProbeInFlight.get(reqKey);
  if (pvPlies === 0 && tbProbeInFlight.has(pv6Key)) return tbProbeInFlight.get(pv6Key);

  const promise = (async () => {
    try {
      // Path A: user-selected local tablebase folder
      if (tbLocalOverride && tbReader) {
        const res = await tbReader.analyzePosition(pos, chess);
        if (pvPlies > 0 && res?.supported && !res.partial) {
          const best0 = res.winning?.[0] || res.drawn?.[0] || res.losing?.[0];
          if (best0?.action) res.pv = await buildTbPv(pos, best0.action, pvPlies);
        }
        cacheTbResult(reqKey, res);
        if (pvPlies > 0) cacheTbResult(fen, res);
        return res;
      }

      // Path B: single-request server-side probe endpoint
      if (tbServerAvailable !== false && pc <= 4) {
        try {
          const resp = await fetch(`/api/tb/probe?fen=${encodeURIComponent(fen)}&pv=${pvPlies}`, {
            credentials: "same-origin",
          });
          if (resp.ok) {
            const data = await resp.json();
            tbServerAvailable = true;
            tbStatusMsg = "";
            cacheTbResult(reqKey, data);
            if (pvPlies > 0) cacheTbResult(fen, data);
            return data;
          }
          if (resp.status === 404 || resp.status === 503) {
            tbServerAvailable = false;
          } else {
            return null;
          }
        } catch {
          tbServerAvailable = false;
        }
      }

      // Path C: fallback static HTTP Range reader (1-ply only, no multi-ply buildTbPv)
      if (pc > 4) return null;
      await initTablebaseSource();
      if (!tbReader) return null;
      const res = await tbReader.analyzePosition(pos, chess);
      cacheTbResult(reqKey, res);
      return res;
    } catch {
      return null;
    } finally {
      tbProbeInFlight.delete(reqKey);
    }
  })();

  tbProbeInFlight.set(reqKey, promise);
  return promise;
}

async function probeEngineTablebase(pos, { pvPlies = 0 } = {}) {
  if (!tb) return null;
  const pc = pieceCountOf(pos);
  if (pc < 2 || (!tbLocalOverride && pc > 4) || pc > 6) return null;
  const res = await probeTablebaseUnified(pos, { pvPlies });
  return res?.supported && !res.partial ? res : null;
}

async function buildTbPv(pos, firstAction, maxPlies = 6) {
  const pv = [coordAction(firstAction)];
  if (!tbReader) return pv;
  let entries;
  try {
    entries = chess.play(chess.startGame(pos), firstAction);
  } catch {
    return pv;
  }
  for (let i = 1; i < maxPlies; i++) {
    const cur = entries.at(-1);
    if (cur.status.result !== "*") break;
    if (pieceCountOf(cur.position) > 4) break;
    try {
      const nextTb = await tbReader.analyzePosition(cur.position, chess);
      if (!nextTb?.supported || nextTb.partial) break;
      const best = nextTb.winning?.[0] || nextTb.drawn?.[0] || nextTb.losing?.[0];
      if (!best?.action) break;
      pv.push(coordAction(best.action));
      entries = chess.play(entries, best.action);
    } catch {
      break;
    }
  }
  return pv;
}

async function tbAnalysisToLines(tbRes, pos, maxLines = 3) {
  const stmSign = pos.side === "w" ? 1 : -1;
  const ranked = [
    ...(tbRes.winning || []).map(m => ({ ...m, _grp: "win" })),
    ...(tbRes.drawn || []).map(m => ({ ...m, _grp: "draw" })),
    ...(tbRes.losing || []).map(m => ({ ...m, _grp: "loss" })),
  ];
  const limit = Math.max(1, Math.min(maxLines, ranked.length));
  const lines = [];
  for (let i = 0; i < limit; i++) {
    const m = ranked[i];
    const pv = i === 0
      ? (Array.isArray(tbRes.pv) && tbRes.pv.length
          ? tbRes.pv
          : (tbLocalOverride && tbReader ? await buildTbPv(pos, m.action, 6) : [coordAction(m.action)]))
      : [coordAction(m.action)];
    let cp = null;
    let rawCp = null;
    let mate = null;
    let tbVal = 0;
    let display = "0.00";
    let whitePct = 50;
    if (m._grp === "draw" || m.over150) {
      cp = 0;
      rawCp = 0;
      tbVal = 0;
      display = "0.00";
      whitePct = 50;
    } else if (m._grp === "win") {
      if (m.dtm != null) {
        mate = stmSign * Math.max(1, Math.ceil(m.dtm / 2));
        display = mate > 0 ? `M${mate}` : `-M${Math.abs(mate)}`;
        whitePct = mate > 0 ? 100 : 0;
        tbVal = stmSign;
      } else {
        tbVal = stmSign;
        display = stmSign > 0 ? "TB+" : "TB-";
        whitePct = stmSign > 0 ? 96 : 4;
      }
    } else {
      if (m.dtm != null) {
        mate = -stmSign * Math.max(1, Math.ceil(m.dtm / 2));
        display = mate > 0 ? `M${mate}` : `-M${Math.abs(mate)}`;
        whitePct = mate > 0 ? 100 : 0;
        tbVal = -stmSign;
      } else {
        tbVal = -stmSign;
        display = -stmSign > 0 ? "TB+" : "TB-";
        whitePct = -stmSign > 0 ? 96 : 4;
      }
    }
    lines.push({
      depth: 0,
      multipv: i + 1,
      nodes: 0,
      timeMs: 0,
      cp,
      rawCp,
      mate,
      tb: tbVal,
      display,
      whitePct,
      pv,
      source: "tb",
    });
  }
  return lines;
}

function maybeTriggerAiMove() {
  if (!isAiTurn() || aiThinking) return;
  const lv = AI_LEVELS[aiLevel] || AI_LEVELS[3];
  const reqId = ++engineReqCounter;
  aiSearchId = reqId;
  const gameRef = game;
  const ply = game.length - 1;
  const pos = currentPosition();
  const pieceCount = pieceCountOf(pos);

  const launchWasmSearch = () => {
    if (aiSearchId !== reqId || mode !== "ai" || game !== gameRef || game.length - 1 !== ply || !isAiTurn()) return;
    if (!engineReady) {
      aiThinking = false;
      ensureEngineWorker();
      renderPlayers();
      return;
    }
    aiThinking = true;
    activeWorkerReq = { id: reqId, kind: "ai", gameRef, ply };
    const fen = chess.fen(gameRef[0].position);
    const moves = gameRef.slice(1).map(e => coordAction(e.action));
    engineWorker.postMessage({
      type: "search",
      id: reqId,
      fen,
      moves,
      multipv: 1,
      movetime: lv.movetime,
      maxDepth: lv.maxDepth,
      maxNodes: 0,
      pieceCount,
      stmSign: pos.side === "w" ? 1 : -1,
      threads: Math.min(2, analysisThreads),
      hashMb: 32,
    });
    renderPlayers();
  };

  if (pieceCount >= 2 && pieceCount <= 4 && tb) {
    aiThinking = true;
    renderPlayers();
    probeEngineTablebase(pos, { pvPlies: 0 }).then(tbRes => {
      if (aiSearchId !== reqId || mode !== "ai" || game !== gameRef || game.length - 1 !== ply || !isAiTurn()) return;
      const best = tbRes ? (tbRes.winning?.[0] || tbRes.drawn?.[0] || tbRes.losing?.[0]) : null;
      if (best?.action) {
        setTimeout(() => {
          if (aiSearchId !== reqId || mode !== "ai" || game !== gameRef || game.length - 1 !== ply || !isAiTurn()) return;
          aiThinking = false;
          makeAction(best.action, { fromAi: true, animate: true });
        }, 200);
        return;
      }
      launchWasmSearch();
    });
    return;
  }

  if (!engineReady) {
    ensureEngineWorker();
    return;
  }
  launchWasmSearch();
}

function openLocalMode(startFen = null) {
  switchPanel("local");
  flipped = false;
  game = chess.startGame(startFen ? chess.parseFEN(startFen) : chess.startPosition());
  cursor = 0;
  selection = null;
  marks.clear();
  saveCurrentPanel();
  showView("workspace");
  renderWorkspace();
}

function currentPgnHeaders() {
  if ((mode === "online" || mode === "spectate") && onlineGame) {
    const h = {
      event: onlineGame.rated ? "Rated MMChess 4.14" : "Casual MMChess 4.14",
      white: onlineGame.white.name,
      black: onlineGame.black.name,
    };
    if (onlineGame.status === "finished" && onlineGame.result && onlineGame.result !== "*") {
      h.result = onlineGame.result;
    }
    return h;
  }
  if (mode === "ai") {
    const botLabel = `Computer (${AI_LEVELS[aiLevel]?.label || "AI"})`;
    const userLabel = currentUser?.username || guestName;
    return {
      event: "Play vs Computer",
      white: aiSide === "w" ? botLabel : userLabel,
      black: aiSide === "b" ? botLabel : userLabel,
    };
  }
  if (mode === "analysis") {
    return { event: "Analysis board", site: "https://mmchess.mmcr.online", ...analysisHeaders };
  }
  return { event: "Local play", white: "White", black: "Black" };
}

function openAnalysisFromCurrent(customPos = null, opts = {}) {
  const srcGame = game;
  const srcCursor = cursor;
  const srcHeaders = customPos ? {} : (mode !== "analysis" ? currentPgnHeaders() : analysisHeaders);
  switchPanel("analysis");
  if (opts.resetFlip) flipped = false;
  else if (opts.keepFlip != null) flipped = Boolean(opts.keepFlip);
  analysisHeaders = srcHeaders;
  if (analysisLib) {
    if (customPos) {
      analysisRoot = analysisLib.createTree(customPos, chess);
      analysisNode = analysisRoot;
    } else if (srcGame.length > 1) {
      const built = analysisLib.treeFromEntries(srcGame, chess);
      analysisRoot = built.root;
      analysisNode = built.nodes[Math.min(srcCursor, built.nodes.length - 1)] || built.root;
    } else {
      analysisRoot = analysisLib.createTree(srcGame[0].position, chess);
      analysisNode = analysisRoot;
    }
  }
  analysisLines = [];
  analysisLinesNode = null;
  analysisHoverArrow = null;
  bookHoverMark = null;
  treeMenuNode = null;
  analysisDepth = 0;
  analysisNodes = 0;
  selection = null;
  marks.clear();
  saveCurrentPanel();
  showView("workspace");
  ensureEngineWorker();
  renderWorkspace();
  triggerAnalysis();
}

function openEditorMode(seedPos = null) {
  switchPanel("editor");
  if (seedPos) {
    editor = structuredClone(seedPos);
    editorSource = null;
    editorTool = { kind: "move" };
    editorHistory = [chess.fen(editor)];
    editorHistoryIndex = 0;
  } else if (!editorHistory.length) {
    editor = chess.startPosition();
    editorSource = null;
    editorTool = { kind: "move" };
    editorHistory = [chess.fen(editor)];
    editorHistoryIndex = 0;
  }
  selection = null;
  marks.clear();
  saveCurrentPanel();
  showView("workspace");
  renderWorkspace();
}

// === BOARD CREATION & RENDERING ===
function createBoard() {
  board.querySelectorAll(".square").forEach(n => n.remove());
  cells.length = 0;
  fileLabels.length = 0;
  rankLabels.length = 0;
  for (let i = 0; i < 90; i++) {
    const cell = el("button", "square");
    cell.type = "button";
    cell.addEventListener("click", () => onSquareClick(Number(cell.dataset.square)));
    cell.addEventListener("pointerdown", (e) => onSquarePointerDown(e, Number(cell.dataset.square)));
    cell.addEventListener("contextmenu", e => e.preventDefault());
    board.append(cell);
    cells.push(cell);
  }
  renderBoardLayout();
}

function renderBoardLayout() {
  for (let r = 0; r < 10; r++) {
    for (let f = 0; f < 9; f++) {
      const sq = flipped ? r * 9 + (8 - f) : (9 - r) * 9 + f;
      const cell = cells[r * 9 + f];
      cell.dataset.square = String(sq);
      const rk = chess.rankOf(sq);
      const dark = chess.isDarkSquare(sq);
      const terr = rk <= 2 ? " white-territory" : rk >= 7 ? " black-territory" : "";
      const edgeTop = (!flipped && rk === 2) || (flipped && rk === 7) ? " territory-edge-top" : "";
      const edgeBot = (!flipped && rk === 7) || (flipped && rk === 2) ? " territory-edge-bottom" : "";
      cell.className = `square${dark ? " dark" : ""}${terr}${edgeTop}${edgeBot}`;
      cell.innerHTML = "";
      if (f === 0) {
        const lbl = el("span", "coord rank", String(rk));
        cell.append(lbl);
      }
      if (r === 9) {
        const lbl = el("span", "coord file", "abcdefghi"[chess.fileOf(sq)]);
        cell.append(lbl);
      }
    }
  }
}

function cellBySquare(sq) {
  return cells.find(c => Number(c.dataset.square) === sq) || null;
}

function renderBoard() {
  const pos = currentPosition();
  const entry = mode === "editor" ? null : currentEntry();
  const lastAct = entry?.action || null;
  const checkSq = mode !== "editor" && entry?.status?.check ? chess.checkedRoyalSquare(pos) : -1;
  const targets = selection != null ? [...chess.legalActions(pos, { from: selection })] : [];

  if (mode === "editor") board.dataset.editorTool = editorTool.kind;
  else delete board.dataset.editorTool;

  for (const cell of cells) {
    const sq = Number(cell.dataset.square);
    const p = pos.board[sq];
    cell.querySelectorAll(".board-piece, .square-glyph").forEach(n => n.remove());
    cell.classList.remove("last", "last-lunge", "selected", "check", "target", "capture", "lunge");
    if (lastAct && (lastAct.from === sq || lastAct.to === sq || lastAct.capture === sq)) {
      cell.classList.add(lastAct.lunge && lastAct.capture === sq ? "last-lunge" : "last");
    }
    if (selection === sq) cell.classList.add("selected");
    if (sq === checkSq) cell.classList.add("check");
    const tgt = targets.find(a => chess.targetSquare(a) === sq);
    if (tgt) {
      cell.classList.add("target");
      if (tgt.lunge) cell.classList.add("lunge");
      else if (tgt.capture !== null && tgt.capture !== undefined) cell.classList.add("capture");
    }
    cell.dataset.draggable = p && ((mode === "editor" && editorTool.kind === "move") || (humanTurn() && p.side === pos.side)) ? "true" : "false";
    if (p) {
      const wrap = el("span", "board-piece");
      wrap.append(pieceImage(p.side, p.type));
      cell.append(wrap);
    }
  }
  renderBoardAnnotationGlyph();
  renderMarks();
}

function renderBoardAnnotationGlyph() {
  board.querySelectorAll(".square-glyph").forEach(n => n.remove());
  if (mode !== "analysis" || !analysisNode?.action || !analysisLib) return;
  const ann = analysisLib.classifyMove(analysisNode);
  if (!ann) return;
  const cell = cellBySquare(analysisNode.action.to);
  if (!cell) return;
  const badge = el("span", `square-glyph nag-${ann.cls}`, ann.glyph);
  badge.title = ann.winDrop != null ? `${ann.label} (−${ann.winDrop.toFixed(0)}% win)` : ann.label;
  cell.append(badge);
}

function renderMarks() {
  const sqToXY = (sq) => {
    const f = chess.fileOf(sq);
    const r = chess.rankOf(sq);
    const col = flipped ? 8 - f : f;
    const row = flipped ? r : 9 - r;
    return [col + 0.5, row + 0.5];
  };
  const svgParts = [];
  const drawArrow = (from, to, color, opacity = 0.78, width = 0.14) => {
    const [x1, y1] = sqToXY(from);
    const [x2, y2] = sqToXY(to);
    const dx = x2 - x1;
    const dy = y2 - y1;
    const len = Math.hypot(dx, dy);
    if (len < 0.01) return;
    const ux = dx / len;
    const uy = dy / len;
    const ex = x2 - ux * 0.25;
    const ey = y2 - uy * 0.25;
    const px = -uy;
    const py = ux;
    const hw = width * 1.65;
    svgParts.push(
      `<line x1="${x1}" y1="${y1}" x2="${ex}" y2="${ey}" stroke="${color}" stroke-width="${width}" stroke-linecap="round" opacity="${opacity}"/>`,
      `<polygon points="${x2},${y2} ${ex + px * hw},${ey + py * hw} ${ex - px * hw},${ey - py * hw}" fill="${color}" opacity="${opacity}"/>`
    );
  };

  for (const m of marks.values()) {
    if (m.from === m.to) {
      const [x, y] = sqToXY(m.from);
      svgParts.push(`<circle cx="${x}" cy="${y}" r="0.44" fill="none" stroke="${m.color}" stroke-width="0.075" opacity="0.82"/>`);
    } else {
      drawArrow(m.from, m.to, m.color, 0.76, 0.13);
    }
  }
  if (mode === "analysis" && analysisShowArrows && analysisLines.length && analysisLib) {
    const pos = currentPosition();
    const seen = new Set();
    analysisLines.slice(0, 3).forEach((line, idx) => {
      if (!line.pv?.length) return;
      const { firstAction } = analysisLib.pvUciToSan(pos, [line.pv[0]], chess, 1);
      if (!firstAction) return;
      const tgt = chess.targetSquare(firstAction);
      const k = `${firstAction.from}:${tgt}`;
      if (seen.has(k)) return;
      seen.add(k);
      drawArrow(firstAction.from, tgt, idx === 0 ? "#2f77b3" : "#5d8b46", idx === 0 ? 0.72 : 0.45, idx === 0 ? 0.14 : 0.10);
    });
  }
  if (analysisHoverArrow) drawArrow(analysisHoverArrow.from, analysisHoverArrow.to, "#e1ab70", 0.9, 0.16);
  if (bookHoverMark) drawArrow(bookHoverMark.from, bookHoverMark.to, bookHoverMark.color, 0.85, 0.15);
  if (markGesture) {
    if (markGesture.from === markGesture.to) {
      const [x, y] = sqToXY(markGesture.from);
      svgParts.push(`<circle cx="${x}" cy="${y}" r="0.44" fill="none" stroke="${markGesture.color}" stroke-width="0.075" opacity="0.85"/>`);
    } else {
      drawArrow(markGesture.from, markGesture.to, markGesture.color, 0.85, 0.13);
    }
  }
  markLayer.innerHTML = svgParts.join("");
}

// === INTERACTION (CLICK / DRAG / RIGHT-CLICK) ===
function releaseBoardCapture(pointerId) {
  if (pointerId == null) return;
  try {
    if (board.hasPointerCapture?.(pointerId)) board.releasePointerCapture(pointerId);
  } catch {}
}

function removeStrayGhosts() {
  if (dragSource || editorDrag) return;
  document.querySelectorAll(".drag-ghost").forEach(n => n.remove());
}

function cancelPieceDrag() {
  if (!dragSource) {
    removeStrayGhosts();
    return;
  }
  const d = dragSource;
  dragSource = null;
  d.ghost?.remove();
  cellBySquare(d.sq)?.querySelector(".board-piece")?.classList.remove("piece-in-transit");
  releaseBoardCapture(d.pointerId);
  removeStrayGhosts();
}

function cancelEditorDrag() {
  if (!editorDrag) {
    removeStrayGhosts();
    return;
  }
  const d = editorDrag;
  editorDrag = null;
  d.ghost?.remove();
  if (d.mode === "move") {
    cellBySquare(d.fromSquare)?.querySelector(".board-piece")?.classList.remove("piece-in-transit");
  }
  releaseBoardCapture(d.pointerId);
  removeStrayGhosts();
}

function cancelMarkGesture() {
  if (!markGesture) return;
  const pid = markGesture.pointerId;
  markGesture = null;
  releaseBoardCapture(pid);
  renderMarks();
}

function cancelAllInteractions() {
  cancelPieceDrag();
  cancelEditorDrag();
  cancelMarkGesture();
}

function pointedSquare(ev) {
  const target = document.elementFromPoint(ev.clientX, ev.clientY);
  const cell = target?.closest?.("[data-square]");
  return cell ? Number(cell.dataset.square) : null;
}

function onSquarePointerDown(ev, sq) {
  if (!ev.isPrimary) return;
  if (mode === "editor") {
    if (ev.button !== 0) return;
    ev.preventDefault();
    cancelEditorDrag();
    if (editorTool.kind === "move") {
      const occ = editor.board[sq];
      if (!occ) return;
      editorDrag = { pointerId: ev.pointerId, mode: "move", fromSquare: sq, occupant: occ, startX: ev.clientX, startY: ev.clientY, active: false, ghost: null };
    } else if (editorTool.kind === "piece") {
      const occ = chess.piece(editorTool.side, editorTool.type);
      const changed = applyEditorSquare(sq, occ);
      editorDrag = { pointerId: ev.pointerId, mode: "sweep", side: editorTool.side, type: editorTool.type, erase: false, lastSq: sq, changed };
    } else if (editorTool.kind === "erase") {
      const changed = applyEditorSquare(sq, null);
      editorDrag = { pointerId: ev.pointerId, mode: "sweep", erase: true, lastSq: sq, changed };
    }
    return;
  }

  if (ev.button === 2) {
    ev.preventDefault();
    cancelMarkGesture();
    const color = MARK_COLORS[(ev.shiftKey || ev.ctrlKey ? 1 : 0) + (ev.altKey ? 2 : 0)];
    markGesture = { from: sq, to: sq, color, pointerId: ev.pointerId };
    try { board.setPointerCapture?.(ev.pointerId); } catch {}
    renderMarks();
    return;
  }
  if (ev.button !== 0 || !humanTurn()) return;
  const pos = currentPosition();
  const p = pos.board[sq];
  if (p && p.side === pos.side) {
    cancelPieceDrag();
    dragSource = { sq, pointerId: ev.pointerId, startX: ev.clientX, startY: ev.clientY, active: false, ghost: null };
  }
}

document.addEventListener("pointermove", (ev) => {
  if (markGesture && markGesture.pointerId === ev.pointerId) {
    const sq = pointedSquare(ev);
    if (sq != null && sq !== markGesture.to) {
      markGesture.to = sq;
      renderMarks();
    }
    return;
  }
  if (editorDrag && editorDrag.pointerId === ev.pointerId) {
    if (editorDrag.mode === "move" || editorDrag.mode === "tray") {
      if (!editorDrag.active && Math.hypot(ev.clientX - editorDrag.startX, ev.clientY - editorDrag.startY) > 4) {
        editorDrag.active = true;
        const side = editorDrag.mode === "tray" ? editorDrag.side : editorDrag.occupant.side;
        const type = editorDrag.mode === "tray" ? editorDrag.type : editorDrag.occupant.type;
        const g = el("div", "drag-ghost");
        const sz = cells[0]?.getBoundingClientRect().width || 56;
        g.style.width = `${sz}px`;
        g.style.height = `${sz}px`;
        g.style.left = `${ev.clientX}px`;
        g.style.top = `${ev.clientY}px`;
        g.append(pieceImage(side, type));
        document.body.append(g);
        editorDrag.ghost = g;
        if (editorDrag.mode === "move") {
          cellBySquare(editorDrag.fromSquare)?.querySelector(".board-piece")?.classList.add("piece-in-transit");
        }
        try { board.setPointerCapture?.(ev.pointerId); } catch {}
      }
      if (editorDrag.ghost) {
        editorDrag.ghost.style.left = `${ev.clientX}px`;
        editorDrag.ghost.style.top = `${ev.clientY}px`;
      }
    } else if (editorDrag.mode === "sweep") {
      const sq = pointedSquare(ev);
      if (sq != null && sq !== editorDrag.lastSq) {
        editorDrag.lastSq = sq;
        if (applyEditorSquare(sq, editorDrag.erase ? null : chess.piece(editorDrag.side, editorDrag.type))) {
          editorDrag.changed = true;
        }
      }
    }
    return;
  }
  if (dragSource && dragSource.pointerId === ev.pointerId) {
    if (!dragSource.active && Math.hypot(ev.clientX - dragSource.startX, ev.clientY - dragSource.startY) > 5) {
      dragSource.active = true;
      selection = dragSource.sq;
      renderBoard();
      const p = currentPosition().board[dragSource.sq];
      if (p) {
        const g = el("div", "drag-ghost");
        const sz = cells[0]?.getBoundingClientRect().width || 56;
        g.style.width = `${sz}px`;
        g.style.height = `${sz}px`;
        g.style.left = `${ev.clientX}px`;
        g.style.top = `${ev.clientY}px`;
        g.append(pieceImage(p.side, p.type));
        document.body.append(g);
        dragSource.ghost = g;
        cellBySquare(dragSource.sq)?.querySelector(".board-piece")?.classList.add("piece-in-transit");
        try { board.setPointerCapture?.(ev.pointerId); } catch {}
      }
    }
    if (dragSource.ghost) {
      dragSource.ghost.style.left = `${ev.clientX}px`;
      dragSource.ghost.style.top = `${ev.clientY}px`;
    }
  }
});

document.addEventListener("pointerup", (ev) => {
  if (markGesture && markGesture.pointerId === ev.pointerId) {
    const k = `${markGesture.from}:${markGesture.to}`;
    if (marks.has(k) && marks.get(k).color === markGesture.color) marks.delete(k);
    else marks.set(k, { from: markGesture.from, to: markGesture.to, color: markGesture.color });
    markGesture = null;
    releaseBoardCapture(ev.pointerId);
    renderMarks();
    return;
  }
  if (editorDrag && editorDrag.pointerId === ev.pointerId) {
    const d = editorDrag;
    editorDrag = null;
    d.ghost?.remove();
    if (d.mode === "move") {
      cellBySquare(d.fromSquare)?.querySelector(".board-piece")?.classList.remove("piece-in-transit");
    }
    releaseBoardCapture(ev.pointerId);
    removeStrayGhosts();
    if (d.mode === "tray") {
      if (!d.active) setEditorTool({ kind: "piece", side: d.side, type: d.type });
      else {
        const dest = pointedSquare(ev);
        if (dest != null && applyEditorSquare(dest, chess.piece(d.side, d.type))) pushEditorSnapshot();
      }
    } else if (d.mode === "move" && d.active) {
      const dest = pointedSquare(ev);
      if (dest == null) {
        if (applyEditorSquare(d.fromSquare, null)) pushEditorSnapshot();
      } else if (dest !== d.fromSquare) {
        editor.board[d.fromSquare] = null;
        editor.board[dest] = d.occupant;
        editor.halfmove = 0;
        renderBoard();
        renderNotation();
        pushEditorSnapshot();
      }
    } else if (d.mode === "sweep" && d.changed) {
      pushEditorSnapshot();
    }
    return;
  }
  if (dragSource && dragSource.pointerId === ev.pointerId) {
    const d = dragSource;
    dragSource = null;
    d.ghost?.remove();
    cellBySquare(d.sq)?.querySelector(".board-piece")?.classList.remove("piece-in-transit");
    releaseBoardCapture(ev.pointerId);
    removeStrayGhosts();
    if (d.active) {
      suppressClickUntil = performance.now() + 120;
      const dest = pointedSquare(ev);
      if (dest != null && dest !== d.sq) {
        if (!attemptMove(d.sq, dest, false)) renderBoard();
      } else {
        renderBoard();
      }
    }
  }
});

document.addEventListener("pointercancel", (ev) => {
  if (markGesture && markGesture.pointerId === ev.pointerId) {
    cancelMarkGesture();
  }
  if (editorDrag && editorDrag.pointerId === ev.pointerId) {
    const changed = editorDrag.mode === "sweep" && editorDrag.changed;
    cancelEditorDrag();
    if (changed) pushEditorSnapshot();
  }
  if (dragSource && dragSource.pointerId === ev.pointerId) {
    cancelPieceDrag();
  }
});

board.addEventListener("lostpointercapture", (ev) => {
  if (markGesture && markGesture.pointerId === ev.pointerId) {
    cancelMarkGesture();
  }
  if (editorDrag && editorDrag.pointerId === ev.pointerId) {
    const changed = editorDrag.mode === "sweep" && editorDrag.changed;
    cancelEditorDrag();
    if (changed) pushEditorSnapshot();
  }
  if (dragSource && dragSource.pointerId === ev.pointerId) {
    cancelPieceDrag();
  }
});

window.addEventListener("blur", cancelAllInteractions);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) cancelAllInteractions();
});

function onSquareClick(sq) {
  if (performance.now() < suppressClickUntil) return;
  if (mode === "editor" || !humanTurn()) return;
  if (marks.size) { marks.clear(); renderMarks(); }
  const pos = currentPosition();
  if (selection != null) {
    if (selection === sq) {
      selection = null;
      renderBoard();
      return;
    }
    if (attemptMove(selection, sq, true)) return;
  }
  const p = pos.board[sq];
  selection = p && p.side === pos.side ? sq : null;
  renderBoard();
}

function attemptMove(from, to, animate = true) {
  const pos = currentPosition();
  const candidates = [...chess.legalActions(pos, { from })].filter(a => chess.targetSquare(a) === to);
  if (!candidates.length) return false;
  if (candidates.length === 1) {
    makeAction(candidates[0], { animate });
    return true;
  }
  showPromotionDialog(pos.side, candidates, animate);
  return true;
}

function showPromotionDialog(side, candidates, animate = true) {
  const wrap = $("promotion-options");
  wrap.className = `promotion-options${candidates.length === 6 ? " six" : candidates.length >= 7 ? " seven" : ""}`;
  wrap.replaceChildren(...candidates.map(act => {
    const btn = el("button", "button");
    btn.type = "button";
    const img = el("img");
    img.src = assetPath(side, act.promote || "P");
    img.alt = "";
    btn.append(img, el("span", "", act.promote ? chess.names[act.promote] : "Keep Pawn"));
    btn.addEventListener("click", () => {
      $("promotion-dialog").close();
      makeAction(act, { animate });
    });
    return btn;
  }));
  $("promotion-dialog").showModal();
}

function makeAction(action, { fromAi = false, animate = true } = {}) {
  selection = null;
  marks.clear();
  if (mode === "online") {
    if (!onlineLocalSide || !onlineGame || onlineGame.status !== "playing") return;
    if (!animate) {
      lastDraggedOnlineMove = { gameId: onlineGame.id, ply: onlineGame.ply + 1, move: coordAction(action) };
    } else {
      lastDraggedOnlineMove = null;
    }
    wsSend({ type: "game_move", gameId: onlineGame.id, move: coordAction(action) });
    return;
  }
  if (mode === "analysis" && analysisLib) {
    stopBulkAnnotate();
    stopEngineSearch();
    analysisNode = analysisLib.playMove(analysisNode, action, chess);
    playSound(analysisNode.status.check ? "check" : action.capture ? "capture" : "move");
    renderWorkspace(animate ? { action } : null);
    triggerAnalysis();
    return;
  }
  if (mode === "ai" && !fromAi) stopEngineSearch();
  if (cursor < game.length - 1) game = game.slice(0, cursor + 1);
  game = chess.play(game, action);
  cursor = game.length - 1;
  const latest = game[cursor];
  playSound(latest.status.result !== "*" ? "gameover" : latest.status.check ? "check" : action.capture ? "capture" : "move");
  renderWorkspace(animate ? { action } : null);
  if (mode === "ai" && !fromAi && isAiTurn()) maybeTriggerAiMove();
}

// === PIECE SLIDING ANIMATION ===
function movementGeometry(transition) {
  const { action, reverse } = transition ?? {};
  if (!action || matchMedia("(prefers-reduced-motion: reduce)").matches) return null;
  const from = () => cellBySquare(action.from)?.querySelector(".board-piece") || null;
  const to = () => cellBySquare(action.to)?.querySelector(".board-piece") || null;
  const startEl = (reverse ? to : from)();
  let startRel = null;
  if (startEl) {
    const boardRect = board.getBoundingClientRect();
    const startRect = startEl.getBoundingClientRect();
    if (boardRect.width && startRect.width) {
      startRel = {
        x: startRect.left - boardRect.left + startRect.width / 2,
        y: startRect.top - boardRect.top + startRect.height / 2,
        width: startRect.width,
      };
    }
  }
  return { startRel, destination: reverse ? from : to };
}

function animateMovement(movement) {
  if (!movement || !tableEl) return;
  const image = movement.destination();
  if (!image?.animate) return;
  const end = image.getBoundingClientRect();
  if (!end.width || !end.height) return;

  const boardRect = board.getBoundingClientRect();
  const frame = tableEl.getBoundingClientRect();
  const endRelX = end.left - boardRect.left + end.width / 2;
  const endRelY = end.top - boardRect.top + end.height / 2;
  const start = movement.startRel;
  const dx = start ? start.x - endRelX : 0;
  const dy = start ? start.y - endRelY : 0;
  const distance = Math.hypot(dx, dy);
  const traveling = distance > 1;
  const scale = traveling && start.width ? start.width / end.width : 0.84;

  const proxy = image.cloneNode(true);
  proxy.classList.add("moving-piece");
  Object.assign(proxy.style, {
    left: `${end.left - frame.left}px`,
    top: `${end.top - frame.top}px`,
    width: `${end.width}px`,
    height: `${end.height}px`,
  });
  tableEl.append(proxy);
  image.classList.add("piece-in-transit");

  const animation = proxy.animate(
    [
      { transform: `translate(${dx}px, ${dy}px) scale(${scale})`, opacity: traveling ? 1 : 0.5 },
      { transform: "translate(0, 0) scale(1)", opacity: 1 },
    ],
    { duration: traveling ? Math.min(240, 140 + distance / 4) : 130, easing: "cubic-bezier(.2,.7,.3,1)", fill: "backwards" },
  );

  finishMovement = () => {
    finishMovement = null;
    animation.onfinish = null;
    animation.cancel();
    proxy.remove();
    image.classList.remove("piece-in-transit");
  };
  animation.onfinish = finishMovement;
}

// === WORKSPACE RENDERING ===
function renderWorkspace(transition = null) {
  finishMovement?.();
  const movement = movementGeometry(transition);
  $("workspace-view").dataset.mode = mode;
  $("play-panel").hidden = mode === "analysis" || mode === "editor";
  $("analysis-panel").hidden = mode !== "analysis";
  $("editor-panel").hidden = mode !== "editor";
  $("top-tray").hidden = mode !== "editor";
  $("bottom-tray").hidden = mode !== "editor";
  $("top-player").hidden = mode === "editor";
  $("bottom-player").hidden = mode === "editor";
  $("eval-bar").hidden = mode !== "analysis" || !analysisEnabled;

  if (mode === "analysis") syncAnalysisViewFromNode();
  renderBoardLayout();
  renderBoard();
  renderPlayers();
  if (mode === "editor") {
    renderEditorPanel();
  } else if (mode === "analysis") {
    renderEnginePanel();
    renderAnalysisTree();
    renderEvalBar();
  } else {
    renderGamePanel();
  }
  renderBook();
  renderNotation();
  renderSoundToggles();
  animateMovement(movement);
  saveCurrentPanel();
}

const MATERIAL_VALUES = { P: 1, C: 3, N: 3, B: 4, M: 4, R: 5, S: 6 };

function computeMaterial(pos) {
  const total = { w: 0, b: 0 };
  const royals = { w: { K: 0, Q: 0 }, b: { K: 0, Q: 0 } };
  for (const p of pos.board) {
    if (!p) continue;
    if (p.type === "K" || p.type === "Q") royals[p.side][p.type]++;
    else total[p.side] += MATERIAL_VALUES[p.type] || 0;
  }
  for (const side of ["w", "b"]) {
    const extraRoyals = Math.max(0, royals[side].K + royals[side].Q - 1);
    total[side] += extraRoyals * 6;
  }
  return total;
}

function renderPlayers() {
  if (mode === "editor") return;
  const pos = currentPosition();
  const topSide = flipped ? "w" : "b";
  const botSide = flipped ? "b" : "w";
  const cap = chess.capturedPieces(pos);
  const mat = computeMaterial(pos);
  const drawBar = (container, side) => {
    const left = el("div", "player-name");
    const ico = el("span", "player-icon");
    ico.append(pieceImage(side, "K"));
    let label = chess.sideName(side);
    let ratingTxt = "";
    let deltaVal = null;
    if ((mode === "online" || mode === "spectate") && onlineGame) {
      const info = side === "w" ? onlineGame.white : onlineGame.black;
      label = info.name;
      if (info.rating != null) ratingTxt = `(${info.rating})`;
      deltaVal = info.delta;
    } else if (mode === "ai" && side === aiSide) {
      label = `Computer (${AI_LEVELS[aiLevel]?.label || "AI"})`;
    } else if (mode === "ai") {
      label = currentUser ? currentUser.username : guestName;
    }
    left.append(ico, el("span", "", label));
    if (ratingTxt) left.append(el("span", "player-rating", ratingTxt));
    if (deltaVal != null) left.append(el("span", deltaVal >= 0 ? "delta-pos" : "delta-neg", `${deltaVal >= 0 ? "+" : ""}${deltaVal}`));
    if (pos.side === side && currentEntry().status.result === "*") left.append(el("span", "turn-indicator"));

    const right = el("div", "player-right");
    const caps = el("div", "captured");
    const enemySide = chess.opposite(side);
    const counts = new Map();
    for (const pt of cap[side] || []) counts.set(pt, (counts.get(pt) ?? 0) + 1);
    let any = false;
    for (const pt of chess.pieceOrder) {
      const count = counts.get(pt) ?? 0;
      if (!count) continue;
      any = true;
      const chip = el("span", "captured-piece");
      chip.title = `Captured ${chess.sideName(enemySide)} ${chess.names[pt]} × ${count}`;
      chip.append(pieceImage(enemySide, pt));
      if (count > 1) chip.append(el("span", "", String(count)));
      caps.append(chip);
    }
    const diff = mat[side] - mat[enemySide];
    if (diff > 0) {
      any = true;
      const badge = el("span", "material-diff", `+${diff}`);
      badge.title = `Material advantage: +${diff}`;
      caps.append(badge);
    }
    if (!any && mode !== "online" && mode !== "spectate") caps.append(el("span", "captured-empty", "—"));
    right.append(caps);

    if ((mode === "online" || mode === "spectate") && onlineGame) {
      const clk = el("div", "player-clock");
      clk.dataset.clockSide = side;
      clk.textContent = fmtClock(side === "w" ? onlineGame.whiteMs : onlineGame.blackMs);
      right.append(clk);
    }
    container.replaceChildren(left, right);
  };
  drawBar($("top-player"), topSide);
  drawBar($("bottom-player"), botSide);
  updateClockTicks();
}

function updateClockTicks() {
  if ((mode !== "online" && mode !== "spectate") || !onlineGame) return;
  const elapsed = onlineGame.status === "playing" && onlineGame.ply >= 2
    ? Math.max(0, performance.now() - clockSyncBase)
    : 0;
  for (const side of ["w", "b"]) {
    const node = document.querySelector(`[data-clock-side="${side}"]`);
    if (!node) continue;
    const base = side === "w" ? onlineGame.whiteMs : onlineGame.blackMs;
    const active = onlineGame.status === "playing" && onlineGame.ply >= 2 && onlineGame.turn === side;
    const ms = Math.max(0, base - (active ? elapsed : 0));
    node.textContent = fmtClock(ms);
    node.classList.toggle("active", active);
    node.classList.toggle("low", active && ms < 20000);
  }
  const abortEl = $("abort-countdown");
  if (abortEl && onlineGame.status === "playing" && onlineGame.ply < 2 && onlineGame.abortMs != null) {
    const remMs = onlineGame.abortMs - Math.max(0, performance.now() - clockSyncBase);
    const remSec = Math.max(0, Math.ceil(remMs / 1000));
    abortEl.textContent = `${remSec}s to make first move`;
    abortEl.classList.toggle("check-text", remSec <= 10);
  }
}
setInterval(updateClockTicks, 100);

function renderGamePanel() {
  const entry = game[cursor];
  const { position, status } = entry;
  const isOnline = mode === "online" || mode === "spectate";
  const isPlayingOnline = isOnline && onlineGame?.status === "playing";

  $("ai-config-bar").hidden = mode !== "ai";
  $("new-game").hidden = isOnline || mode === "ai";
  $("abort-btn").hidden = !(mode === "online" && isPlayingOnline && onlineGame.ply < 2);
  $("draw").hidden = !(mode === "local" || (mode === "online" && isPlayingOnline && onlineGame.ply >= 2));
  $("resign").hidden = !(mode === "local" || mode === "ai" || (mode === "online" && isPlayingOnline && onlineGame.ply >= 2));
  $("rematch-btn").hidden = !(mode === "online" && onlineGame && onlineGame.status !== "playing");
  $("analyze-game").hidden = isPlayingOnline;
  $("book-toggle").hidden = isPlayingOnline;
  $("book-toggle").disabled = isPlayingOnline;
  if (isPlayingOnline) $("book-card").hidden = true;

  const drawOffer = mode === "online" && isPlayingOnline && onlineGame.drawOfferBy && onlineGame.drawOfferBy !== onlineLocalSide;
  $("draw-offer-bar").hidden = !drawOffer;
  if (mode === "online" && onlineGame?.rematchBy && onlineGame.rematchBy !== onlineLocalSide) {
    $("rematch-btn").textContent = "Accept rematch";
  } else if (mode === "online" && onlineGame?.rematchBy === onlineLocalSide) {
    $("rematch-btn").textContent = "Rematch sent…";
  } else {
    $("rematch-btn").textContent = "Rematch";
  }

  if (mode === "online" && onlineGame) {
    $("play-title").textContent = onlineGame.rated ? "Rated game" : "Casual game";
    $("play-description").textContent = `${fmtTC(onlineGame.tcBaseMs, onlineGame.tcIncMs)} · ${onlineGame.spectators} watching`;
  } else if (mode === "spectate" && onlineGame) {
    $("play-title").textContent = "Spectating";
    $("play-description").textContent = `${fmtTC(onlineGame.tcBaseMs, onlineGame.tcIncMs)} · ${onlineGame.rated ? "Rated" : "Casual"} · ${onlineGame.spectators} watching`;
  } else if (mode === "ai") {
    $("play-title").textContent = "Play vs Computer";
    $("play-description").textContent = "";
  } else {
    $("play-title").textContent = "Local play";
    $("play-description").textContent = "";
  }

  let res = status.result;
  let reason = status.reason;
  if (isOnline && onlineGame && onlineGame.status !== "playing" && cursor === game.length - 1) {
    res = onlineGame.result;
    reason = onlineGame.reason || (onlineGame.status === "aborted" ? "Aborted" : "");
  }
  const ended = res !== "*" || (isOnline && onlineGame?.status === "aborted" && cursor === game.length - 1);
  const winner = res === "1-0" ? "w" : res === "0-1" ? "b" : null;
  const title = winner ? `${chess.sideName(winner)} wins` : ended ? (onlineGame?.status === "aborted" ? "Aborted" : "Draw") : `${chess.sideName(position.side)} to move`;
  const caption = ended ? reason : status.check ? "Check" : `Move ${position.fullmove}`;

  const headline = el("div", "status-main");
  if (!ended || winner) headline.append(pieceImage(winner ?? position.side, "K"));
  headline.append(el("span", "", title));
  let detailEl;
  if (!ended && isPlayingOnline && onlineGame.ply < 2 && onlineGame.abortMs != null) {
    const remSec = Math.max(0, Math.ceil((onlineGame.abortMs - Math.max(0, performance.now() - clockSyncBase)) / 1000));
    detailEl = el("p", `status-detail${remSec <= 10 ? " check-text" : ""}`, `${remSec}s to make first move`);
    detailEl.id = "abort-countdown";
  } else {
    detailEl = el("p", `status-detail${status.check && !ended ? " check-text" : ""}`, caption);
  }
  $("status").replaceChildren(headline, detailEl);
  $("counter").replaceChildren(el("strong", "", `${position.halfmove} / 150`), document.createTextNode("No cap/pawn"));

  const list = $("move-list");
  const frag = document.createDocumentFragment();
  for (let i = 1; i < game.length; i += 2) {
    const row = el("div", "move-row");
    row.append(el("span", "", String(game[i - 1].position.fullmove)));
    for (const ply of [i, i + 1]) {
      if (ply >= game.length) { row.append(el("span")); continue; }
      const b = el("button", "", game[ply].notation);
      b.type = "button";
      if (ply === cursor) b.setAttribute("aria-current", "step");
      b.addEventListener("click", () => { cursor = ply; selection = null; renderWorkspace(); if (mode === "ai" && isAiTurn()) maybeTriggerAiMove(); });
      row.append(b);
    }
    frag.append(row);
  }
  if (!frag.children.length) frag.append(el("p", "empty-moves", "No moves yet."));
  list.replaceChildren(frag);
  list.scrollTop = list.scrollHeight;

  document.querySelectorAll("[data-step]").forEach(b => {
    const s = b.dataset.step;
    b.disabled = s === "first" || s === "prev" ? cursor <= 0 : cursor >= game.length - 1;
  });
}

// === EDITOR ===
function setEditorTool(tool) {
  editorTool = tool;
  renderEditorPanel();
  renderBoard();
}
function applyEditorSquare(sq, occupant) {
  const cur = editor.board[sq];
  if ((!cur && !occupant) || (cur && occupant && cur.side === occupant.side && cur.type === occupant.type)) return false;
  editor.board[sq] = occupant;
  editor.halfmove = 0;
  renderBoard();
  renderNotation();
  return true;
}
function pushEditorSnapshot() {
  const f = chess.fen(editor);
  editorHistory = editorHistory.slice(0, editorHistoryIndex + 1);
  editorHistory.push(f);
  editorHistoryIndex = editorHistory.length - 1;
  renderEditorPanel();
}
function renderTray(container, side) {
  const btns = [];
  const moveBtn = el("button", "tray-button");
  moveBtn.type = "button";
  moveBtn.title = "Move piece";
  moveBtn.append(svgIcon("icon-pointer"));
  pressed(moveBtn, editorTool.kind === "move");
  moveBtn.addEventListener("click", () => setEditorTool({ kind: "move" }));
  btns.push(moveBtn);

  for (const pt of chess.pieceOrder) {
    const b = el("button", "tray-button");
    b.type = "button";
    b.title = `${chess.sideName(side)} ${chess.names[pt]}`;
    b.append(pieceImage(side, pt));
    pressed(b, editorTool.kind === "piece" && editorTool.side === side && editorTool.type === pt);
    b.addEventListener("pointerdown", (e) => {
      if (!e.isPrimary || e.button !== 0) return;
      e.preventDefault();
      cancelEditorDrag();
      editorDrag = { pointerId: e.pointerId, mode: "tray", side, type: pt, startX: e.clientX, startY: e.clientY, active: false, ghost: null };
    });
    btns.push(b);
  }

  const eraseBtn = el("button", "tray-button");
  eraseBtn.type = "button";
  eraseBtn.dataset.tool = "erase";
  eraseBtn.title = "Erase piece";
  eraseBtn.append(svgIcon("icon-trash"));
  pressed(eraseBtn, editorTool.kind === "erase");
  eraseBtn.addEventListener("click", () => setEditorTool({ kind: "erase" }));
  btns.push(eraseBtn);
  container.replaceChildren(...btns);
}
function renderEditorPanel() {
  renderTray($("top-tray"), flipped ? "w" : "b");
  renderTray($("bottom-tray"), flipped ? "b" : "w");
  pressed($("editor-side-w"), editor.side === "w");
  pressed($("editor-side-b"), editor.side === "b");
  $("editor-undo").disabled = editorHistoryIndex <= 0;
  $("editor-redo").disabled = editorHistoryIndex >= editorHistory.length - 1;
}
function validateEditor() {
  const err = chess.validatePosition(editor);
  const elMsg = $("editor-message");
  if (err) {
    elMsg.textContent = err;
    elMsg.className = "message error";
    elMsg.hidden = false;
    return false;
  }
  elMsg.hidden = true;
  return true;
}

// === ANALYSIS ENGINE & TREE ===
function applyEvalBarFill(pct) {
  $("eval-bar-fill").style.transform = `scaleY(${(Math.max(0, Math.min(100, pct)) / 100).toFixed(4)})`;
}
function stepEvalBar(ts) {
  const dt = evalBarLastTs ? Math.min(0.05, Math.max(0.001, (ts - evalBarLastTs) / 1000)) : 1 / 60;
  evalBarLastTs = ts;
  const omega = 7.5;
  const offset = evalBarDisplayPct - evalBarTargetPct;
  const decay = Math.exp(-omega * dt);
  const nextOff = (offset + (evalBarVel + omega * offset) * dt) * decay;
  const nextVel = (evalBarVel - omega * (evalBarVel + omega * offset) * dt) * decay;
  evalBarDisplayPct = evalBarTargetPct + nextOff;
  evalBarVel = nextVel;
  if (Math.abs(evalBarTargetPct - evalBarDisplayPct) < 0.03 && Math.abs(evalBarVel) < 0.05) {
    evalBarDisplayPct = evalBarTargetPct;
    evalBarVel = 0;
    evalBarRaf = 0;
    evalBarLastTs = 0;
    applyEvalBarFill(evalBarDisplayPct);
    return;
  }
  applyEvalBarFill(evalBarDisplayPct);
  evalBarRaf = requestAnimationFrame(stepEvalBar);
}
function formatEvalBarLabel(line) {
  if (!line) return "0.00";
  if (line.mate != null) return `M${Math.abs(line.mate)}`;
  if (line.cp != null) {
    const absCp = Math.abs(line.cp);
    if (absCp >= 9995) return String(Math.round(absCp / 100));
    if (absCp >= 1000) return (absCp / 100).toFixed(1);
    return (absCp / 100).toFixed(2);
  }
  return String(line.display ?? "0.00").replace(/^[+-]/, "");
}
function renderEvalBar() {
  const bar = $("eval-bar");
  if (mode !== "analysis" || !analysisEnabled) { bar.hidden = true; return; }
  bar.hidden = false;
  bar.classList.toggle("flipped", flipped);
  let whitePct = 50, label = "0.00", whiteAdv = true;
  const boardTerminal = Boolean(analysisLib?.isBoardTerminal(analysisNode));
  if (boardTerminal && analysisNode.status.result === "1-0") { whitePct = 100; label = "1-0"; whiteAdv = true; }
  else if (boardTerminal && analysisNode.status.result === "0-1") { whitePct = 0; label = "0-1"; whiteAdv = false; }
  else if (boardTerminal && analysisNode.status.result === "1/2-1/2") { whitePct = 50; label = "1/2"; whiteAdv = true; }
  else if (analysisLines[0]) {
    const top = analysisLines[0];
    whitePct = top.whitePct ?? 50;
    label = formatEvalBarLabel(top);
    whiteAdv = top.mate != null ? top.mate > 0 : top.cp != null ? top.cp >= 0 : whitePct >= 50;
  }
  evalBarTargetPct = whitePct;
  evalBarLabel = label;
  evalBarWhiteAdv = whiteAdv;
  const showBottom = flipped ? !evalBarWhiteAdv : evalBarWhiteAdv;
  $("eval-score-top").textContent = showBottom ? "" : evalBarLabel;
  $("eval-score-bottom").textContent = showBottom ? evalBarLabel : "";
  if (!evalBarInitialized) {
    evalBarDisplayPct = evalBarTargetPct;
    evalBarInitialized = true;
    applyEvalBarFill(evalBarDisplayPct);
  } else if (!evalBarRaf) {
    evalBarLastTs = 0;
    evalBarRaf = requestAnimationFrame(stepEvalBar);
  }
}

function syncAnalysisViewFromNode() {
  if (mode !== "analysis" || analysisLinesNode === analysisNode) return;
  analysisLinesNode = analysisNode;
  const cached = analysisNode?.eval;
  if (cached?.lines?.length) {
    analysisLines = cached.lines.slice(0, analysisMultiPv);
    analysisDepth = cached.depth || 0;
    analysisNodes = cached.nodes || 0;
  } else {
    analysisLines = [];
    analysisDepth = 0;
    analysisNodes = 0;
  }
}

function triggerAnalysis(force = false, opts = {}) {
  const deeper = Boolean(opts.deeper);
  if (bulkAnnotate && !force) {
    syncAnalysisViewFromNode();
    renderEnginePanel();
    renderMarks();
    return;
  }
  if (bulkAnnotate) stopBulkAnnotate();
  stopEngineSearch();
  if (mode !== "analysis" || view !== "workspace" || !analysisLib) return;
  if (!analysisEnabled) { syncAnalysisViewFromNode(); renderEnginePanel(); renderMarks(); return; }

  const targetNode = analysisNode;
  if (analysisLib.isBoardTerminal(targetNode)) {
    analysisLines = [];
    analysisLinesNode = targetNode;
    analysisDepth = 0;
    analysisNodes = 0;
    renderEnginePanel();
    renderMarks();
    return;
  }

  const cached = targetNode.eval;
  if (!force && cached && cached.complete && cached.movetime >= analysisMovetime && cached.multipv >= analysisMultiPv) {
    analysisLines = cached.lines.slice(0, analysisMultiPv);
    analysisLinesNode = targetNode;
    analysisDepth = cached.depth;
    analysisNodes = cached.nodes;
    renderEnginePanel();
    renderMarks();
    return;
  }

  const reqMovetime = deeper
    ? Math.min(180000, Math.max((cached?.movetime || analysisMovetime) * 3, 15000))
    : analysisMovetime;
  const preserveExisting = deeper && Boolean(cached && cached.multipv === analysisMultiPv && cached.lines?.length);
  const minDepth = preserveExisting ? (cached.depth || analysisDepth) : 0;
  if (!preserveExisting) {
    if (cached?.lines?.length) {
      analysisLines = cached.lines.slice(0, analysisMultiPv);
      analysisDepth = cached.depth || 0;
      analysisNodes = cached.nodes || 0;
    } else {
      analysisLines = [];
      analysisDepth = 0;
      analysisNodes = 0;
    }
  }
  analysisLinesNode = targetNode;
  analysisRunning = true;
  analysisDeepening = deeper;
  const reqId = ++engineReqCounter;
  analysisSearchId = reqId;
  renderEnginePanel();

  const dispatchWasmSearch = () => {
    if (analysisSearchId !== reqId || mode !== "analysis" || view !== "workspace" || analysisNode !== targetNode || !analysisEnabled) return;
    ensureEngineWorker();
    if (!engineReady) {
      analysisRunning = false;
      analysisDeepening = false;
      renderEnginePanel();
      return;
    }
    analysisDebounce = setTimeout(() => {
      if (analysisSearchId !== reqId || mode !== "analysis" || view !== "workspace" || analysisNode !== targetNode || !analysisEnabled) return;
      activeWorkerReq = {
        id: reqId,
        kind: "analysis",
        targetNode,
        multipv: analysisMultiPv,
        movetime: reqMovetime,
        preserveExisting,
        minDepth,
      };
      const fen = chess.fen(analysisRoot.position);
      const actions = analysisLib.pathActions(targetNode);
      const pieceCount = pieceCountOf(targetNode.position);
      engineWorker.postMessage({
        type: "search",
        id: reqId,
        fen,
        moves: actions,
        multipv: analysisMultiPv,
        movetime: reqMovetime,
        maxDepth: 0,
        maxNodes: 0,
        pieceCount,
        stmSign: targetNode.position.side === "w" ? 1 : -1,
        threads: analysisThreads,
        hashMb: 32,
      });
    }, 60);
  };

  if (!deeper && pieceCountOf(targetNode.position) >= 2 && pieceCountOf(targetNode.position) <= 4 && tb) {
    probeEngineTablebase(targetNode.position, { pvPlies: 6 }).then(async (tbRes) => {
      if (analysisSearchId !== reqId || mode !== "analysis" || view !== "workspace" || analysisNode !== targetNode || !analysisEnabled) return;
      if (tbRes) {
        const lines = await tbAnalysisToLines(tbRes, targetNode.position, analysisMultiPv);
        if (analysisSearchId !== reqId || mode !== "analysis" || view !== "workspace" || analysisNode !== targetNode || !analysisEnabled) return;
        targetNode.eval = {
          depth: 0,
          nodes: 0,
          timeMs: 0,
          movetime: Infinity,
          multipv: analysisMultiPv,
          lines,
          complete: true,
          source: "tb",
        };
        analysisLines = lines;
        analysisLinesNode = targetNode;
        analysisDepth = 0;
        analysisNodes = 0;
        analysisRunning = false;
        analysisDeepening = false;
        renderEnginePanel();
        renderMarks();
        refreshNodeAnnotations(targetNode);
        return;
      }
      dispatchWasmSearch();
    });
    return;
  }

  dispatchWasmSearch();
}

function renderEnginePanel() {
  const toggleBtn = $("analysis-engine-toggle");
  pressed(toggleBtn, analysisEnabled);
  toggleBtn.textContent = analysisEnabled ? "WASM On" : "WASM Off";
  const boardTerminal = Boolean(analysisLib?.isBoardTerminal(analysisNode));
  const deeperBtn = $("analysis-deeper");
  deeperBtn.disabled = !analysisEnabled || boardTerminal;
  deeperBtn.textContent = analysisDeepening ? "■" : "+";
  pressed(deeperBtn, analysisDeepening);
  updateEngineMeta();

  const wrap = $("analysis-lines");
  if (!analysisEnabled) {
    wrap.replaceChildren(el("p", "pv-empty", "Engine paused. Click WASM On to evaluate locally."));
    renderEvalBar();
    return;
  }
  if (boardTerminal) {
    wrap.replaceChildren(el("p", "pv-empty", "Game over in this position."));
    renderEvalBar();
    return;
  }
  if (!analysisLines.length) {
    wrap.replaceChildren(el("p", "pv-empty", engineReady ? "Searching…" : engineStatusMsg));
    renderEvalBar();
    return;
  }
  const pos = analysisNode.position;
  wrap.replaceChildren(...analysisLines.map(line => {
    const btn = el("button", "pv-line");
    btn.type = "button";
    const disp = line.display ?? "0.00";
    const cls = disp.startsWith("+") || disp.startsWith("M") ? "pos" : disp.startsWith("-") ? "neg" : "";
    const badge = el("span", `pv-score${cls ? ` ${cls}` : ""}`, disp);
    const { sanList, firstAction } = analysisLib.pvUciToSan(pos, line.pv ?? [], chess, 8);
    const movesEl = el("span", "pv-moves");
    if (sanList.length) {
      const startNum = pos.side === "w" ? `${pos.fullmove}.` : `${pos.fullmove}...`;
      movesEl.append(el("strong", "", `${startNum}${sanList[0]}`));
      let s = pos.side, fm = pos.fullmove;
      for (let i = 1; i < sanList.length; i++) {
        if (s === "w") s = "b"; else { s = "w"; fm++; }
        movesEl.append(document.createTextNode(s === "w" ? ` ${fm}.${sanList[i]}` : ` ${sanList[i]}`));
      }
    } else {
      movesEl.textContent = (line.pv ?? []).join(" ");
    }
    btn.append(badge, movesEl);
    if (firstAction) {
      btn.addEventListener("mouseenter", () => { analysisHoverArrow = { from: firstAction.from, to: chess.targetSquare(firstAction) }; renderMarks(); });
      btn.addEventListener("mouseleave", () => { analysisHoverArrow = null; renderMarks(); });
      btn.addEventListener("click", () => { analysisHoverArrow = null; makeAction(firstAction); });
    }
    return btn;
  }));
  renderEvalBar();
}

function bestMoveSanForNode(node) {
  if (!node?.parent || !analysisLib) return null;
  const bestUci = node.parent.eval?.lines?.[0]?.pv?.[0];
  if (!bestUci || bestUci === node.uci) return null;
  const { sanList } = analysisLib.pvUciToSan(node.parent.position, [bestUci], chess, 1);
  return sanList[0] || null;
}

function updateAnnotateButton() {
  const btn = $("analysis-annotate");
  if (!btn) return;
  const hasMoves = Boolean(analysisRoot?.children?.length);
  btn.disabled = !hasMoves && !bulkAnnotate;
  if (bulkAnnotate) {
    btn.textContent = `Stop (${bulkAnnotate.index}/${bulkAnnotate.total})`;
    btn.classList.add("running");
  } else {
    btn.textContent = "Annotate";
    btn.classList.remove("running");
  }
}

function stopBulkAnnotate() {
  if (!bulkAnnotate) return;
  bulkAnnotate = null;
  if (activeWorkerReq?.kind === "annotate") {
    activeWorkerReq = null;
    if (engineWorker) engineWorker.postMessage({ type: "stop" });
  }
  updateAnnotateButton();
  renderAnalysisSummary();
  if (notationFormat === "pgn") renderNotation();
}

function startBulkAnnotate() {
  if (bulkAnnotate) {
    stopBulkAnnotate();
    if (mode === "analysis" && analysisEnabled && view === "workspace") triggerAnalysis();
    return;
  }
  if (!analysisRoot || !analysisRoot.children.length || !analysisLib) return;
  const movetime = 500;
  const queue = [];
  let cur = analysisRoot;
  while (cur) {
    const needsEval = !analysisLib.isBoardTerminal(cur) && !(cur.eval && (cur.eval.depth >= 10 || cur.eval.movetime >= 450));
    if (needsEval) queue.push(cur);
    cur = cur.children[0] ?? null;
  }
  if (!queue.length) {
    renderAnalysisTree();
    renderBoardAnnotationGlyph();
    renderNotation();
    toast("All mainline moves are already annotated.");
    return;
  }
  stopEngineSearch();
  analysisRunning = false;
  analysisDeepening = false;
  bulkAnnotate = { queue, index: 0, total: queue.length, movetime, active: true, waitingReady: false };
  updateAnnotateButton();
  renderAnalysisSummary();
  ensureEngineWorker();
  if (!engineReady) {
    bulkAnnotate.waitingReady = true;
    return;
  }
  runNextBulkNode();
}

function runNextBulkNode() {
  if (!bulkAnnotate || mode !== "analysis" || view !== "workspace") {
    stopBulkAnnotate();
    return;
  }
  if (bulkAnnotate.index >= bulkAnnotate.queue.length) {
    bulkAnnotate = null;
    updateAnnotateButton();
    renderAnalysisSummary();
    renderBoardAnnotationGlyph();
    renderNotation();
    toast("Annotation complete.");
    if (analysisEnabled) triggerAnalysis();
    return;
  }
  updateAnnotateButton();
  renderAnalysisSummary();
  const runRef = bulkAnnotate;
  const targetNode = runRef.queue[runRef.index];
  const pieceCount = pieceCountOf(targetNode.position);

  const launchWasm = () => {
    if (bulkAnnotate !== runRef || mode !== "analysis" || view !== "workspace") return;
    ensureEngineWorker();
    if (!engineReady) {
      runRef.waitingReady = true;
      return;
    }
    const reqId = ++engineReqCounter;
    activeWorkerReq = { id: reqId, kind: "annotate", targetNode, movetime: runRef.movetime };
    const fen = chess.fen(analysisRoot.position);
    const actions = analysisLib.pathActions(targetNode);
    engineWorker.postMessage({
      type: "search",
      id: reqId,
      fen,
      moves: actions,
      multipv: 1,
      movetime: runRef.movetime,
      maxDepth: 0,
      maxNodes: 0,
      pieceCount,
      stmSign: targetNode.position.side === "w" ? 1 : -1,
      threads: analysisThreads,
      hashMb: 32,
    });
  };

  if (pieceCount >= 2 && pieceCount <= 4 && tb) {
    probeEngineTablebase(targetNode.position, { pvPlies: 0 }).then(async (tbRes) => {
      if (bulkAnnotate !== runRef || mode !== "analysis" || view !== "workspace") return;
      if (tbRes) {
        const lines = await tbAnalysisToLines(tbRes, targetNode.position, 1);
        if (bulkAnnotate !== runRef || mode !== "analysis" || view !== "workspace") return;
        targetNode.eval = {
          depth: 0,
          nodes: 0,
          timeMs: 0,
          movetime: Infinity,
          multipv: 1,
          lines,
          complete: true,
          source: "tb",
        };
        refreshNodeAnnotations(targetNode);
        runRef.index++;
        runNextBulkNode();
        return;
      }
      launchWasm();
    });
    return;
  }

  launchWasm();
}

function applyTreeButtonContent(btn, node, isMain) {
  btn.classList.remove("has-inaccuracy", "has-mistake", "has-blunder", "has-good", "has-brilliant", "has-interesting");
  const ann = analysisLib ? analysisLib.classifyMove(node) : null;
  if (ann) {
    btn.classList.add(`has-${ann.cls}`);
    const bestSan = !ann.manual && (ann.cls === "inaccuracy" || ann.cls === "mistake" || ann.cls === "blunder")
      ? bestMoveSanForNode(node)
      : null;
    const dropTxt = ann.winDrop != null ? ` (−${ann.winDrop.toFixed(0)}% win)` : "";
    btn.title = `${ann.label} (${ann.glyph})${dropTxt}${bestSan ? ` · Best: ${bestSan}` : ""}`;
  } else {
    btn.removeAttribute("title");
  }
  if (isMain) {
    const label = el("span", "tree-move-label");
    label.append(document.createTextNode(node.notation));
    if (ann) label.append(el("span", `nag-glyph nag-${ann.cls}`, ann.glyph));
    const parts = [label];
    if (node.eval?.lines?.[0]?.display) {
      parts.push(el("span", "tree-move-eval", node.eval.lines[0].display));
    }
    btn.replaceChildren(...parts);
  } else {
    const parts = [document.createTextNode(node.notation)];
    if (ann) parts.push(el("span", `nag-glyph nag-${ann.cls}`, ann.glyph));
    btn.replaceChildren(...parts);
  }
}

function makeTreeButton(node, isMain) {
  const btn = el("button", isMain ? "move tree-move" : "tree-var-move");
  btn.type = "button";
  btn.dataset.nodeId = String(node.id);
  applyTreeButtonContent(btn, node, isMain);
  if (node === analysisNode) btn.setAttribute("aria-current", "step");
  btn.addEventListener("click", () => {
    analysisNode = node;
    selection = null;
    renderWorkspace();
    triggerAnalysis();
  });
  btn.addEventListener("contextmenu", (ev) => {
    ev.preventDefault();
    treeMenuNode = node;
    const menu = $("tree-menu");
    menu.style.left = `${Math.min(window.innerWidth - 210, ev.clientX)}px`;
    menu.style.top = `${Math.min(window.innerHeight - 200, ev.clientY)}px`;
    menu.hidden = false;
  });
  return btn;
}

function appendVariationLine(container, startNode, asSub) {
  const span = el("span", asSub ? "sub-variation" : "variation-line");
  if (asSub) span.append(document.createTextNode("("));
  let cur = startNode;
  let first = true;
  while (cur) {
    const before = cur.parent.position;
    if (before.side === "w") span.append(el("span", "var-num", `${before.fullmove}.`));
    else if (first) span.append(el("span", "var-num", `${before.fullmove}…`));
    span.append(makeTreeButton(cur, false), document.createTextNode(" "));
    first = false;
    for (const sub of cur.parent.children.slice(1)) {
      if (sub !== cur) span.append(appendVariationLine(span, sub, true), document.createTextNode(" "));
    }
    cur = cur.children[0] ?? null;
  }
  if (asSub) span.append(document.createTextNode(")"));
  return span;
}

function renderAnalysisStatus() {
  const { position, status } = analysisNode;
  const ended = status.result !== "*";
  const winner = status.result === "1-0" ? "w" : status.result === "0-1" ? "b" : null;
  const headline = el("div", "status-main");
  if (!ended || winner) headline.append(pieceImage(winner ?? position.side, "K"));
  headline.append(el("span", "", winner ? `${chess.sideName(winner)} wins` : ended ? "Draw" : `${chess.sideName(position.side)} to move`));
  const ann = analysisLib ? analysisLib.classifyMove(analysisNode) : null;
  const detail = el("p", `status-detail${status.check && !ended ? " check-text" : ""}`);
  if (ann) {
    detail.append(el("span", `status-nag nag-${ann.cls}`, `${ann.label} (${ann.glyph})`));
    const bestSan = !ann.manual && (ann.cls === "inaccuracy" || ann.cls === "mistake" || ann.cls === "blunder")
      ? bestMoveSanForNode(analysisNode)
      : null;
    if (bestSan) detail.append(document.createTextNode(` · Best: ${bestSan}`));
  } else {
    detail.textContent = ended ? status.reason : status.check ? "Check" : `Ply ${analysisNode.ply}`;
  }
  $("analysis-status").replaceChildren(headline, detail);
}

function renderAnalysisSummary() {
  const sumEl = $("analysis-summary");
  if (!sumEl || !analysisLib) return;
  const s = analysisLib.summarizeMainline(analysisRoot);
  const totalFlags = s.w.inaccuracy + s.w.mistake + s.w.blunder + s.b.inaccuracy + s.b.mistake + s.b.blunder;
  if (!totalFlags && !bulkAnnotate) {
    sumEl.hidden = true;
    return;
  }
  const makeSide = (label, counts) => {
    const wrap = el("span", "summary-side");
    wrap.append(
      el("strong", "", label),
      el("span", "summary-item nag-inaccuracy", `${counts.inaccuracy}?!`),
      el("span", "summary-item nag-mistake", `${counts.mistake}?`),
      el("span", "summary-item nag-blunder", `${counts.blunder}??`)
    );
    return wrap;
  };
  const nodes = [makeSide("W", s.w), makeSide("B", s.b)];
  if (bulkAnnotate) {
    nodes.push(el("span", "summary-progress", `${bulkAnnotate.index}/${bulkAnnotate.total}`));
  }
  sumEl.replaceChildren(...nodes);
  sumEl.hidden = false;
}

function renderAnalysisTree() {
  const { position } = analysisNode;
  renderAnalysisStatus();
  renderAnalysisSummary();
  updateAnnotateButton();
  $("analysis-counter").replaceChildren(el("strong", "", `${position.halfmove} / 150`), document.createTextNode("No cap/pawn"));
  $("analysis-promote").disabled = !analysisNode.parent || !analysisLib || analysisLib.isMainline(analysisNode);
  $("analysis-delete").disabled = !analysisNode.parent;

  const treeEl = $("analysis-tree");
  const frag = document.createDocumentFragment();
  let row = null;
  let cur = analysisRoot.children[0] ?? null;
  while (cur) {
    const before = cur.parent.position;
    const sid = cur.parent.children.slice(1);
    if (before.side === "w") {
      row = el("div", "move-row");
      row.append(el("span", "", String(before.fullmove)), makeTreeButton(cur, true), el("span"));
      frag.append(row);
      if (sid.length) {
        row.children[2].replaceWith(el("span", "tree-ellipsis", "…"));
        row = null;
        const vbox = el("div", "variation-block");
        for (const alt of sid) vbox.append(appendVariationLine(vbox, alt, false));
        frag.append(vbox);
      }
    } else {
      const btn = makeTreeButton(cur, true);
      if (row) { row.children[2].replaceWith(btn); row = null; }
      else {
        const r = el("div", "move-row");
        r.append(el("span", "", String(before.fullmove)), el("span", "tree-ellipsis", "…"), btn);
        frag.append(r);
      }
      if (sid.length) {
        const vbox = el("div", "variation-block");
        for (const alt of sid) vbox.append(appendVariationLine(vbox, alt, false));
        frag.append(vbox);
      }
    }
    cur = cur.children[0] ?? null;
  }
  if (!frag.children.length) frag.append(el("p", "empty-moves", "Play moves on the board to build variations."));
  treeEl.replaceChildren(frag);

  document.querySelectorAll("[data-astep]").forEach(b => {
    const s = b.dataset.astep;
    b.disabled = (s === "first" || s === "prev") ? !analysisNode.parent : !analysisNode.children.length;
  });
}

function refreshNodeAnnotations(node) {
  if (!node) return;
  const treeEl = $("analysis-tree");
  const touched = [node, ...(node.children || [])];
  for (const n of touched) {
    if (!n.parent) continue;
    const btn = treeEl.querySelector(`button[data-node-id="${n.id}"]`);
    if (btn) applyTreeButtonContent(btn, n, btn.classList.contains("tree-move"));
  }
  renderAnalysisSummary();
  if (analysisNode === node || analysisNode?.parent === node) {
    renderBoardAnnotationGlyph();
    renderAnalysisStatus();
  }
  if (notationFormat === "pgn") renderNotation();
}

// === TABLEBASE BOOK ===
async function initTablebaseSource() {
  if (!tb || tbReader) return;
  if (tbInitPromise) return tbInitPromise;
  tbInitPromise = (async () => {
    const httpSrc = new tb.HttpRelativeSource("tablebases/");
    if (await httpSrc.detect()) {
      tbReader = new tb.TablebaseReader(httpSrc);
      tbStatusMsg = "";
    } else {
      tbStatusMsg = "Hosted tablebases unavailable. Choose a local folder.";
    }
  })();
  return tbInitPromise;
}

async function renderBook() {
  const card = $("book-card");
  const isAnalysis = mode === "analysis";
  const hostBody = isAnalysis ? $("analysis-game-body") : document.querySelector("#play-panel .game-body");
  if (hostBody && card.parentElement !== hostBody) hostBody.append(card);
  const allow = bookOpen && !onlinePlaying() && mode !== "editor";
  card.hidden = !allow;
  pressed($("book-toggle"), allow);
  pressed($("analysis-book-toggle"), allow);
  document.querySelectorAll(".sidebar").forEach(s => { s.dataset.book = allow ? "open" : "closed"; });
  if (!allow) return;

  const body = $("book-body");
  const sum = $("book-summary");
  const pos = currentPosition();
  const reqId = ++bookReqId;
  sum.hidden = true;
  body.replaceChildren(el("div", "book-empty", "Probing tablebase…"));
  try {
    const analysis = await probeTablebaseUnified(pos, { pvPlies: 0 });
    if (reqId !== bookReqId) return;
    $("book-source").textContent = tbLocalOverride
      ? "Local TB"
      : (tbServerAvailable !== false || tbReader ? "3–4pc TB" : "");
    if (!tbLocalOverride && tbServerAvailable === false && !tbReader) {
      sum.hidden = true;
      body.replaceChildren(el("div", "book-empty", tbStatusMsg || "Tablebase unavailable."));
      return;
    }
    if (!analysis?.supported) {
      sum.hidden = true;
      body.replaceChildren(el("div", "book-empty", tbLocalOverride ? "Not in selected local tablebase." : "Not in hosted 3–4pc tablebase."));
      return;
    }

    const knownCount = (analysis.winning?.length || 0) + (analysis.drawn?.length || 0) + (analysis.losing?.length || 0);
    const unknownCount = analysis.unknown?.length ?? 0;
    let verdictCls, leftText, rightText;
    if (analysis.partial && analysis.wdl === 1) {
      verdictCls = "win";
      leftText = `${chess.sideName(analysis.side)} is winning`;
      rightText = analysis.cursed ? "Partial · Cursed win" : "Partial · Win";
    } else if (analysis.partial && analysis.atLeastDraw) {
      verdictCls = "draw";
      leftText = "Partial tablebase";
      rightText = "At least draw";
    } else if (analysis.partial) {
      verdictCls = "unknown";
      leftText = "Partial tablebase";
      rightText = `${knownCount} known · ${unknownCount} unknown`;
    } else {
      const verdictWord = analysis.wdl > 0 ? "winning" : analysis.wdl < 0 ? "losing" : "drawn";
      verdictCls = analysis.wdl > 0 ? "win" : analysis.wdl < 0 ? "loss" : "draw";
      leftText = `${chess.sideName(analysis.side)} is ${verdictWord}`;
      const summaryParts = [];
      if (analysis.dtm !== null) summaryParts.push(`DTM ${analysis.dtm}`);
      if (analysis.dtz !== null) summaryParts.push(`DTZ ${analysis.dtz}`);
      if (summaryParts.length) rightText = summaryParts.join(" · ");
      else if (analysis.wdl === 0) rightText = "Draw";
      else if (analysis.cursed) rightText = analysis.wdl > 0 ? "Cursed win" : "Blessed loss";
      else rightText = analysis.wdl > 0 ? "Win (WDL)" : "Loss (WDL)";
    }
    sum.className = `book-summary ${verdictCls}`;
    sum.replaceChildren(el("span", "", leftText), el("span", "", rightText));
    sum.hidden = false;

    const groups = [
      { key: "win", label: "Winning", moves: analysis.winning || [] },
      { key: "draw", label: "Drawn", moves: analysis.drawn || [] },
      { key: "loss", label: "Losing", moves: analysis.losing || [] },
      { key: "unknown", label: "Unknown", moves: analysis.unknown || [] },
    ].filter(g => g.moves.length > 0);

    if (!groups.length) {
      body.replaceChildren(el("div", "book-empty", "No legal moves."));
      return;
    }

    const tbl = el("table", "tb-moves");
    const tbody = el("tbody");
    const arrowColors = { win: "#15781b", draw: "#2458a5", loss: "#a3272b", unknown: "#8a847c" };
    for (const grp of groups) {
      const hdr = el("tr", `tb-group-row ${grp.key}`);
      const th = el("th", "", grp.label);
      th.colSpan = 2;
      hdr.append(th);
      tbody.append(hdr);
      for (const m of grp.moves) {
        const tr = el("tr", "tb-move");
        const tdB = el("td", "tb-badges");
        if (grp.key === "unknown") {
          tdB.append(el("span", "tb-badge unknown", "Unknown"));
        } else {
          if (m.terminal) tdB.append(el("span", `tb-badge ${grp.key}`, m.terminal));
          else if (m.dtm !== null) tdB.append(el("span", `tb-badge ${grp.key}`, `DTM ${m.dtm}`));
          else if (grp.key === "win") tdB.append(el("span", "tb-badge win", m.over150 ? "Cursed win" : "Win"));
          else if (grp.key === "loss") tdB.append(el("span", "tb-badge loss", m.over150 ? "Blessed loss" : "Loss"));
          else tdB.append(el("span", "tb-badge draw", "Draw"));
          if (m.dtz !== null && !m.terminal) tdB.append(el("span", "tb-badge", `DTZ ${m.dtz}`));
          if (m.over150) {
            const warn = el("span", "tb-badge warn", ">150");
            warn.title = "Exceeds 150-ply rule without capture or pawn move";
            tdB.append(warn);
          }
        }
        tr.append(el("td", "tb-san", m.san), tdB);
        tr.addEventListener("mouseenter", () => { bookHoverMark = { from: m.action.from, to: chess.targetSquare(m.action), color: arrowColors[grp.key] }; renderMarks(); });
        tr.addEventListener("mouseleave", () => { bookHoverMark = null; renderMarks(); });
        tr.addEventListener("click", () => { if (humanTurn()) { bookHoverMark = null; makeAction(m.action); } });
        tbody.append(tr);
      }
    }
    tbl.append(tbody);
    body.replaceChildren(tbl);
  } catch (err) {
    sum.hidden = true;
    body.replaceChildren(el("div", "book-empty", `Tablebase error: ${err.message}`));
  }
}

// === NOTATION ===
function renderNotation() {
  const notationCard = document.querySelector(".notation");
  const hiddenForPvP = onlinePlaying();
  if (notationCard) notationCard.hidden = hiddenForPvP;
  if (hiddenForPvP) return;
  const editing = mode === "editor";
  if (editing && notationFormat === "pgn") notationFormat = "fen";
  $("pgn-tab").hidden = editing;
  $("export-states").hidden = editing;
  $("load-notation").hidden = mode === "online" || mode === "spectate";
  const input = $("notation-input");
  const isFen = notationFormat === "fen";
  $("fen-tab").classList.toggle("active", isFen);
  $("pgn-tab").classList.toggle("active", !isFen);
  pressed($("fen-tab"), isFen);
  pressed($("pgn-tab"), !isFen);
  input.classList.toggle("pgn", !isFen);
  $("load-notation").textContent = isFen ? "Load FEN" : "Load PGN";
  $("notation-help").textContent = isFen
    ? "9×10 board ranks 9→0. White UPPERCASE, Black lowercase: K Q S R M B N C P."
    : "Paste MMChess 4.14 PGN to load into the board or analysis tree.";
  if (document.activeElement === input) return;
  if (isFen) {
    input.value = chess.fen(currentPosition());
  } else if (mode === "analysis" && analysisLib) {
    input.value = analysisLib.toBranchedPGN(analysisRoot, chess, currentPgnHeaders());
  } else {
    input.value = chess.pgn(game, currentPgnHeaders());
  }
}

// === EVENT WIRING ===
function bindEvents() {
  $("brand-link").addEventListener("click", (e) => { e.preventDefault(); history.replaceState(null, "", "/"); showView("lobby"); });
  $("nav-lobby").addEventListener("click", () => { history.replaceState(null, "", "/"); showView("lobby"); });
  $("nav-ai").addEventListener("click", () => resumeAiPanel());
  $("nav-analysis").addEventListener("click", () => {
    switchPanel("analysis");
    showView("workspace");
    ensureEngineWorker();
    renderWorkspace();
    triggerAnalysis();
  });
  $("nav-editor").addEventListener("click", () => openEditorMode());
  $("nav-players").addEventListener("click", () => { history.replaceState(null, "", "/?mode=players"); showView("players"); });
  $("theme-toggle").addEventListener("click", () => applyTheme(theme === "dark" ? "light" : "dark"));

  // Lobby
  $("guest-name-input").addEventListener("change", (e) => {
    guestName = e.target.value.trim().slice(0, 18) || "Guest";
    try { localStorage.setItem(STORE.guest, guestName); } catch {}
    wsSend({ type: "set_guest_name", name: guestName });
  });
  $("lobby-login-btn").addEventListener("click", () => openAuthDialog("login"));
  $("lobby-register-btn").addEventListener("click", () => openAuthDialog("register"));
  $("user-card-profile").addEventListener("click", () => currentUser && openPlayerProfile(currentUser.username));
  $("user-card-logout").addEventListener("click", async () => {
    await apiFetch("/api/auth/logout", { method: "POST" }).catch(() => {});
    currentUser = null;
    renderAuthUI();
    reconnectWS();
    toast("Signed out.");
  });
  $("lobby-open-local").addEventListener("click", () => {
    switchPanel("local");
    showView("workspace");
    renderWorkspace();
  });
  $("recent-refresh").addEventListener("click", loadRecentGames);
  $("lb-refresh").addEventListener("click", loadLeaderboard);
  $("lobby-see-all-players").addEventListener("click", () => showView("players"));
  $("profile-back").addEventListener("click", () => { $("leaderboard-section").hidden = false; $("profile-section").hidden = true; history.replaceState(null, "", "/?mode=players"); });
  $("profile-load-more").addEventListener("click", loadMoreProfileGames);

  for (const [tabId, panelId] of [["tab-quick", "panel-quick"], ["tab-seeks", "panel-seeks"], ["tab-ongoing", "panel-ongoing"]]) {
    $(tabId).addEventListener("click", () => {
      for (const [t, p] of [["tab-quick", "panel-quick"], ["tab-seeks", "panel-seeks"], ["tab-ongoing", "panel-ongoing"]]) {
        const on = t === tabId;
        $(t).classList.toggle("active", on);
        $(t).setAttribute("aria-selected", String(on));
        $(p).hidden = !on;
      }
    });
  }

  $("qp-casual").addEventListener("click", () => { qpRated = false; pressed($("qp-casual"), true); pressed($("qp-rated"), false); });
  $("qp-rated").addEventListener("click", () => {
    if (!currentUser) { openAuthDialog("login"); return; }
    qpRated = true; pressed($("qp-casual"), false); pressed($("qp-rated"), true);
  });
  document.querySelectorAll(".pool-tile[data-base]").forEach(btn => {
    btn.addEventListener("click", () => {
      if (qpRated && !currentUser) { openAuthDialog("login"); return; }
      wsSend({ type: "seek_create", baseSec: Number(btn.dataset.base), incSec: Number(btn.dataset.inc), rated: qpRated, color: "random", guestName });
    });
  });
  $("qp-custom").addEventListener("click", () => openCreateDialog("seek"));
  $("qp-cancel").addEventListener("click", () => wsSend({ type: "seek_cancel", seekId: mySeekId }));

  $("btn-create-game").addEventListener("click", () => openCreateDialog("seek"));
  $("btn-play-friend").addEventListener("click", () => openCreateDialog("invite"));
  $("btn-play-ai").addEventListener("click", () => resumeAiPanel());
  $("btn-open-analysis").addEventListener("click", () => {
    switchPanel("analysis");
    showView("workspace");
    ensureEngineWorker();
    renderWorkspace();
    triggerAnalysis();
  });
  $("btn-open-editor").addEventListener("click", () => openEditorMode());

  // Auth dialog
  $("auth-tab-login").addEventListener("click", () => openAuthDialog("login"));
  $("auth-tab-register").addEventListener("click", () => openAuthDialog("register"));
  $("auth-form").addEventListener("submit", async (e) => {
    e.preventDefault();
    const errEl = $("auth-error");
    errEl.hidden = true;
    try {
      const endpoint = authTab === "register" ? "/api/auth/register" : "/api/auth/login";
      const data = await apiFetch(endpoint, {
        method: "POST",
        body: JSON.stringify({ username: $("auth-username").value.trim(), password: $("auth-password").value }),
      });
      currentUser = data.user;
      $("auth-dialog").close();
      $("auth-password").value = "";
      renderAuthUI();
      reconnectWS();
      toast(authTab === "register" ? `Welcome, ${currentUser.username}!` : `Signed in as ${currentUser.username}`);
    } catch (err) {
      errEl.textContent = err.message;
      errEl.hidden = false;
    }
  });

  // Create game / Invite dialog
  let createMode = "seek";
  function openCreateDialog(target) {
    createMode = target;
    $("cg-error").hidden = true;
    $("create-game-title").textContent = target === "invite" ? "Play with a friend" : "Create a game";
    $("cg-submit-btn").textContent = target === "invite" ? "Create invite link" : "Post to lobby";
    cgRated = Boolean(currentUser && qpRated);
    pressed($("cg-casual"), !cgRated);
    pressed($("cg-rated"), cgRated);
    $("create-game-dialog").showModal();
  }
  $("cg-casual").addEventListener("click", () => { cgRated = false; pressed($("cg-casual"), true); pressed($("cg-rated"), false); });
  $("cg-rated").addEventListener("click", () => {
    if (!currentUser) { $("cg-error").textContent = "Sign in to play rated games."; $("cg-error").hidden = false; return; }
    cgRated = true; pressed($("cg-casual"), false); pressed($("cg-rated"), true);
  });
  document.querySelectorAll(".cg-color").forEach(btn => {
    btn.addEventListener("click", () => {
      cgColor = btn.dataset.color;
      document.querySelectorAll(".cg-color").forEach(b => pressed(b, b === btn));
    });
  });
  $("create-game-form").addEventListener("submit", (e) => {
    e.preventDefault();
    const baseSec = Math.max(60, Math.min(3600, Math.round(Number($("cg-min").value || 5) * 60)));
    const incSec = Math.max(0, Math.min(60, Math.round(Number($("cg-inc").value || 0))));
    wsSend({ type: createMode === "invite" ? "invite_create" : "seek_create", baseSec, incSec, rated: cgRated, color: cgColor, guestName });
    $("create-game-dialog").close();
  });
  $("invite-copy-btn").addEventListener("click", () => {
    navigator.clipboard?.writeText($("invite-url-input").value).then(() => toast("Invite link copied!")).catch(() => {});
  });
  $("invite-close-btn").addEventListener("click", () => $("invite-dialog").close());
  $("invite-cancel-btn").addEventListener("click", () => { wsSend({ type: "invite_cancel", code: myInviteCode }); $("invite-dialog").close(); });

  document.querySelectorAll("[data-close-dialog]").forEach(btn => {
    btn.addEventListener("click", () => $(btn.dataset.closeDialog)?.close());
  });

  // Game controls
  $("new-game").addEventListener("click", () => {
    if (mode === "ai") startNewAiGame();
    else openLocalMode();
  });
  $("ai-start-btn").addEventListener("click", () => startNewAiGame());
  $("analyze-game").addEventListener("click", () => { if (!onlinePlaying()) openAnalysisFromCurrent(null, { keepFlip: flipped }); });
  $("abort-btn").addEventListener("click", () => onlineGame && wsSend({ type: "game_abort", gameId: onlineGame.id }));
  $("rematch-btn").addEventListener("click", () => onlineGame && wsSend({ type: "game_rematch", gameId: onlineGame.id }));
  $("draw").addEventListener("click", () => {
    if (mode === "online" && onlineGame) {
      wsSend({ type: "game_offer_draw", gameId: onlineGame.id });
      toast("Draw offer sent.");
    } else if (mode === "local") {
      game = chess.agreeDraw(game);
      cursor = game.length - 1;
      playSound("gameover");
      renderWorkspace();
    }
  });
  $("draw-accept-btn").addEventListener("click", () => onlineGame && wsSend({ type: "game_accept_draw", gameId: onlineGame.id }));
  $("draw-decline-btn").addEventListener("click", () => onlineGame && wsSend({ type: "game_decline_draw", gameId: onlineGame.id }));
  $("resign").addEventListener("click", () => $("resign-dialog").showModal());
  $("resign-dialog").addEventListener("close", () => {
    if ($("resign-dialog").returnValue !== "resign") return;
    if (mode === "online" && onlineGame) wsSend({ type: "game_resign", gameId: onlineGame.id });
    else if (mode === "ai") { game = chess.resign(game, chess.opposite(aiSide)); cursor = game.length - 1; playSound("gameover"); renderWorkspace(); }
    else if (mode === "local") { game = chess.resign(game); cursor = game.length - 1; playSound("gameover"); renderWorkspace(); }
  });

  document.querySelectorAll("[data-step]").forEach(btn => {
    btn.addEventListener("click", () => {
      const s = btn.dataset.step;
      let transition = null;
      if (s === "first") cursor = 0;
      else if (s === "prev" && cursor > 0) {
        const prevAct = game[cursor]?.action;
        cursor--;
        if (prevAct) transition = { action: prevAct, reverse: true };
      } else if (s === "next" && cursor < game.length - 1) {
        cursor++;
        const nextAct = game[cursor]?.action;
        if (nextAct) transition = { action: nextAct };
      } else if (s === "last") cursor = game.length - 1;
      selection = null;
      renderWorkspace(transition);
      if (mode === "ai" && isAiTurn()) maybeTriggerAiMove();
    });
  });

  document.querySelectorAll(".flip").forEach(b => b.addEventListener("click", () => { flipped = !flipped; renderWorkspace(); }));
  for (const id of ["sound-toggle", "analysis-sound-toggle"]) {
    $(id).addEventListener("click", () => {
      soundEnabled = !soundEnabled;
      try { localStorage.setItem(STORE.sound, soundEnabled ? "on" : "off"); } catch {}
      renderSoundToggles();
    });
  }
  for (const id of ["book-toggle", "analysis-book-toggle"]) {
    $(id).addEventListener("click", () => {
      if (onlinePlaying()) { toast("Tablebase book is disabled during active online games."); return; }
      bookOpen = !bookOpen;
      renderBook();
    });
  }
  $("book-close").addEventListener("click", () => { bookOpen = false; renderBook(); });
  $("book-folder").addEventListener("click", () => $("tb-folder-input").click());
  $("tb-folder-input").addEventListener("change", (ev) => {
    const files = ev.target.files;
    if (!files?.length || !tb) return;
    const src = new tb.FileMapSource(files);
    if (src.fileCount > 0) {
      tbReader = new tb.TablebaseReader(src);
      tbLocalOverride = true;
      tbProbeCache.clear();
      tbStatusMsg = "";
    }
    else tbStatusMsg = "No .mmtb files found in that folder.";
    ev.target.value = "";
    renderBook();
  });

  // Editor controls
  $("editor-side-w").addEventListener("click", () => { editor.side = "w"; renderEditorPanel(); renderNotation(); pushEditorSnapshot(); });
  $("editor-side-b").addEventListener("click", () => { editor.side = "b"; renderEditorPanel(); renderNotation(); pushEditorSnapshot(); });
  $("reset-editor").addEventListener("click", () => { editor = chess.startPosition(); renderBoard(); renderNotation(); pushEditorSnapshot(); });
  $("clear-editor").addEventListener("click", () => { editor = chess.emptyPosition(editor.side); renderBoard(); renderNotation(); pushEditorSnapshot(); });
  $("royals-editor").addEventListener("click", () => { editor = chess.parseFEN(ROYALS_FEN); renderBoard(); renderNotation(); pushEditorSnapshot(); });
  $("editor-undo").addEventListener("click", () => { if (editorHistoryIndex > 0) { editorHistoryIndex--; editor = chess.parseFEN(editorHistory[editorHistoryIndex]); renderBoard(); renderEditorPanel(); renderNotation(); } });
  $("editor-redo").addEventListener("click", () => { if (editorHistoryIndex < editorHistory.length - 1) { editorHistoryIndex++; editor = chess.parseFEN(editorHistory[editorHistoryIndex]); renderBoard(); renderEditorPanel(); renderNotation(); } });
  $("play-position").addEventListener("click", () => { if (validateEditor()) openLocalMode(chess.fen(editor)); });
  $("play-ai-position").addEventListener("click", () => { if (validateEditor()) startNewAiGame(chess.fen(editor)); });
  $("analyze-position").addEventListener("click", () => { if (validateEditor()) openAnalysisFromCurrent(editor, { keepFlip: flipped }); });

  // Analysis controls
  $("analysis-annotate").addEventListener("click", startBulkAnnotate);
  $("reset-analysis").addEventListener("click", () => openAnalysisFromCurrent(chess.startPosition(), { resetFlip: true }));
  $("analysis-engine-toggle").addEventListener("click", () => {
    analysisEnabled = !analysisEnabled;
    if (!analysisEnabled) { stopBulkAnnotate(); stopEngineSearch(); }
    renderEnginePanel();
    renderMarks();
    if (analysisEnabled) triggerAnalysis();
  });
  $("analysis-multipv").addEventListener("change", (e) => { analysisMultiPv = Number(e.target.value) || 3; triggerAnalysis(true); });
  $("analysis-speed").addEventListener("change", (e) => { analysisMovetime = Number(e.target.value) || 8000; triggerAnalysis(true); });
  $("analysis-threads").addEventListener("change", (e) => {
    analysisThreads = Number(e.target.value) || 1;
    try { localStorage.setItem(STORE.threads, String(analysisThreads)); } catch {}
    if (engineWorker && engineReady) engineWorker.postMessage({ type: "setOptions", threads: analysisThreads, hashMb: 32 });
    triggerAnalysis(true);
  });
  $("analysis-arrows-toggle").addEventListener("click", () => { analysisShowArrows = !analysisShowArrows; pressed($("analysis-arrows-toggle"), analysisShowArrows); renderMarks(); });
  $("analysis-rerun").addEventListener("click", () => triggerAnalysis(true));
  $("analysis-deeper").addEventListener("click", () => {
    if (analysisDeepening) { stopEngineSearch(); renderEnginePanel(); }
    else triggerAnalysis(true, { deeper: true });
  });
  $("analysis-promote").addEventListener("click", () => { if (analysisLib?.promoteToMainline(analysisNode)) { renderAnalysisTree(); renderNotation(); } });
  $("analysis-delete").addEventListener("click", () => {
    if (analysisNode.parent && analysisLib) {
      stopBulkAnnotate();
      const next = analysisLib.deleteFromHere(analysisNode);
      if (next) {
        analysisNode = next;
        selection = null;
        analysisHoverArrow = null;
        renderWorkspace();
        triggerAnalysis();
      }
    }
  });
  document.querySelectorAll("[data-astep]").forEach(btn => {
    btn.addEventListener("click", () => {
      const s = btn.dataset.astep;
      let transition = null;
      if (s === "first") analysisNode = analysisRoot;
      else if (s === "prev" && analysisNode.parent) {
        const prevAct = analysisNode.action;
        analysisNode = analysisNode.parent;
        if (prevAct) transition = { action: prevAct, reverse: true };
      } else if (s === "next" && analysisNode.children[0]) {
        analysisNode = analysisNode.children[0];
        if (analysisNode.action) transition = { action: analysisNode.action };
      } else if (s === "last") { while (analysisNode.children[0]) analysisNode = analysisNode.children[0]; }
      selection = null;
      renderWorkspace(transition);
      triggerAnalysis();
    });
  });

  // Tree context menu
  document.addEventListener("click", () => { $("tree-menu").hidden = true; });
  $("tree-menu").addEventListener("click", (e) => {
    const nagBtn = e.target.closest("[data-tree-nag]");
    if (nagBtn && treeMenuNode) {
      e.stopPropagation();
      const val = nagBtn.dataset.treeNag;
      treeMenuNode.userNag = val === "" ? (treeMenuNode.userNag === "" ? null : "") : val;
      $("tree-menu").hidden = true;
      renderWorkspace();
      return;
    }
    const cmd = e.target.closest("[data-tree-cmd]")?.dataset.treeCmd;
    if (!cmd || !treeMenuNode || !analysisLib) return;
    if (cmd === "promote-main") analysisLib.promoteToMainline(treeMenuNode);
    else if (cmd === "promote-one") analysisLib.promoteOneLevel(treeMenuNode);
    else if (cmd === "delete") {
      stopBulkAnnotate();
      const next = analysisLib.deleteFromHere(treeMenuNode);
      if (next) analysisNode = next;
      selection = null;
      analysisHoverArrow = null;
    } else if (cmd === "copy-fen") {
      navigator.clipboard?.writeText(chess.fen(treeMenuNode.position)).then(() => toast("FEN copied")).catch(() => {});
    }
    $("tree-menu").hidden = true;
    renderWorkspace();
    triggerAnalysis();
  });

  // Notation
  $("fen-tab").addEventListener("click", () => { notationFormat = "fen"; renderNotation(); });
  $("pgn-tab").addEventListener("click", () => { notationFormat = "pgn"; renderNotation(); });
  $("copy-notation").addEventListener("click", () => {
    const input = $("notation-input");
    const val = input.value;
    const fallback = () => {
      try {
        input.select();
        input.setSelectionRange(0, val.length);
        const ok = document.execCommand("copy");
        toast(ok ? "Copied!" : "Copy failed — select text and copy manually.", !ok);
      } catch {
        toast("Copy failed — select text and copy manually.", true);
      }
    };
    if (navigator.clipboard?.writeText) {
      navigator.clipboard.writeText(val).then(() => toast("Copied!")).catch(fallback);
    } else {
      fallback();
    }
  });
  $("load-notation").addEventListener("click", () => {
    const msg = $("notation-message");
    msg.hidden = true;
    try {
      if (mode === "online" || mode === "spectate") return;
      const raw = $("notation-input").value.trim();
      if (notationFormat === "fen") {
        const pos = chess.parseFEN(raw);
        if (mode === "editor") {
          editor = pos;
          pushEditorSnapshot();
          renderBoard();
        } else if (mode === "analysis") {
          openAnalysisFromCurrent(pos);
        } else if (mode === "ai") {
          stopEngineSearch();
          game = chess.startGame(pos);
          cursor = 0;
          selection = null;
          marks.clear();
          panelStore.ai.initialized = true;
          saveCurrentPanel();
          renderWorkspace();
          maybeTriggerAiMove();
        } else {
          game = chess.startGame(pos);
          cursor = 0;
          selection = null;
          marks.clear();
          saveCurrentPanel();
          renderWorkspace();
        }
      } else {
        const entries = chess.parsePGN(raw);
        if (mode === "analysis" && analysisLib) {
          stopBulkAnnotate();
          stopEngineSearch();
          const built = analysisLib.treeFromEntries(entries, chess);
          analysisRoot = built.root;
          analysisNode = built.nodes.at(-1) || built.root;
          analysisHeaders = {};
          analysisLines = [];
          analysisLinesNode = null;
          analysisHoverArrow = null;
          bookHoverMark = null;
          treeMenuNode = null;
          analysisDepth = 0;
          analysisNodes = 0;
          selection = null;
          marks.clear();
          saveCurrentPanel();
          renderWorkspace();
          triggerAnalysis();
        } else if (mode === "ai") {
          stopEngineSearch();
          game = entries;
          cursor = game.length - 1;
          selection = null;
          marks.clear();
          panelStore.ai.initialized = true;
          saveCurrentPanel();
          renderWorkspace();
          maybeTriggerAiMove();
        } else {
          game = entries;
          cursor = game.length - 1;
          selection = null;
          marks.clear();
          saveCurrentPanel();
          renderWorkspace();
        }
      }
    } catch (err) {
      msg.textContent = err.message;
      msg.className = "message error";
      msg.hidden = false;
    }
  });
  $("export-states").addEventListener("click", () => {
    const isAnalysis = mode === "analysis" && analysisLib;
    const pgn = isAnalysis
      ? analysisLib.toBranchedPGN(analysisRoot, chess, { ...currentPgnHeaders(), annotateFEN: true })
      : chess.pgn(game, { ...currentPgnHeaders(), annotateFEN: true });
    const blob = new Blob([pgn], { type: "text/plain;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const a = el("a");
    a.href = url;
    a.download = isAnalysis ? "mmchess-analysis.pgn" : "mmchess-game.pgn";
    document.body.append(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    toast("PGN exported.");
  });

  // Keyboard shortcuts
  document.addEventListener("keydown", (e) => {
    if (e.target.matches("input, textarea, select")) return;
    if (view !== "workspace") return;
    if (e.key === "ArrowLeft") {
      if (mode === "analysis" && analysisNode.parent) {
        const prevAct = analysisNode.action;
        analysisNode = analysisNode.parent;
        renderWorkspace(prevAct ? { action: prevAct, reverse: true } : null);
        triggerAnalysis();
      } else if (cursor > 0) {
        const prevAct = game[cursor]?.action;
        cursor--;
        selection = null;
        renderWorkspace(prevAct ? { action: prevAct, reverse: true } : null);
      }
    } else if (e.key === "ArrowRight") {
      if (mode === "analysis" && analysisNode.children[0]) {
        analysisNode = analysisNode.children[0];
        renderWorkspace(analysisNode.action ? { action: analysisNode.action } : null);
        triggerAnalysis();
      } else if (cursor < game.length - 1) {
        cursor++;
        const nextAct = game[cursor]?.action;
        selection = null;
        renderWorkspace(nextAct ? { action: nextAct } : null);
        if (mode === "ai" && isAiTurn()) maybeTriggerAiMove();
      }
    } else if (e.key.toLowerCase() === "f") {
      flipped = !flipped; renderWorkspace();
    } else if (e.key.toLowerCase() === "b" && !onlinePlaying() && mode !== "editor") {
      bookOpen = !bookOpen; renderBook();
    }
  });

  $("resume-game-btn").addEventListener("click", () => resumeActiveOnlineGame());
  window.addEventListener("beforeunload", (e) => {
    if (onlineGame?.status === "playing" && onlineLocalSide) {
      e.preventDefault();
      e.returnValue = "";
    }
  });
}

function safeParseFen(raw) {
  if (!raw) return chess.startPosition();
  try {
    return chess.parseFEN(raw);
  } catch (err) {
    toast(err?.message || "Invalid FEN in URL.", true);
    return chess.startPosition();
  }
}

// === BOOT ===
async function boot() {
  applyTheme(theme);
  loadSounds();
  createBoard();
  bindEvents();
  if ($("analysis-threads") && [...$("analysis-threads").options].some(o => Number(o.value) === analysisThreads)) {
    $("analysis-threads").value = String(analysisThreads);
  }
  await refreshMe();
  connectWS();

  const q = new URLSearchParams(location.search);
  const fenParam = q.get("fen");
  if (q.get("game")) {
    joinGameById(q.get("game"));
  } else if (q.get("player")) {
    openPlayerProfile(q.get("player"));
  } else if (q.get("mode") === "analysis") {
    openAnalysisFromCurrent(safeParseFen(fenParam));
  } else if (q.get("mode") === "ai") {
    startNewAiGame(fenParam ? chess.fen(safeParseFen(fenParam)) : null);
  } else if (q.get("mode") === "editor") {
    openEditorMode(safeParseFen(fenParam));
  } else if (q.get("mode") === "players") {
    showView("players");
  } else {
    showView("lobby");
  }
}

boot();
