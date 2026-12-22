"use strict";

const crypto = require("crypto");
const fs = require("fs");
const http = require("http");
const path = require("path");
const { URL } = require("url");
const { WebSocketServer, WebSocket } = require("ws");
const { createDB, SESSION_TTL_MS } = require("./db");

// Reuse authoritative MMChess 4.14 rules module directly
const RULES_PATH = process.env.RULES_PATH || path.join(__dirname, "..", "public", "rules.js");
const TB_PATH = process.env.TB_PATH || path.join(__dirname, "..", "public", "tablebase.js");
const TB_DIR = process.env.TB_DIR || path.join(__dirname, "..", "public", "tablebases");
const chess = require(RULES_PATH);
const tb = require(TB_PATH);

class NodeFsTbSource {
  constructor(dir) {
    this.dir = dir;
    this.files = new Set();
    try {
      for (const name of fs.readdirSync(dir)) {
        if (name.endsWith(".mmtb") || name.endsWith(".mmdtz") || name.endsWith(".mmw5")) {
          this.files.add(name);
        }
      }
    } catch {}
  }
  hasFile(name) { return this.files.has(name); }
  async readRange(name, start, end) {
    const len = Math.max(0, end - start);
    const buf = Buffer.allocUnsafe(len);
    const fh = await fs.promises.open(path.join(this.dir, name), "r");
    try {
      const { bytesRead } = await fh.read(buf, 0, len, start);
      return new Uint8Array(buf.buffer, buf.byteOffset, bytesRead);
    } finally {
      await fh.close();
    }
  }
}

const serverTbSource = new NodeFsTbSource(TB_DIR);
const serverTbReader = serverTbSource.files.size > 0 ? new tb.TablebaseReader(serverTbSource, 128) : null;

async function probeServerTablebase(fen, pvPlies = 0) {
  const pos = chess.parseFEN(fen);
  let pc = 0;
  for (const p of pos.board) if (p) pc++;
  if (pc > 6) return { supported: false, reason: "too-many-pieces", pieceCount: pc };
  const res = await serverTbReader.analyzePosition(pos, chess);
  if (pvPlies > 0 && res?.supported && !res.partial) {
    const best0 = res.winning?.[0] || res.drawn?.[0] || res.losing?.[0];
    if (best0?.action) {
      const pv = [actionCoord(best0.action)];
      let entries;
      try {
        entries = chess.play(chess.startGame(pos), best0.action);
      } catch {
        entries = null;
      }
      const maxSteps = Math.min(8, pvPlies);
      if (entries) {
        for (let i = 1; i < maxSteps; i++) {
          const cur = entries.at(-1);
          if (cur.status.result !== "*") break;
          let cpc = 0;
          for (const p of cur.position.board) if (p) cpc++;
          if (cpc > 4) break;
          const nextTb = await serverTbReader.analyzePosition(cur.position, chess);
          if (!nextTb?.supported || nextTb.partial) break;
          const best = nextTb.winning?.[0] || nextTb.drawn?.[0] || nextTb.losing?.[0];
          if (!best?.action) break;
          pv.push(actionCoord(best.action));
          entries = chess.play(entries, best.action);
        }
      }
      res.pv = pv;
    }
  }
  return res;
}

const PORT = Number(process.env.PORT || 3414);
const HOST = process.env.HOST || "127.0.0.1";
const DB_PATH = process.env.DB_PATH || path.join(__dirname, "..", "data", "mmchess.db");
const COOKIE_NAME = "mmchess_session";
const INVITE_TTL_MS = 2 * 60 * 60 * 1000;
const FIRST_MOVE_ABORT_MS = 30 * 1000;

const store = createDB(DB_PATH);

// In-memory live state
const clients = new Set(); // Set<Client>
const seeks = new Map();   // seekId -> Seek
const invites = new Map(); // code -> Invite
const liveGames = new Map(); // gameId -> LiveGame
const authHits = new Map(); // ip -> number[]

function genId(bytes = 6) {
  return crypto.randomBytes(bytes).toString("base64url");
}

function genInviteCode() {
  const chars = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  const buf = crypto.randomBytes(8);
  let out = "";
  for (let i = 0; i < 8; i++) out += chars[buf[i] % chars.length];
  return out;
}

function parseCookies(cookieHeader) {
  const out = Object.create(null);
  if (!cookieHeader) return out;
  for (const part of cookieHeader.split(";")) {
    const idx = part.indexOf("=");
    if (idx <= 0) continue;
    const k = part.slice(0, idx).trim();
    const v = part.slice(idx + 1).trim();
    try {
      out[k] = decodeURIComponent(v);
    } catch {
      out[k] = v;
    }
  }
  return out;
}

function sanitizeGuestName(raw) {
  const clean = String(raw || "").trim().replace(/[^A-Za-z0-9 _-]/g, "").slice(0, 18).trim();
  return clean || "Guest";
}

function sanitizeTimeControl(baseSecRaw, incSecRaw) {
  const baseSec = Math.max(60, Math.min(3600, Math.round(Number(baseSecRaw) || 300)));
  const incSec = Math.max(0, Math.min(60, Math.round(Number(incSecRaw) || 0)));
  return { baseSec, incSec, baseMs: baseSec * 1000, incMs: incSec * 1000 };
}

