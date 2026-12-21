"use strict";

const crypto = require("crypto");
const fs = require("fs");
const path = require("path");
const Database = require("better-sqlite3");

const SESSION_TTL_MS = 30 * 24 * 60 * 60 * 1000; // 30 days

function hashPassword(password) {
  const salt = crypto.randomBytes(16).toString("hex");
  const derived = crypto.scryptSync(password, salt, 64).toString("hex");
  return `scrypt:${salt}:${derived}`;
}

function verifyPassword(password, stored) {
  if (typeof stored !== "string" || !stored.startsWith("scrypt:")) return false;
  const parts = stored.split(":");
  if (parts.length !== 3) return false;
  const salt = parts[1];
  const expected = Buffer.from(parts[2], "hex");
  const actual = crypto.scryptSync(password, salt, expected.length);
  return expected.length === actual.length && crypto.timingSafeEqual(expected, actual);
}

function calcEloDelta(ratingMe, ratingOpp, score, gamesPlayed) {
  const expected = 1 / (1 + Math.pow(10, (ratingOpp - ratingMe) / 400));
  const k = gamesPlayed < 30 ? 32 : 20;
  return k * (score - expected);
}

function createDB(dbPath) {
  const dir = path.dirname(dbPath);
  fs.mkdirSync(dir, { recursive: true });
  const db = new Database(dbPath);
  db.pragma("journal_mode = WAL");
  db.pragma("foreign_keys = ON");
  db.pragma("busy_timeout = 5000");

  db.exec(`
    CREATE TABLE IF NOT EXISTS users (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      username TEXT NOT NULL UNIQUE COLLATE NOCASE,
      pass_hash TEXT NOT NULL,
      rating REAL NOT NULL DEFAULT 1500,
      games_played INTEGER NOT NULL DEFAULT 0,
      wins INTEGER NOT NULL DEFAULT 0,
      losses INTEGER NOT NULL DEFAULT 0,
      draws INTEGER NOT NULL DEFAULT 0,
      created_at INTEGER NOT NULL
    );

    CREATE TABLE IF NOT EXISTS sessions (
      token TEXT PRIMARY KEY,
      user_id INTEGER NOT NULL,
      expires_at INTEGER NOT NULL,
      FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
    );

    CREATE INDEX IF NOT EXISTS idx_sessions_user ON sessions(user_id);
    CREATE INDEX IF NOT EXISTS idx_sessions_exp ON sessions(expires_at);

    CREATE TABLE IF NOT EXISTS games (
      id TEXT PRIMARY KEY,
      created_at INTEGER NOT NULL,
      started_at INTEGER,
      ended_at INTEGER,
      initial_fen TEXT NOT NULL,
      rated INTEGER NOT NULL DEFAULT 0,
      tc_base_ms INTEGER NOT NULL,
      tc_inc_ms INTEGER NOT NULL,
      white_user_id INTEGER,
      black_user_id INTEGER,
      white_name TEXT NOT NULL,
      black_name TEXT NOT NULL,
      white_rating INTEGER,
      black_rating INTEGER,
      white_delta INTEGER,
      black_delta INTEGER,
      status TEXT NOT NULL,
      result TEXT NOT NULL DEFAULT '*',
      reason TEXT NOT NULL DEFAULT '',
      moves_json TEXT NOT NULL DEFAULT '[]',
      white_ms INTEGER NOT NULL,
      black_ms INTEGER NOT NULL,
      last_move_at INTEGER
    );

    CREATE INDEX IF NOT EXISTS idx_games_status ON games(status, created_at DESC);
    CREATE INDEX IF NOT EXISTS idx_games_white ON games(white_user_id, created_at DESC);
    CREATE INDEX IF NOT EXISTS idx_games_black ON games(black_user_id, created_at DESC);
    CREATE INDEX IF NOT EXISTS idx_users_rating ON users(rating DESC);
  `);

  const q = {
    insertUser: db.prepare(
      "INSERT INTO users (username, pass_hash, rating, created_at) VALUES (?, ?, 1500, ?)"
    ),
    getUserByName: db.prepare(
      "SELECT id, username, pass_hash, rating, games_played, wins, losses, draws, created_at FROM users WHERE username = ?"
    ),
    getUserById: db.prepare(
      "SELECT id, username, rating, games_played, wins, losses, draws, created_at FROM users WHERE id = ?"
    ),
    insertSession: db.prepare(
      "INSERT INTO sessions (token, user_id, expires_at) VALUES (?, ?, ?)"
    ),
    getSessionUser: db.prepare(`
      SELECT u.id, u.username, u.rating, u.games_played, u.wins, u.losses, u.draws, u.created_at, s.expires_at
      FROM sessions s
      JOIN users u ON u.id = s.user_id
      WHERE s.token = ?
    `),
    deleteSession: db.prepare("DELETE FROM sessions WHERE token = ?"),
    purgeExpiredSessions: db.prepare("DELETE FROM sessions WHERE expires_at < ?"),
    insertGame: db.prepare(`
      INSERT INTO games (
        id, created_at, started_at, initial_fen, rated, tc_base_ms, tc_inc_ms,
        white_user_id, black_user_id, white_name, black_name, white_rating, black_rating,
        status, result, reason, moves_json, white_ms, black_ms, last_move_at
      ) VALUES (
        @id, @created_at, @started_at, @initial_fen, @rated, @tc_base_ms, @tc_inc_ms,
        @white_user_id, @black_user_id, @white_name, @black_name, @white_rating, @black_rating,
        @status, @result, @reason, @moves_json, @white_ms, @black_ms, @last_move_at
      )
    `),
    updateGameMoves: db.prepare(`
      UPDATE games
      SET moves_json = ?, white_ms = ?, black_ms = ?, last_move_at = ?
      WHERE id = ?
    `),
    finishGameRow: db.prepare(`
      UPDATE games
      SET status = ?, result = ?, reason = ?, ended_at = ?,
          white_ms = ?, black_ms = ?, white_delta = ?, black_delta = ?, moves_json = ?
      WHERE id = ? AND status = 'playing'
    `),
    updateUserStats: db.prepare(`
      UPDATE users
      SET rating = ?, games_played = games_played + 1,
          wins = wins + ?, losses = losses + ?, draws = draws + ?
      WHERE id = ?
    `),
    getGameById: db.prepare("SELECT * FROM games WHERE id = ?"),
    listActiveGames: db.prepare(
      "SELECT * FROM games WHERE status = 'playing' ORDER BY created_at DESC LIMIT 40"
    ),
    listRecentGames: db.prepare(`
      SELECT id, created_at, ended_at, rated, tc_base_ms, tc_inc_ms,
             white_name, black_name, white_rating, black_rating,
             white_delta, black_delta, status, result, reason,
             json_array_length(moves_json) AS ply_count
      FROM games
      WHERE status = 'finished'
      ORDER BY ended_at DESC
      LIMIT ?
    `),
    countPlayerGames: db.prepare(`
      SELECT COUNT(*) AS n
      FROM games
      WHERE (white_user_id = ? OR black_user_id = ?) AND status = 'finished'
    `),
    listPlayerGames: db.prepare(`
      SELECT id, created_at, ended_at, rated, tc_base_ms, tc_inc_ms,
             white_user_id, black_user_id, white_name, black_name,
             white_rating, black_rating, white_delta, black_delta,
             status, result, reason, json_array_length(moves_json) AS ply_count
      FROM games
      WHERE (white_user_id = ? OR black_user_id = ?) AND status = 'finished'
      ORDER BY ended_at DESC
      LIMIT ? OFFSET ?
    `),
    leaderboard: db.prepare(`
      SELECT username, ROUND(rating) AS rating, games_played, wins, losses, draws, created_at
      FROM users
      WHERE games_played > 0
      ORDER BY rating DESC, games_played DESC
      LIMIT ?
    `),
    allUsersFallback: db.prepare(`
      SELECT username, ROUND(rating) AS rating, games_played, wins, losses, draws, created_at
      FROM users
      ORDER BY rating DESC, created_at ASC
      LIMIT ?
    `),
    countUsers: db.prepare("SELECT COUNT(*) AS n FROM users"),
    countFinishedGames: db.prepare("SELECT COUNT(*) AS n FROM games WHERE status = 'finished'"),
  };

  function publicUser(u) {
    if (!u) return null;
    return {
      id: u.id,
      username: u.username,
      rating: Math.round(u.rating),
      gamesPlayed: u.games_played,
      wins: u.wins,
      losses: u.losses,
      draws: u.draws,
      createdAt: u.created_at,
    };
  }

  function registerUser(username, password) {
    const clean = String(username || "").trim();
    if (!/^[A-Za-z0-9_]{3,20}$/.test(clean)) {
      throw Object.assign(new Error("Username must be 3–20 characters (letters, numbers, underscore)."), { status: 400 });
    }
    if (typeof password !== "string" || password.length < 6 || password.length > 128) {
      throw Object.assign(new Error("Password must be at least 6 characters."), { status: 400 });
    }
    const existing = q.getUserByName.get(clean);
    if (existing) {
      throw Object.assign(new Error("That username is already taken."), { status: 409 });
    }
    const now = Date.now();
    const info = q.insertUser.run(clean, hashPassword(password), now);
    return publicUser(q.getUserById.get(info.lastInsertRowid));
  }

  function authenticateUser(username, password) {
    const clean = String(username || "").trim();
    const row = q.getUserByName.get(clean);
    if (!row || !verifyPassword(String(password || ""), row.pass_hash)) {
      throw Object.assign(new Error("Invalid username or password."), { status: 401 });
    }
    return publicUser(row);
  }

  function createSession(userId) {
    const token = crypto.randomBytes(32).toString("base64url");
    const exp = Date.now() + SESSION_TTL_MS;
    q.insertSession.run(token, userId, exp);
    return { token, expiresAt: exp };
  }

  function getUserBySession(token) {
    if (!token) return null;
    const row = q.getSessionUser.get(token);
    if (!row) return null;
    if (row.expires_at < Date.now()) {
      q.deleteSession.run(token);
      return null;
    }
    return publicUser(row);
  }

  const finishGameTx = db.transaction((payload) => {
    const {
      id, status, result, reason, endedAt, whiteMs, blackMs, movesJson,
      rated, whiteUserId, blackUserId,
    } = payload;

    let whiteDelta = null;
    let blackDelta = null;
    if (status === "finished" && rated && whiteUserId && blackUserId && whiteUserId !== blackUserId) {
      const wu = q.getUserById.get(whiteUserId);
      const bu = q.getUserById.get(blackUserId);
      if (wu && bu) {
        const wScore = result === "1-0" ? 1 : result === "0-1" ? 0 : 0.5;
        const bScore = 1 - wScore;
        const wdRaw = calcEloDelta(wu.rating, bu.rating, wScore, wu.games_played);
        const bdRaw = calcEloDelta(bu.rating, wu.rating, bScore, bu.games_played);
        whiteDelta = Math.round(wdRaw);
        blackDelta = Math.round(bdRaw);
        const wNew = Math.max(100, wu.rating + wdRaw);
        const bNew = Math.max(100, bu.rating + bdRaw);
        q.updateUserStats.run(wNew, wScore === 1 ? 1 : 0, wScore === 0 ? 1 : 0, wScore === 0.5 ? 1 : 0, wu.id);
        q.updateUserStats.run(bNew, bScore === 1 ? 1 : 0, bScore === 0 ? 1 : 0, bScore === 0.5 ? 1 : 0, bu.id);
      }
    }

    const res = q.finishGameRow.run(
      status, result, reason, endedAt,
      Math.max(0, Math.round(whiteMs)),
      Math.max(0, Math.round(blackMs)),
      whiteDelta, blackDelta, movesJson, id
    );
    return { updated: res.changes > 0, whiteDelta, blackDelta };
  });

  function formatGameRow(row, includeMoves = false) {
    if (!row) return null;
    const out = {
      id: row.id,
      createdAt: row.created_at,
      startedAt: row.started_at,
      endedAt: row.ended_at,
      initialFen: row.initial_fen,
      rated: Boolean(row.rated),
      tcBaseMs: row.tc_base_ms,
      tcIncMs: row.tc_inc_ms,
      white: {
        userId: row.white_user_id ?? null,
        name: row.white_name,
        rating: row.white_rating ?? null,
        delta: row.white_delta ?? null,
      },
      black: {
        userId: row.black_user_id ?? null,
        name: row.black_name,
        rating: row.black_rating ?? null,
        delta: row.black_delta ?? null,
      },
      status: row.status,
      result: row.result,
      reason: row.reason,
      whiteMs: row.white_ms,
      blackMs: row.black_ms,
      lastMoveAt: row.last_move_at,
    };
    if (includeMoves) {
      try {
        out.moves = JSON.parse(row.moves_json || "[]");
      } catch {
        out.moves = [];
      }
    } else if (row.ply_count !== undefined) {
      out.plyCount = row.ply_count;
    }
    return out;
  }

  return {
    db,
    registerUser,
    authenticateUser,
    createSession,
    getUserBySession,
    deleteSession: (token) => token && q.deleteSession.run(token),
    purgeExpiredSessions: () => q.purgeExpiredSessions.run(Date.now()),
    getUserById: (id) => publicUser(q.getUserById.get(id)),
    getUserByName: (name) => publicUser(q.getUserByName.get(String(name || "").trim())),
    insertGame: (row) => q.insertGame.run(row),
    updateGameMoves: (id, moves, whiteMs, blackMs, lastMoveAt) =>
      q.updateGameMoves.run(JSON.stringify(moves), Math.round(whiteMs), Math.round(blackMs), lastMoveAt, id),
    finishGame: (payload) => finishGameTx(payload),
    getGame: (id) => formatGameRow(q.getGameById.get(id), true),
    listActiveGamesRaw: () => q.listActiveGames.all(),
    listRecentGames: (limit = 20) => q.listRecentGames.all(Math.min(50, Math.max(1, limit))).map(r => formatGameRow(r, false)),
    countPlayerGames: (userId) => q.countPlayerGames.get(userId, userId).n,
    listPlayerGames: (userId, limit = 50, offset = 0) =>
      q.listPlayerGames.all(userId, userId, Math.min(100, Math.max(1, limit)), Math.max(0, offset)).map(r => formatGameRow(r, false)),
    getLeaderboard: (limit = 50) => {
      const lim = Math.min(100, Math.max(1, limit));
      const played = q.leaderboard.all(lim);
      return played.length > 0 ? played : q.allUsersFallback.all(lim);
    },
    counts: () => ({
      users: q.countUsers.get().n,
      finishedGames: q.countFinishedGames.get().n,
    }),
  };
}

module.exports = { createDB, SESSION_TTL_MS };
