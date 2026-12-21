"use strict";

const MMChess4 = (() => {
  const cols = 9;
  const rows = 10;
  const area = cols * rows;
  const files = "abcdefghi";
  const names = {
    K: "King",
    Q: "Queen",
    S: "Spearman",
    R: "Rook",
    M: "Marquis",
    B: "Bishop",
    N: "Knight",
    C: "Catapult",
    P: "Pawn",
  };
  const pieceOrder = ["K", "Q", "S", "R", "M", "B", "N", "C", "P"];
  const startingCounts = { K: 1, Q: 1, S: 1, R: 2, M: 1, B: 2, N: 2, C: 2, P: 9 };
  const territoryPromotionTypes = ["B", "N", "C"];
  const finalRankPromotionTypes = ["R", "S", "M", "B", "N", "C"];

  const straight = [[0, 1], [1, 0], [0, -1], [-1, 0]];
  const diagonal = [[1, 1], [1, -1], [-1, -1], [-1, 1]];
  const allDirections = [...straight, ...diagonal];
  const knightSteps = [[1, 2], [2, 1], [2, -1], [1, -2], [-1, -2], [-2, -1], [-2, 1], [-1, 2]];

  const startFEN = "rcmqksbcr/1n2b2n1/ppppppppp/9/9/9/9/PPPPPPPPP/1N2B2N1/RCMQKSBCR w - - 0 1";

  const sideName = side => (side === "w" ? "White" : "Black");
  const opposite = side => (side === "w" ? "b" : "w");
  const fileOf = square => square % cols;
  const rankOf = square => Math.floor(square / cols);
  const toSquare = (file, rank) => (file < 0 || file >= cols || rank < 0 || rank >= rows ? -1 : rank * cols + file);
  const squareName = square => `${files[fileOf(square)]}${rankOf(square)}`;
  const isDarkSquare = square => (fileOf(square) + rankOf(square)) % 2 === 0;
  const piece = (side, type) => ({ side, type });
  const coloredLetter = (type, side) => (side === "w" ? type : type.toLowerCase());

  const isInHomeTerritory = (square, side) => {
    const rank = rankOf(square);
    return side === "w" ? rank <= 2 : rank >= 7;
  };
  const isInEnemyTerritory = (square, side) => isInHomeTerritory(square, opposite(side));
  const isOnOwnBackRank = (square, side) => rankOf(square) === (side === "w" ? 0 : 9);
  const isOnEnemyBackRank = (square, side) => rankOf(square) === (side === "w" ? 9 : 0);

  function emptyPosition() {
    return { board: Array(area).fill(null), side: "w", halfmove: 0, fullmove: 1 };
  }

  function copyPosition(position) {
    return { ...position, board: position.board.slice() };
  }

  function startPosition() {
    return parseFEN(startFEN);
  }

  function parseFEN(source) {
    const fields = source.trim().split(/\s+/);
    if (![2, 4, 6].includes(fields.length)) {
      throw new Error("FEN must have 2, 4, or 6 fields.");
    }
    const placement = fields[0];
    const side = fields[1];
    let halfmove = "0";
    let fullmove = "1";

    if (fields.length === 4) {
      [, , halfmove, fullmove] = fields;
    } else if (fields.length === 6) {
      const [, , castling, enPassant, half, full] = fields;
      if (castling !== "-" || enPassant !== "-") {
        throw new Error("Castling and en passant fields must be '-'.");
      }
      halfmove = half;
      fullmove = full;
    }

    if (!/^[wb]$/.test(side)) throw new Error("Turn field must be 'w' or 'b'.");
    if (!/^\d+$/.test(halfmove) || !/^\d+$/.test(fullmove) || !Number.isSafeInteger(+halfmove) || !Number.isSafeInteger(+fullmove) || +fullmove < 1) {
      throw new Error("Invalid halfmove or fullmove number.");
    }

    const fenRows = placement.split("/");
    if (fenRows.length !== rows) throw new Error("FEN must describe ten ranks.");

    const position = emptyPosition();
    fenRows.forEach((row, index) => {
      const rank = rows - index - 1;
      let file = 0;
      for (let i = 0; i < row.length; i++) {
        const ch = row[i];
        if (/^[1-9]$/.test(ch)) {
          file += Number(ch);
          continue;
        }
        const type = ch.toUpperCase();
        if (!Object.hasOwn(names, type) || file >= cols) {
          throw new Error(`Invalid piece or width on rank ${rank}.`);
        }
        position.board[toSquare(file++, rank)] = piece(ch === type ? "w" : "b", type);
      }
      if (file !== cols) throw new Error(`Rank ${rank} must contain nine squares.`);
    });

    position.side = side;
    position.halfmove = +halfmove;
    position.fullmove = +fullmove;
    return position;
  }

  function placementFEN(position) {
    const fenRows = [];
    for (let rank = rows - 1; rank >= 0; rank--) {
      let row = "";
      let empty = 0;
      for (let file = 0; file < cols; file++) {
        const occupant = position.board[toSquare(file, rank)];
        if (!occupant) {
          empty++;
          continue;
        }
        if (empty) row += empty;
        empty = 0;
        row += coloredLetter(occupant.type, occupant.side);
      }
      if (empty > 0) row += empty;
      fenRows.push(row);
    }
    return fenRows.join("/");
  }

  function fen(position) {
    return `${placementFEN(position)} ${position.side} - - ${position.halfmove} ${position.fullmove}`;
  }

  function repetitionKey(position) {
    return `${placementFEN(position)} ${position.side}`;
  }

  function hasPieceOnOwnBackRank(board, side, type) {
    const rank = side === "w" ? 0 : 9;
    for (let file = 0; file < cols; file++) {
      const occupant = board[rank * cols + file];
      if (occupant && occupant.side === side && occupant.type === type) return true;
    }
    return false;
  }

  function isRoyalPowered(board, square) {
    const occupant = board[square];
    if (!occupant) return false;
    if (occupant.type === "K") {
      return !isOnOwnBackRank(square, occupant.side) && hasPieceOnOwnBackRank(board, occupant.side, "Q");
    }
    if (occupant.type === "Q") {
      return !isOnOwnBackRank(square, occupant.side) && hasPieceOnOwnBackRank(board, occupant.side, "K");
    }
    return false;
  }

  function royalsOf(board, side) {
    const squares = [];
    for (let sq = 0; sq < area; sq++) {
      const occupant = board[sq];
      if (occupant && occupant.side === side && (occupant.type === "K" || occupant.type === "Q")) {
        squares.push(sq);
      }
    }
    return squares;
  }

  function* stepAttacks(file, rank, deltas) {
    for (const [dx, dy] of deltas) {
      const target = toSquare(file + dx, rank + dy);
      if (target !== -1) yield target;
    }
  }

  function* slideAttacks(board, file, rank, dirs) {
    for (const [dx, dy] of dirs) {
      let f = file + dx;
      let r = rank + dy;
      let target = toSquare(f, r);
      while (target !== -1) {
        yield target;
        if (board[target]) break;
        f += dx;
        r += dy;
        target = toSquare(f, r);
      }
    }
  }

  function* attacks(board, from) {
    const occupant = board[from];
    if (!occupant) return;
    const { side, type } = occupant;
    const file = fileOf(from);
    const rank = rankOf(from);
    const forward = side === "w" ? 1 : -1;

    switch (type) {
      case "K":
        if (isRoyalPowered(board, from)) {
          yield* stepAttacks(file, rank, diagonal);
          yield* slideAttacks(board, file, rank, straight);
        } else {
          yield* stepAttacks(file, rank, allDirections);
        }
        break;
      case "Q":
        if (isRoyalPowered(board, from)) {
          yield* stepAttacks(file, rank, straight);
          yield* slideAttacks(board, file, rank, diagonal);
        } else {
          yield* stepAttacks(file, rank, allDirections);
        }
        break;
      case "S": {
        for (const [dx, dy] of allDirections) {
          const s1 = toSquare(file + dx, rank + dy);
          if (s1 === -1) continue;
          yield s1;
          if (!board[s1]) {
            const s2 = toSquare(file + 2 * dx, rank + 2 * dy);
            if (s2 !== -1) yield s2;
          }
        }
        break;
      }
      case "R":
      case "B":
        yield* slideAttacks(board, file, rank, type === "R" ? straight : diagonal);
        break;
      case "M":
        yield* stepAttacks(file, rank, straight);
        yield* stepAttacks(file, rank, knightSteps);
        break;
      case "N":
        yield* stepAttacks(file, rank, knightSteps);
        break;
      case "C": {
        for (const [dx, dy] of straight) {
          let screenFound = false;
          let f = file + dx;
          let r = rank + dy;
          let target = toSquare(f, r);
          while (target !== -1) {
            if (!screenFound) {
              if (board[target]) screenFound = true;
            } else {
              yield target;
              if (board[target]) break;
            }
            f += dx;
            r += dy;
            target = toSquare(f, r);
          }
        }
        break;
      }
      case "P": {
        for (const dx of [-1, 1]) {
          const target = toSquare(file + dx, rank + forward);
          if (target !== -1) yield target;
        }
        break;
      }
    }
  }

  function isSquareAttacked(board, target, defendingSide) {
    const attacker = opposite(defendingSide);
    for (let from = 0; from < area; from++) {
      const occupant = board[from];
      if (!occupant || occupant.side !== attacker) continue;
      for (const sq of attacks(board, from)) {
        if (sq === target) return true;
      }
    }
    return false;
  }

  function checkedRoyalSquare(position, side = position.side) {
    const royals = royalsOf(position.board, side);
    if (royals.length !== 1) return -1;
    return isSquareAttacked(position.board, royals[0], side) ? royals[0] : -1;
  }

  function inCheck(position, side = position.side) {
    return checkedRoyalSquare(position, side) !== -1;
  }

  function validatePosition(position) {
    for (const side of ["w", "b"]) {
      if (royalsOf(position.board, side).length === 0) {
        throw new Error(`Place at least one ${sideName(side).toLowerCase()} royal (King or Queen) before playing.`);
      }
    }
    if (inCheck(position, opposite(position.side))) {
      throw new Error("The side waiting to move cannot already be in check.");
    }
  }

  function* pawnMovesWithPromotion(from, to, capture, side) {
    if (!isInEnemyTerritory(to, side)) {
      yield { from, to, capture, lunge: false, promote: null };
      return;
    }
    yield { from, to, capture, lunge: false, promote: null };
    const options = isOnEnemyBackRank(to, side) ? finalRankPromotionTypes : territoryPromotionTypes;
    for (const promote of options) {
      yield { from, to, capture, lunge: false, promote };
    }
  }

  function* stepMoves(board, from, side, file, rank, deltas) {
    for (const [dx, dy] of deltas) {
      const to = toSquare(file + dx, rank + dy);
      if (to === -1) continue;
      const target = board[to];
      if (!target) yield { from, to, capture: null, lunge: false, promote: null };
      else if (target.side !== side) yield { from, to, capture: to, lunge: false, promote: null };
    }
  }

  function* slideMoves(board, from, side, file, rank, dirs) {
    for (const [dx, dy] of dirs) {
      let f = file + dx;
      let r = rank + dy;
      let to = toSquare(f, r);
      while (to !== -1) {
        const target = board[to];
        if (!target) {
          yield { from, to, capture: null, lunge: false, promote: null };
        } else {
          if (target.side !== side) yield { from, to, capture: to, lunge: false, promote: null };
          break;
        }
        f += dx;
        r += dy;
        to = toSquare(f, r);
      }
    }
  }

  function* pseudoMoves(board, from) {
    const occupant = board[from];
    if (!occupant) return;
    const { side, type } = occupant;
    const file = fileOf(from);
    const rank = rankOf(from);
    const forward = side === "w" ? 1 : -1;

    switch (type) {
      case "K":
        if (isRoyalPowered(board, from)) {
          // Dragon King: diagonal 1-step + orthogonal slides of any distance (no duplicate adjacent orthogonal squares)
          yield* stepMoves(board, from, side, file, rank, diagonal);
          yield* slideMoves(board, from, side, file, rank, straight);
        } else {
          yield* stepMoves(board, from, side, file, rank, allDirections);
        }
        break;
      case "Q":
        if (isRoyalPowered(board, from)) {
          // Dragon Horse: orthogonal 1-step + diagonal slides of any distance (no duplicate adjacent diagonal squares)
          yield* stepMoves(board, from, side, file, rank, straight);
          yield* slideMoves(board, from, side, file, rank, diagonal);
        } else {
          yield* stepMoves(board, from, side, file, rank, allDirections);
        }
        break;
      case "S": {
        for (const [dx, dy] of allDirections) {
          const s1 = toSquare(file + dx, rank + dy);
          if (s1 === -1) continue;
          const t1 = board[s1];
          if (!t1) {
            yield { from, to: s1, capture: null, lunge: false, promote: null };
            const s2 = toSquare(file + 2 * dx, rank + 2 * dy);
            if (s2 !== -1) {
              const t2 = board[s2];
              if (!t2) {
                yield { from, to: s2, capture: null, lunge: false, promote: null };
              } else if (t2.side !== side) {
                yield { from, to: s1, capture: s2, lunge: true, promote: null };
              }
            }
          } else if (t1.side !== side) {
            yield { from, to: s1, capture: s1, lunge: false, promote: null };
          }
        }
        break;
      }
      case "R":
      case "B":
        yield* slideMoves(board, from, side, file, rank, type === "R" ? straight : diagonal);
        break;
      case "M":
        yield* stepMoves(board, from, side, file, rank, straight);
        yield* stepMoves(board, from, side, file, rank, knightSteps);
        break;
      case "N":
        yield* stepMoves(board, from, side, file, rank, knightSteps);
        break;
      case "C": {
        for (const [dx, dy] of straight) {
          let screenFound = false;
          let f = file + dx;
          let r = rank + dy;
          let to = toSquare(f, r);
          while (to !== -1) {
            const target = board[to];
            if (!screenFound) {
              if (!target) {
                yield { from, to, capture: null, lunge: false, promote: null };
              } else {
                screenFound = true;
              }
            } else if (target) {
              if (target.side !== side) yield { from, to, capture: to, lunge: false, promote: null };
              break;
            }
            f += dx;
            r += dy;
            to = toSquare(f, r);
          }
        }
        break;
      }
      case "P": {
        const f1 = toSquare(file, rank + forward);
        if (f1 !== -1 && !board[f1]) {
          yield* pawnMovesWithPromotion(from, f1, null, side);
          const f2 = toSquare(file, rank + 2 * forward);
          if (f2 !== -1 && !board[f2] && !isInEnemyTerritory(f1, side)) {
            const saved = board[from];
            board[from] = null;
            let attacked = false;
            try {
              attacked = isSquareAttacked(board, f1, side);
            } finally {
              board[from] = saved;
            }
            if (!attacked) {
              yield* pawnMovesWithPromotion(from, f2, null, side);
            }
          }
        }
        for (const dx of [-1, 1]) {
          const c1 = toSquare(file + dx, rank + forward);
          if (c1 !== -1 && board[c1] && board[c1].side !== side) {
            yield* pawnMovesWithPromotion(from, c1, c1, side);
          }
        }
        break;
      }
    }
  }

  function apply(position, action) {
    const next = copyPosition(position);
    const mover = next.board[action.from];
    next.board[action.from] = null;
    if (action.capture !== null && action.capture !== undefined) {
      next.board[action.capture] = null;
    }
    next.board[action.to] = action.promote ? piece(mover.side, action.promote) : mover;
    next.side = opposite(position.side);
    next.fullmove = position.fullmove + (position.side === "b" ? 1 : 0);
    next.halfmove = (action.capture !== null && action.capture !== undefined) || mover.type === "P" ? 0 : position.halfmove + 1;
    return next;
  }

  function* legalActions(position, filter = {}) {
    const squares = filter.from === undefined ? Array.from({ length: area }, (_, i) => i) : [filter.from];
    for (const from of squares) {
      const occupant = position.board[from];
      if (!occupant || occupant.side !== position.side) continue;
      for (const action of pseudoMoves(position.board, from)) {
        const next = apply(position, action);
        if (!inCheck(next, position.side)) yield action;
      }
    }
  }

  function isBareRoyals(board) {
    let wRoyals = 0;
    let bRoyals = 0;
    for (let i = 0; i < board.length; i++) {
      const piece = board[i];
      if (!piece) continue;
      if (piece.type !== "K" && piece.type !== "Q") return false;
      if (piece.side === "w") wRoyals++;
      else bRoyals++;
    }
    return wRoyals === 1 && bRoyals === 1;
  }

  function status(position, previousEntries, key) {
    const royals = royalsOf(position.board, position.side);
    if (royals.length === 0) {
      return {
        check: false,
        result: position.side === "w" ? "0-1" : "1-0",
        reason: "Both royals captured",
      };
    }
    const check = inCheck(position);
    const hasMove = !legalActions(position).next().done;
    if (!hasMove) {
      return {
        check,
        result: position.side === "w" ? "0-1" : "1-0",
        reason: check ? "Checkmate" : "Stalemate",
      };
    }
    let reason = "";
    if (isBareRoyals(position.board)) {
      reason = "Insufficient material";
    } else if (position.halfmove >= 150) {
      reason = "150 plies without capture or pawn move";
    } else if (previousEntries.filter(entry => entry.key === key).length >= 2) {
      reason = "Threefold repetition";
    }
    return { check, result: reason ? "1/2-1/2" : "*", reason };
  }

  function startGame(position = startPosition()) {
    validatePosition(position);
    const key = repetitionKey(position);
    return [{ position, key, status: status(position, [], key) }];
  }

  function sameAction(a, b) {
    return (
      a.from === b.from &&
      a.to === b.to &&
      (a.capture ?? null) === (b.capture ?? null) &&
      !!a.lunge === !!b.lunge &&
      (a.promote ?? null) === (b.promote ?? null)
    );
  }

  function targetSquare(action) {
    return action.lunge ? action.capture : action.to;
  }

  function disambiguation(position, action, legal, type) {
    const alternatives = legal.filter(move => {
      if (move.from === action.from) return false;
      if (position.board[move.from].type !== type) return false;
      if (action.lunge) return move.lunge && move.to === action.to;
      return !move.lunge && move.to === action.to;
    });
    if (!alternatives.length) return "";
    const fileUnique = alternatives.every(move => fileOf(move.from) !== fileOf(action.from));
    if (fileUnique) return files[fileOf(action.from)];
    const rankUnique = alternatives.every(move => rankOf(move.from) !== rankOf(action.from));
    if (rankUnique) return String(rankOf(action.from));
    return squareName(action.from);
  }

  function san(position, action, legal, promoSeparator = ":") {
    const occupant = position.board[action.from];
    const dest = squareName(action.to);
    const promo = action.promote ? `${promoSeparator}${action.promote}` : "";
    const disambig = disambiguation(position, action, legal, occupant.type);

    if (action.lunge) {
      return `${occupant.type}${disambig}${dest}*${promo}`;
    }

    const captureMark = action.capture !== null ? "x" : "";
    if (occupant.type === "P") {
      if (action.capture !== null) {
        return `${disambig || files[fileOf(action.from)]}x${dest}${promo}`;
      }
      return `${disambig}${dest}${promo}`;
    }

    return `${occupant.type}${disambig}${captureMark}${dest}${promo}`;
  }

  function commit(entries, action, baseNotation) {
    const before = entries.at(-1).position;
    const position = apply(before, action);
    const key = repetitionKey(position);
    const nextStatus = status(position, entries, key);
    let suffix = "";
    if (nextStatus.reason === "Checkmate") suffix = "#";
    else if (nextStatus.reason === "Stalemate") suffix = "=";
    else if (nextStatus.check) suffix = "+";
    return [...entries, { position, key, action, notation: baseNotation + suffix, status: nextStatus }];
  }

  function play(entries, action) {
    const current = entries.at(-1);
    if (current.status.result !== "*") throw new Error("The game has ended.");
    const legal = [...legalActions(current.position)];
    const match = legal.find(move => sameAction(move, action));
    if (!match) throw new Error("That action is illegal in this position.");
    return commit(entries, match, san(current.position, match, legal));
  }

  function agreeDraw(entries) {
    const last = entries.at(-1);
    if (last.status.result !== "*") throw new Error("The game has already ended.");
    return [
      ...entries.slice(0, -1),
      { ...last, status: { ...last.status, result: "1/2-1/2", reason: "Draw by agreement" } },
    ];
  }

  function resign(entries) {
    const last = entries.at(-1);
    if (last.status.result !== "*") throw new Error("The game has already ended.");
    const loser = last.position.side;
    return [
      ...entries.slice(0, -1),
      {
        ...last,
        status: {
          ...last.status,
          result: loser === "w" ? "0-1" : "1-0",
          reason: `${sideName(loser)} resigned`,
        },
      },
    ];
  }

  function capturedPieces(position) {
    const onBoard = { w: {}, b: {} };
    for (const type of pieceOrder) {
      onBoard.w[type] = 0;
      onBoard.b[type] = 0;
    }
    for (const occupant of position.board) {
      if (occupant) onBoard[occupant.side][occupant.type]++;
    }
    const lost = { w: [], b: [] };
    for (const side of ["w", "b"]) {
      for (const type of pieceOrder) {
        const missing = Math.max(0, startingCounts[type] - onBoard[side][type]);
        for (let i = 0; i < missing; i++) lost[side].push(type);
      }
    }
    // Pieces captured BY White are the pieces lost by Black, and vice versa.
    return { w: lost.b, b: lost.w };
  }

  function pgn(entries, options = {}) {
    const last = entries.at(-1);
    const result = last.status.result;
    const esc = value => String(value).replace(/["\\]/g, "\\$&");
    const tags = [
      `[Event "${esc(options.event ?? "Local play")}"]`,
      `[White "${esc(options.white ?? "White")}"]`,
      `[Black "${esc(options.black ?? "Black")}"]`,
      `[Result "${result}"]`,
      '[Variant "MMChess 4.14"]',
      '[SetUp "1"]',
      `[FEN "${fen(entries[0].position)}"]`,
    ];
    if (last.status.reason === "Draw by agreement" || last.status.reason.endsWith("resigned")) {
      tags.push(`[Termination "${esc(last.status.reason)}"]`);
    }
    if (options.annotateFEN) {
      const lines = entries.slice(1).map((entry, index) => {
        const { side, fullmove } = entries[index].position;
        const prefix = side === "w" ? `${fullmove}.` : `${fullmove}...`;
        return `${prefix} ${entry.notation} { ${fen(entry.position)} }`;
      });
      lines.push(result);
      return `${tags.join("\n")}\n\n${lines.join("\n")}`;
    }
    const moves = entries.slice(1).map((entry, index) => {
      const { side, fullmove } = entries[index].position;
      if (side === "w") return `${fullmove}. ${entry.notation}`;
      return index === 0 ? `${fullmove}... ${entry.notation}` : entry.notation;
    });
    return `${tags.join("\n")}\n\n${[...moves, result].join(" ")}`;
  }

  function parsePGN(source) {
    const trimmed = source.trim();
    if (!trimmed) throw new Error("Paste a PGN or move list first.");

    let body = trimmed;
    const tags = Object.create(null);
    const tagPattern = /^\s*\[\s*(\w+)\s+"((?:\\.|[^"\\])*)"\s*\]/;
    for (let match = body.match(tagPattern); match; match = body.match(tagPattern)) {
      tags[match[1]] = match[2].replace(/\\(["\\])/g, "$1");
      body = body.slice(match[0].length);
    }

    if (tags.Variant && !/^mmchess(?:\s*4(?:\.\d+)?)?$/i.test(tags.Variant.trim())) {
      throw new Error("This PGN must use the MMChess 4.14 variant.");
    }

    let initialPosition = null;
    if (tags.FEN) {
      initialPosition = parseFEN(tags.FEN);
    } else if (!Object.keys(tags).length) {
      // Support raw move logs whose first line is a FEN string (with optional "FEN:" prefix).
      const lines = body.split(/\r?\n/);
      const firstLine = lines[0].trim().replace(/^FEN:\s*/i, "").trim();
      if (firstLine.includes("/")) {
        initialPosition = parseFEN(firstLine);
        body = lines.slice(1).join("\n");
      }
    }

    let entries = startGame(initialPosition ?? startPosition());
    const tokens = body.match(/\{[^}]*\}|;[^\n]*|[(){}]|[^\s(){};]+/g) ?? [];
    let variation = 0;
    let result = "";

    for (const raw of tokens) {
      if (raw === "{" || raw === "}") throw new Error("Unmatched PGN comment.");
      if (raw === "(") {
        variation++;
        continue;
      }
      if (raw === ")") {
        if (--variation < 0) throw new Error("Unmatched PGN variation.");
        continue;
      }
      if (variation || /^[{;]/.test(raw)) continue;

      const token = raw.replace(/^\d+\.(?:\.\.)?/, "").replace(/\$\d+|[!?]+$/g, "");
      if (!token) continue;
      if (result) throw new Error("PGN contains text after its result.");
      if (/^(1-0|0-1|1\/2-1\/2|\*)$/.test(token)) {
        result = token;
        continue;
      }

      const current = entries.at(-1);
      if (current.status.result !== "*") {
        throw new Error(`Move ${token} appears after the game has ended.`);
      }
      const legal = [...legalActions(current.position)];
      const baseToken = token.replace(/[+#=]$/, "");
      const action =
        legal.find(move => san(current.position, move, legal, ":") === baseToken) ??
        legal.find(move => san(current.position, move, legal, "=") === baseToken);

      if (!action) {
        throw new Error(`Illegal PGN move ${token} on turn ${current.position.fullmove}.`);
      }

      const notation = san(current.position, action, legal);
      entries = commit(entries, action, notation);
      const suffix = token.slice(baseToken.length);
      if (suffix && entries.at(-1).notation !== notation + suffix) {
        throw new Error(`Incorrect check, mate, or stalemate suffix on ${token}.`);
      }
    }

    if (variation) throw new Error("Unclosed PGN variation.");
    if (tags.Result && result && tags.Result !== result) {
      throw new Error("The PGN result tag and movetext disagree.");
    }
    result ||= tags.Result;
    if (result === "1/2-1/2" && entries.at(-1).status.result === "*") {
      entries = agreeDraw(entries);
    } else if ((result === "1-0" || result === "0-1") && entries.at(-1).status.result === "*") {
      const loser = entries.at(-1).position.side;
      const expectedResult = loser === "w" ? "0-1" : "1-0";
      if (result === expectedResult) entries = resign(entries);
    }
    if (result && result !== entries.at(-1).status.result) {
      throw new Error("The PGN result does not match the final position.");
    }
    return entries;
  }

  return {
    cols,
    rows,
    area,
    files,
    names,
    pieceOrder,
    startingCounts,
    territoryPromotionTypes,
    finalRankPromotionTypes,
    startFEN,
    sideName,
    opposite,
    fileOf,
    rankOf,
    toSquare,
    squareName,
    isDarkSquare,
    isInHomeTerritory,
    isInEnemyTerritory,
    isOnOwnBackRank,
    isOnEnemyBackRank,
    isRoyalPowered,
    royalsOf,
    piece,
    emptyPosition,
    startPosition,
    parseFEN,
    placementFEN,
    fen,
    repetitionKey,
    inCheck,
    checkedRoyalSquare,
    validatePosition,
    capturedPieces,
    targetSquare,
    legalActions,
    startGame,
    play,
    agreeDraw,
    resign,
    pgn,
    parsePGN,
  };
})();

if (typeof module !== "undefined") module.exports = MMChess4;