function actionCoord(action) {
  let s = chess.squareName(action.from) + chess.squareName(action.to);
  if (action.lunge) s += "*";
  if (action.promote) s += `:${action.promote}`;
  return s;
}

function findActionByCoord(position, text) {
  const legals = chess.legalActions(position);
  for (const a of legals) {
    if (actionCoord(a) === text) return a;
  }
  return null;
}

function computeDisplayClocks(g, now = Date.now()) {
  let whiteMs = g.whiteMs;
  let blackMs = g.blackMs;
  if (g.status === "playing" && g.lastMoveAt && g.moves.length >= 2) {
    const elapsed = Math.max(0, now - g.lastMoveAt);
    const turn = g.entries.at(-1).position.side;
    if (turn === "w") whiteMs = Math.max(0, whiteMs - elapsed);
    else blackMs = Math.max(0, blackMs - elapsed);
  }
  return { whiteMs, blackMs };
}

function hydrateGameFromRow(row) {
  const pos = row.initial_fen ? chess.parseFEN(row.initial_fen) : chess.startPosition();
  let entries = chess.startGame(pos);
  let moves = [];
  try {
    moves = JSON.parse(row.moves_json || "[]");
  } catch {
    moves = [];
  }
  const applied = [];
  for (const mv of moves) {
    const act = findActionByCoord(entries.at(-1).position, mv);
    if (!act) break;
    entries = chess.play(entries, act);
    applied.push(mv);
  }
  return {
    id: row.id,
    createdAt: row.created_at,
    startedAt: row.started_at,
    initialFen: row.initial_fen,
    rated: Boolean(row.rated),
    tcBaseMs: row.tc_base_ms,
    tcIncMs: row.tc_inc_ms,
    whiteUserId: row.white_user_id,
    blackUserId: row.black_user_id,
    whiteName: row.white_name,
    blackName: row.black_name,
    whiteRating: row.white_rating,
    blackRating: row.black_rating,
    whiteDelta: row.white_delta,
    blackDelta: row.black_delta,
    whiteToken: null,
    blackToken: null,
    status: row.status,
    result: row.result,
    reason: row.reason,
    moves: applied,
    entries,
    whiteMs: row.white_ms,
    blackMs: row.black_ms,
    lastMoveAt: row.last_move_at,
    drawOfferBy: null, // 'w' | 'b' | null
    rematchBy: null,   // 'w' | 'b' | null
    rematchGameId: null,
    watchers: new Set(),
  };
}

// Re-hydrate any unfinished games on restart
for (const row of store.listActiveGamesRaw()) {
  try {
    liveGames.set(row.id, hydrateGameFromRow(row));
  } catch (err) {
    console.error("Failed to hydrate game", row.id, err.message);
  }
}

function gameSnapshot(g, viewerSide = null) {
  const now = Date.now();
  const clocks = computeDisplayClocks(g, now);
  const cur = g.entries.at(-1);
  let abortMs = null;
  if (g.status === "playing" && g.moves.length < 2) {
    const ref = g.moves.length === 0 ? g.createdAt : (g.lastMoveAt || g.createdAt);
    abortMs = Math.max(0, FIRST_MOVE_ABORT_MS - Math.max(0, now - ref));
  }
  return {
    id: g.id,
    createdAt: g.createdAt,
    startedAt: g.startedAt,
    initialFen: g.initialFen,
    rated: g.rated,
    tcBaseMs: g.tcBaseMs,
    tcIncMs: g.tcIncMs,
    white: {
      userId: g.whiteUserId,
      name: g.whiteName,
      rating: g.whiteRating,
      delta: g.whiteDelta,
    },
    black: {
      userId: g.blackUserId,
      name: g.blackName,
      rating: g.blackRating,
      delta: g.blackDelta,
    },
    status: g.status,
    result: g.result,
    reason: g.reason,
    moves: g.moves,
    turn: cur.position.side,
    ply: g.moves.length,
    whiteMs: Math.round(clocks.whiteMs),
    blackMs: Math.round(clocks.blackMs),
    abortMs: abortMs != null ? Math.round(abortMs) : null,
    serverNow: now,
    drawOfferBy: g.drawOfferBy,
    rematchBy: g.rematchBy,
    rematchGameId: g.rematchGameId,
    spectators: countSpectators(g),
    yourSide: viewerSide,
  };
}

function countSpectators(g) {
  let n = 0;
  for (const c of g.watchers) {
    if (!c.gameSides.get(g.id)) n++;
  }
  return n;
}

function seatForClient(g, client) {
  if (client.user) {
    if (g.whiteUserId && g.whiteUserId === client.user.id) return "w";
    if (g.blackUserId && g.blackUserId === client.user.id) return "b";
  }
  const stored = client.seatTokens.get(g.id);
  if (stored) {
    if (g.whiteToken && stored === g.whiteToken) return "w";
    if (g.blackToken && stored === g.blackToken) return "b";
  }
  return null;
}

function sendJsonWs(ws, obj) {
  if (ws.readyState === WebSocket.OPEN) {
    ws.send(JSON.stringify(obj));
  }
}

function buildLobbyState() {
  const seekList = [];
  for (const s of seeks.values()) {
    seekList.push({
      id: s.id,
      creatorName: s.name,
      creatorRating: s.rating,
      creatorUserId: s.userId,
      rated: s.rated,
      baseSec: s.baseSec,
      incSec: s.incSec,
      color: s.color,
      createdAt: s.createdAt,
    });
  }
  seekList.sort((a, b) => b.createdAt - a.createdAt);

  const ongoing = [];
  for (const g of liveGames.values()) {
    if (g.status !== "playing") continue;
    ongoing.push({
      id: g.id,
      whiteName: g.whiteName,
      whiteRating: g.whiteRating,
      blackName: g.blackName,
      blackRating: g.blackRating,
      rated: g.rated,
      tcBaseMs: g.tcBaseMs,
      tcIncMs: g.tcIncMs,
      ply: g.moves.length,
      spectators: countSpectators(g),
      createdAt: g.createdAt,
    });
  }
  ongoing.sort((a, b) => b.createdAt - a.createdAt);

  const counts = store.counts();
  return {
    type: "lobby_state",
    onlineCount: clients.size,
    seeks: seekList,
    ongoing: ongoing.slice(0, 30),
    stats: counts,
  };
}

function findActiveGamesForUser(userId) {
  const active = [];
  for (const g of liveGames.values()) {
    if (g.status !== "playing") continue;
    if (g.whiteUserId !== userId && g.blackUserId !== userId) continue;
    const side = g.whiteUserId === userId ? "w" : "b";
    active.push({
      id: g.id,
      side,
      opponent: side === "w" ? g.blackName : g.whiteName,
      tcBaseMs: g.tcBaseMs,
      tcIncMs: g.tcIncMs,
      rated: g.rated,
      yourTurn: g.entries.at(-1).position.side === side,
      createdAt: g.createdAt,
    });
  }
  active.sort((a, b) => b.createdAt - a.createdAt);
  return active.map(({ createdAt, ...rest }) => rest);
}

function broadcastLobby() {
  const msg = JSON.stringify(buildLobbyState());
  for (const c of clients) {
    if (c.ws.readyState === WebSocket.OPEN) c.ws.send(msg);
  }
}

function broadcastGame(g, extra = null) {
  for (const c of g.watchers) {
    if (c.ws.readyState !== WebSocket.OPEN) continue;
    const side = seatForClient(g, c);
    sendJsonWs(c.ws, {
      type: "game_state",
      game: gameSnapshot(g, side),
      ...(extra || {}),
    });
  }
}

function createNewGame({ p1, p2, colorPref, tc, rated, initialFen }) {
  let white = p1;
  let black = p2;
  if (colorPref === "b") {
    white = p2;
    black = p1;
  } else if (colorPref !== "w") {
    if (crypto.randomInt(2) === 1) {
      white = p2;
      black = p1;
    }
  }

  const fen = initialFen || chess.startFEN;
  let pos;
  try {
    pos = chess.parseFEN(fen);
  } catch {
    pos = chess.startPosition();
  }
  const cleanFen = chess.fen(pos);
  const id = genId(6);
  const now = Date.now();
  const whiteToken = genId(12);
  const blackToken = genId(12);
  const isRated = Boolean(rated && white.userId && black.userId && white.userId !== black.userId);

  store.insertGame({
    id,
    created_at: now,
    started_at: now,
    initial_fen: cleanFen,
    rated: isRated ? 1 : 0,
    tc_base_ms: tc.baseMs,
    tc_inc_ms: tc.incMs,
    white_user_id: white.userId || null,
    black_user_id: black.userId || null,
    white_name: white.name,
    black_name: black.name,
    white_rating: white.userId ? white.rating : null,
    black_rating: black.userId ? black.rating : null,
    status: "playing",
    result: "*",
    reason: "",
    moves_json: "[]",
    white_ms: tc.baseMs,
    black_ms: tc.baseMs,
    last_move_at: null,
  });

  const g = {
    id,
    createdAt: now,
    startedAt: now,
    initialFen: cleanFen,
    rated: isRated,
    tcBaseMs: tc.baseMs,
    tcIncMs: tc.incMs,
    whiteUserId: white.userId || null,
    blackUserId: black.userId || null,
    whiteName: white.name,
    blackName: black.name,
    whiteRating: white.userId ? white.rating : null,
    blackRating: black.userId ? black.rating : null,
    whiteDelta: null,
    blackDelta: null,
    whiteToken,
    blackToken,
    status: "playing",
    result: "*",
    reason: "",
    moves: [],
    entries: chess.startGame(pos),
    whiteMs: tc.baseMs,
    blackMs: tc.baseMs,
    lastMoveAt: null,
    drawOfferBy: null,
    rematchBy: null,
    rematchGameId: null,
    watchers: new Set(),
  };
  liveGames.set(id, g);

  if (white.client) {
    white.client.seatTokens.set(id, whiteToken);
    white.client.gameSides.set(id, "w");
    g.watchers.add(white.client);
    sendJsonWs(white.client.ws, {
      type: "game_matched",
      gameId: id,
      side: "w",
      seatToken: whiteToken,
      game: gameSnapshot(g, "w"),
    });
  }
  if (black.client) {
    black.client.seatTokens.set(id, blackToken);
    black.client.gameSides.set(id, "b");
    g.watchers.add(black.client);
    sendJsonWs(black.client.ws, {
      type: "game_matched",
      gameId: id,
      side: "b",
      seatToken: blackToken,
      game: gameSnapshot(g, "b"),
    });
  }

  broadcastLobby();
  return g;
}

function finalizeGame(g, status, result, reason, whiteMs, blackMs) {
  if (g.status !== "playing") return;
  const now = Date.now();
  const tx = store.finishGame({
    id: g.id,
    status,
    result,
    reason,
    endedAt: now,
    whiteMs,
    blackMs,
    movesJson: JSON.stringify(g.moves),
    rated: g.rated,
    whiteUserId: g.whiteUserId,
    blackUserId: g.blackUserId,
  });
  if (!tx.updated) return;

  g.status = status;
  g.result = result;
  g.reason = reason;
  g.whiteMs = Math.max(0, Math.round(whiteMs));
  g.blackMs = Math.max(0, Math.round(blackMs));
  g.whiteDelta = tx.whiteDelta;
  g.blackDelta = tx.blackDelta;
  g.drawOfferBy = null;
  g.lastMoveAt = null;

  // Refresh in-memory user ratings for connected players
  for (const c of g.watchers) {
    if (c.user && (c.user.id === g.whiteUserId || c.user.id === g.blackUserId)) {
      const fresh = store.getUserById(c.user.id);
      if (fresh) {
        c.user = fresh;
        sendJsonWs(c.ws, { type: "auth_update", user: fresh });
      }
    }
  }

  broadcastGame(g);
  broadcastLobby();

  // Keep finished game in memory briefly for rematch / spectators
  setTimeout(() => {
    const cur = liveGames.get(g.id);
    if (cur && cur.status !== "playing" && cur.watchers.size === 0) {
      liveGames.delete(g.id);
    }
  }, 15 * 60 * 1000).unref();
}

function playerInfoFromClient(client, guestNameRaw) {
  if (client.user) {
    return {
      client,
      userId: client.user.id,
      name: client.user.username,
      rating: client.user.rating,
    };
  }
  return {
    client,
    userId: null,
    name: sanitizeGuestName(guestNameRaw || client.guestName),
    rating: null,
  };
}

function removeClientSeeks(client) {
  let changed = false;
  for (const [id, s] of seeks.entries()) {
    if (s.client === client) {
      seeks.delete(id);
      changed = true;
    }
  }
  return changed;
}

function removeClientInvites(client) {
  for (const [code, inv] of invites.entries()) {
    if (inv.client === client) invites.delete(code);
  }
}

function handleWsMessage(client, raw) {
  let msg;
  try {
    msg = JSON.parse(raw.toString("utf8"));
  } catch {
    return;
  }
  if (!msg || typeof msg.type !== "string") return;

  if (msg.type === "ping") {
    sendJsonWs(client.ws, { type: "pong", serverNow: Date.now() });
    return;
  }

  if (msg.type === "lobby_subscribe") {
    sendJsonWs(client.ws, buildLobbyState());
    return;
  }

  if (msg.type === "set_guest_name") {
    client.guestName = sanitizeGuestName(msg.name);
    return;
  }

  if (msg.type === "seek_create") {
    const tc = sanitizeTimeControl(msg.baseSec, msg.incSec);
    const rated = Boolean(msg.rated);
    if (rated && !client.user) {
      sendJsonWs(client.ws, { type: "error", message: "Please sign in to play rated games." });
      return;
    }
    const color = ["w", "b", "random"].includes(msg.color) ? msg.color : "random";
    const pInfo = playerInfoFromClient(client, msg.guestName);
    client.guestName = pInfo.name;

    removeClientSeeks(client);

    // Check for immediate compatible opponent
    let match = null;
    for (const s of seeks.values()) {
      if (s.client === client) continue;
      if (client.user && s.userId && s.userId === client.user.id) continue;
      if (s.rated !== rated || s.baseSec !== tc.baseSec || s.incSec !== tc.incSec) continue;
      if (s.color !== "random" && color !== "random" && s.color === color) continue;
      match = s;
      break;
    }
    if (match) {
      seeks.delete(match.id);
      const colorPref = match.color !== "random"
        ? match.color
        : color !== "random"
          ? (color === "w" ? "b" : "w")
          : "random";
      createNewGame({
        p1: { client: match.client, userId: match.userId, name: match.name, rating: match.rating },
        p2: pInfo,
        colorPref,
        tc,
        rated,
      });
      return;
    }

    const seekId = genId(6);
    seeks.set(seekId, {
      id: seekId,
      client,
      userId: pInfo.userId,
      name: pInfo.name,
      rating: pInfo.rating,
      rated,
      baseSec: tc.baseSec,
      incSec: tc.incSec,
      baseMs: tc.baseMs,
      incMs: tc.incMs,
      color,
      createdAt: Date.now(),
    });
    sendJsonWs(client.ws, { type: "seek_created", seekId });
    broadcastLobby();
    return;
  }

  if (msg.type === "seek_cancel") {
    let removed = false;
    if (msg.seekId && seeks.has(msg.seekId) && seeks.get(msg.seekId).client === client) {
      seeks.delete(msg.seekId);
      removed = true;
    } else {
      removed = removeClientSeeks(client);
    }
    if (removed) {
      sendJsonWs(client.ws, { type: "seek_cancelled" });
      broadcastLobby();
    }
    return;
  }

  if (msg.type === "seek_accept") {
    const s = seeks.get(String(msg.seekId || ""));
    if (!s) {
      sendJsonWs(client.ws, { type: "error", message: "That challenge is no longer available." });
      return;
    }
    if (s.client === client) {
      sendJsonWs(client.ws, { type: "error", message: "You cannot accept your own challenge." });
      return;
    }
    if (s.rated && !client.user) {
      sendJsonWs(client.ws, { type: "error", message: "Please sign in to join a rated game." });
      return;
    }
    if (client.user && s.userId && s.userId === client.user.id) {
      sendJsonWs(client.ws, { type: "error", message: "Cannot play rated against your own account." });
      return;
    }
    seeks.delete(s.id);
    removeClientSeeks(client);
    const p2 = playerInfoFromClient(client, msg.guestName);
    createNewGame({
      p1: { client: s.client, userId: s.userId, name: s.name, rating: s.rating },
      p2,
      colorPref: s.color,
      tc: { baseSec: s.baseSec, incSec: s.incSec, baseMs: s.baseMs, incMs: s.incMs },
      rated: s.rated,
    });
    return;
  }

  if (msg.type === "invite_create") {
    const tc = sanitizeTimeControl(msg.baseSec, msg.incSec);
    const rated = Boolean(msg.rated);
    if (rated && !client.user) {
      sendJsonWs(client.ws, { type: "error", message: "Please sign in to create a rated invite." });
      return;
    }
    const color = ["w", "b", "random"].includes(msg.color) ? msg.color : "random";
    const pInfo = playerInfoFromClient(client, msg.guestName);
    client.guestName = pInfo.name;
    removeClientInvites(client);
    const code = genInviteCode();
    invites.set(code, {
      code,
      client,
      userId: pInfo.userId,
      name: pInfo.name,
      rating: pInfo.rating,
      rated,
      tc,
      color,
      initialFen: typeof msg.initialFen === "string" && msg.initialFen.trim() ? msg.initialFen.trim() : null,
      createdAt: Date.now(),
    });
    sendJsonWs(client.ws, {
      type: "invite_created",
      code,
      rated,
      baseSec: tc.baseSec,
      incSec: tc.incSec,
      color,
    });
    return;
  }

  if (msg.type === "invite_cancel") {
    const code = String(msg.code || "").trim().toUpperCase();
    if (code && invites.has(code) && invites.get(code).client === client) {
      invites.delete(code);
    } else {
      removeClientInvites(client);
    }
    sendJsonWs(client.ws, { type: "invite_cancelled" });
    return;
  }

  if (msg.type === "invite_join") {
    const code = String(msg.code || "").trim().toUpperCase();
    const inv = invites.get(code);
    if (!inv || Date.now() - inv.createdAt > INVITE_TTL_MS) {
      invites.delete(code);
      sendJsonWs(client.ws, { type: "error", message: "This invite link has expired or was already used." });
      return;
    }
    if (inv.client === client) {
      sendJsonWs(client.ws, { type: "error", message: "Share this link with a friend to start the game." });
      return;
    }
    if (inv.rated && !client.user) {
      sendJsonWs(client.ws, { type: "error", message: "Please sign in to join a rated invite." });
      return;
    }
    invites.delete(code);
    const p2 = playerInfoFromClient(client, msg.guestName);
    createNewGame({
      p1: { client: inv.client, userId: inv.userId, name: inv.name, rating: inv.rating },
      p2,
      colorPref: inv.color,
      tc: inv.tc,
      rated: inv.rated,
      initialFen: inv.initialFen,
    });
    return;
  }

  if (msg.type === "game_join") {
    const gameId = String(msg.gameId || "").trim();
    let g = liveGames.get(gameId);
    if (!g) {
      const row = store.getGame(gameId);
      if (!row) {
        sendJsonWs(client.ws, { type: "error", message: "Game not found." });
        return;
      }
      // Re-pack into read-only snapshot from DB
      const rawRow = {
        id: row.id,
        created_at: row.createdAt,
        started_at: row.startedAt,
        initial_fen: row.initialFen,
        rated: row.rated ? 1 : 0,
        tc_base_ms: row.tcBaseMs,
        tc_inc_ms: row.tcIncMs,
        white_user_id: row.white.userId,
        black_user_id: row.black.userId,
        white_name: row.white.name,
        black_name: row.black.name,
        white_rating: row.white.rating,
        black_rating: row.black.rating,
        white_delta: row.white.delta,
        black_delta: row.black.delta,
        status: row.status,
        result: row.result,
        reason: row.reason,
        moves_json: JSON.stringify(row.moves || []),
        white_ms: row.whiteMs,
        black_ms: row.blackMs,
        last_move_at: row.lastMoveAt,
      };
      g = hydrateGameFromRow(rawRow);
      liveGames.set(gameId, g);
    }

    if (typeof msg.seatToken === "string" && msg.seatToken) {
      client.seatTokens.set(gameId, msg.seatToken);
    }
    const side = seatForClient(g, client);
    if (side) client.gameSides.set(gameId, side);
    else client.gameSides.delete(gameId);
    g.watchers.add(client);
    sendJsonWs(client.ws, { type: "game_state", game: gameSnapshot(g, side) });
    if (!side) broadcastGame(g);
    return;
  }

  if (msg.type === "game_leave") {
    const gameId = String(msg.gameId || "").trim();
    const g = liveGames.get(gameId);
    if (g) {
      g.watchers.delete(client);
      broadcastLobby();
    }
    return;
  }

  if (msg.type === "game_move") {
    const gameId = String(msg.gameId || "").trim();
    const g = liveGames.get(gameId);
    if (!g || g.status !== "playing") return;
    const side = seatForClient(g, client);
    const cur = g.entries.at(-1);
    if (!side || side !== cur.position.side) {
      sendJsonWs(client.ws, { type: "move_rejected", gameId, message: "Not your turn." });
      return;
    }

    const now = Date.now();
    const clocks = computeDisplayClocks(g, now);
    if (g.moves.length >= 2 && g.lastMoveAt) {
      if ((side === "w" && clocks.whiteMs <= 0) || (side === "b" && clocks.blackMs <= 0)) {
        finalizeGame(g, "finished", side === "w" ? "0-1" : "1-0", "Time out", clocks.whiteMs, clocks.blackMs);
        return;
      }
    }

    const action = findActionByCoord(cur.position, String(msg.move || "").trim());
    if (!action) {
      sendJsonWs(client.ws, { type: "move_rejected", gameId, message: "Illegal move." });
      return;
    }

    // Apply move and clock increment (main clocks start after both players have moved once)
    let whiteMs = clocks.whiteMs;
    let blackMs = clocks.blackMs;
    if (g.moves.length >= 2) {
      if (side === "w") whiteMs += g.tcIncMs;
      else blackMs += g.tcIncMs;
    }
    g.entries = chess.play(g.entries, action);
    const coord = actionCoord(action);
    g.moves.push(coord);
    g.whiteMs = whiteMs;
    g.blackMs = blackMs;
    g.lastMoveAt = now;
    g.drawOfferBy = null;

    const after = g.entries.at(-1);
    if (after.status.result !== "*") {
      finalizeGame(g, "finished", after.status.result, after.status.reason, whiteMs, blackMs);
    } else {
      store.updateGameMoves(g.id, g.moves, whiteMs, blackMs, now);
      broadcastGame(g);
    }
    return;
  }

  if (msg.type === "game_resign") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status !== "playing") return;
    const side = seatForClient(g, client);
    if (!side) return;
    const clocks = computeDisplayClocks(g);
    const winner = side === "w" ? "0-1" : "1-0";
    finalizeGame(g, "finished", winner, `${side === "w" ? "White" : "Black"} resigned`, clocks.whiteMs, clocks.blackMs);
    return;
  }

  if (msg.type === "game_abort") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status !== "playing" || g.moves.length >= 2) return;
    const side = seatForClient(g, client);
    if (!side) return;
    finalizeGame(g, "aborted", "*", "Game aborted", g.whiteMs, g.blackMs);
    return;
  }

  if (msg.type === "game_offer_draw") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status !== "playing") return;
    const side = seatForClient(g, client);
    if (!side) return;
    if (g.drawOfferBy && g.drawOfferBy !== side) {
      const clocks = computeDisplayClocks(g);
      finalizeGame(g, "finished", "1/2-1/2", "Draw by agreement", clocks.whiteMs, clocks.blackMs);
      return;
    }
    g.drawOfferBy = side;
    broadcastGame(g);
    return;
  }

  if (msg.type === "game_accept_draw") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status !== "playing") return;
    const side = seatForClient(g, client);
    if (!side || !g.drawOfferBy || g.drawOfferBy === side) return;
    const clocks = computeDisplayClocks(g);
    finalizeGame(g, "finished", "1/2-1/2", "Draw by agreement", clocks.whiteMs, clocks.blackMs);
    return;
  }

  if (msg.type === "game_decline_draw") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status !== "playing") return;
    const side = seatForClient(g, client);
    if (!side || !g.drawOfferBy || g.drawOfferBy === side) return;
    g.drawOfferBy = null;
    broadcastGame(g);
    return;
  }

  if (msg.type === "game_rematch") {
    const g = liveGames.get(String(msg.gameId || "").trim());
    if (!g || g.status === "playing") return;
    const side = seatForClient(g, client);
    if (!side) return;
    if (g.rematchGameId) {
      sendJsonWs(client.ws, { type: "rematch_ready", gameId: g.rematchGameId });
      return;
    }
    if (g.rematchBy && g.rematchBy !== side) {
      // Find connected clients for both seats
      let wClient = null;
      let bClient = null;
      for (const c of g.watchers) {
        const s = seatForClient(g, c);
        if (s === "w") wClient = c;
        if (s === "b") bClient = c;
      }
      const next = createNewGame({
        p1: { client: bClient, userId: g.blackUserId, name: g.blackName, rating: bClient?.user?.rating ?? g.blackRating },
        p2: { client: wClient, userId: g.whiteUserId, name: g.whiteName, rating: wClient?.user?.rating ?? g.whiteRating },
        colorPref: "w",
        tc: { baseSec: Math.round(g.tcBaseMs / 1000), incSec: Math.round(g.tcIncMs / 1000), baseMs: g.tcBaseMs, incMs: g.tcIncMs },
        rated: g.rated,
      });
      g.rematchGameId = next.id;
      g.rematchBy = null;
      broadcastGame(g);
      return;
    }
    g.rematchBy = side;
    broadcastGame(g);
  }
}

// Authoritative clock ticker (250 ms)
setInterval(() => {
  const now = Date.now();
  for (const g of liveGames.values()) {
    if (g.status !== "playing") continue;
    if (g.moves.length < 2) {
      const ref = g.moves.length === 0 ? g.createdAt : (g.lastMoveAt || g.createdAt);
      if (now - ref >= FIRST_MOVE_ABORT_MS) {
        const reason = g.moves.length === 0 ? "White did not make a first move" : "Black did not make a first move";
        finalizeGame(g, "aborted", "*", reason, g.whiteMs, g.blackMs);
      }
      continue;
    }
    if (!g.lastMoveAt) continue;
    const clocks = computeDisplayClocks(g, now);
    if (clocks.whiteMs <= 0) {
      finalizeGame(g, "finished", "0-1", "Time out", 0, clocks.blackMs);
    } else if (clocks.blackMs <= 0) {
      finalizeGame(g, "finished", "1-0", "Time out", clocks.whiteMs, 0);
    }
  }
  // Purge stale invites & sessions lazily
  for (const [code, inv] of invites.entries()) {
    if (now - inv.createdAt > INVITE_TTL_MS) invites.delete(code);
  }
}, 250).unref();

setInterval(() => {
  store.purgeExpiredSessions();
}, 60 * 60 * 1000).unref();

// HTTP API helpers
function readJsonBody(req, maxBytes = 64 * 1024) {
  return new Promise((resolve, reject) => {
    let size = 0;
    const chunks = [];
    req.on("data", (chunk) => {
      size += chunk.length;
      if (size > maxBytes) {
        reject(Object.assign(new Error("Payload too large"), { status: 413 }));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on("end", () => {
      if (!chunks.length) return resolve({});
      try {
        resolve(JSON.parse(Buffer.concat(chunks).toString("utf8")));
      } catch {
        reject(Object.assign(new Error("Invalid JSON"), { status: 400 }));
      }
    });
    req.on("error", reject);
  });
}

function sendJson(res, status, obj, headers = {}) {
  const data = Buffer.from(JSON.stringify(obj), "utf8");
  res.writeHead(status, {
    "Content-Type": "application/json; charset=utf-8",
    "Content-Length": data.length,
    "Cache-Control": "no-store",
    ...headers,
  });
  res.end(data);
}

function setSessionCookie(req, token, maxAgeSec) {
  const proto = req.headers["x-forwarded-proto"];
  const secure = proto === "https" ? "; Secure" : "";
  return `${COOKIE_NAME}=${encodeURIComponent(token)}; Path=/; HttpOnly; SameSite=Lax; Max-Age=${maxAgeSec}${secure}`;
}

function rateLimitAuth(req) {
  const ip = String(req.headers["x-real-ip"] || req.socket.remoteAddress || "local");
  const now = Date.now();
  const list = (authHits.get(ip) || []).filter((t) => now - t < 60 * 1000);
  if (list.length >= 25) {
    throw Object.assign(new Error("Too many attempts. Please wait a minute."), { status: 429 });
  }
  list.push(now);
  authHits.set(ip, list);
}

function userFromReq(req) {
  const cookies = parseCookies(req.headers.cookie);
  return store.getUserBySession(cookies[COOKIE_NAME]);
}

const server = http.createServer(async (req, res) => {
  const parsed = new URL(req.url || "/", `http://${req.headers.host || "localhost"}`);
  const p = parsed.pathname;

  try {
    if (req.method === "GET" && p === "/api/health") {
      return sendJson(res, 200, {
        ok: true,
        online: clients.size,
        activeGames: [...liveGames.values()].filter((g) => g.status === "playing").length,
        seeks: seeks.size,
      });
    }

    if (req.method === "GET" && p === "/api/tb/probe") {
      if (!serverTbReader) {
        return sendJson(res, 503, { error: "Tablebases not available on server." });
      }
      const fen = (parsed.searchParams.get("fen") || "").trim();
      if (!fen || fen.length > 200) {
        return sendJson(res, 400, { error: "Invalid FEN." });
      }
      const pvPlies = Math.max(0, Math.min(8, Math.floor(Number(parsed.searchParams.get("pv")) || 0)));
      let result;
      try {
        result = await probeServerTablebase(fen, pvPlies);
      } catch (err) {
        return sendJson(res, 400, { error: err.message || "Invalid FEN." });
      }
      const body = JSON.stringify(result);
      res.writeHead(200, {
        "Content-Type": "application/json; charset=utf-8",
        "Content-Length": Buffer.byteLength(body),
        "Cache-Control": "public, max-age=86400",
      });
      res.end(body);
      return;
    }

    if (req.method === "GET" && p === "/api/auth/me") {
      return sendJson(res, 200, { user: userFromReq(req) });
    }

    if (req.method === "POST" && p === "/api/auth/register") {
      rateLimitAuth(req);
      const body = await readJsonBody(req);
      const user = store.registerUser(body.username, body.password);
      const sess = store.createSession(user.id);
      return sendJson(res, 201, { user }, {
        "Set-Cookie": setSessionCookie(req, sess.token, Math.floor(SESSION_TTL_MS / 1000)),
      });
    }

    if (req.method === "POST" && p === "/api/auth/login") {
      rateLimitAuth(req);
      const body = await readJsonBody(req);
      const user = store.authenticateUser(body.username, body.password);
      const sess = store.createSession(user.id);
      return sendJson(res, 200, { user }, {
        "Set-Cookie": setSessionCookie(req, sess.token, Math.floor(SESSION_TTL_MS / 1000)),
      });
    }

    if (req.method === "POST" && p === "/api/auth/logout") {
      const cookies = parseCookies(req.headers.cookie);
      store.deleteSession(cookies[COOKIE_NAME]);
      return sendJson(res, 200, { ok: true }, {
        "Set-Cookie": setSessionCookie(req, "", 0),
      });
    }

    if (req.method === "GET" && p === "/api/leaderboard") {
      const limit = Number(parsed.searchParams.get("limit") || 50);
      return sendJson(res, 200, { players: store.getLeaderboard(limit), counts: store.counts() });
    }

    if (req.method === "GET" && p.startsWith("/api/players/")) {
      const username = decodeURIComponent(p.slice("/api/players/".length));
      const user = store.getUserByName(username);
      if (!user) return sendJson(res, 404, { error: "Player not found." });
      const limit = Math.min(100, Math.max(1, Math.floor(Number(parsed.searchParams.get("limit")) || 50)));
      const offset = Math.max(0, Math.floor(Number(parsed.searchParams.get("offset")) || 0));
      const totalGames = store.countPlayerGames(user.id);
      const games = store.listPlayerGames(user.id, limit, offset);
      const hasMore = offset + games.length < totalGames;
      return sendJson(res, 200, { user, games, totalGames, hasMore });
    }

    if (req.method === "GET" && p === "/api/games/recent") {
      const limit = Number(parsed.searchParams.get("limit") || 15);
      return sendJson(res, 200, { games: store.listRecentGames(limit) });
    }

    if (req.method === "GET" && p.startsWith("/api/games/")) {
      const gameId = decodeURIComponent(p.slice("/api/games/".length));
      const g = store.getGame(gameId);
      if (!g) return sendJson(res, 404, { error: "Game not found." });
      return sendJson(res, 200, { game: g });
    }

    return sendJson(res, 404, { error: "Not found" });
  } catch (err) {
    const status = err.status || 500;
    if (status >= 500) console.error(err);
    return sendJson(res, status, { error: err.message || "Internal server error" });
  }
});

const wss = new WebSocketServer({ server, path: "/ws", maxPayload: 16 * 1024 });

wss.on("connection", (ws, req) => {
  const user = userFromReq(req);
  const client = {
    ws,
    user,
    guestName: "Guest",
    seatTokens: new Map(),
    gameSides: new Map(),
    alive: true,
  };
  clients.add(client);

  sendJsonWs(ws, {
    type: "hello",
    user: client.user,
    serverNow: Date.now(),
    activeGames: client.user ? findActiveGamesForUser(client.user.id) : [],
  });
  broadcastLobby();

  ws.on("pong", () => { client.alive = true; });
  ws.on("message", (data) => handleWsMessage(client, data));
  ws.on("close", () => {
    clients.delete(client);
    const removedSeek = removeClientSeeks(client);
    removeClientInvites(client);
    for (const g of liveGames.values()) {
      if (g.watchers.delete(client) && g.status === "playing") {
        // Keep game running so players can reconnect/resume
      }
    }
    if (removedSeek || clients.size >= 0) broadcastLobby();
  });
});

setInterval(() => {
  for (const c of clients) {
    if (!c.alive) {
      c.ws.terminate();
      continue;
    }
    c.alive = false;
    c.ws.ping();
  }
}, 30000).unref();

server.listen(PORT, HOST, () => {
  console.log(`MMChess Web server listening on http://${HOST}:${PORT}`);
});
