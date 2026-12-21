"use strict";

const chess = MMChess4;
const $ = id => document.getElementById(id);
const board = $("board");
const markLayer = $("board-marks");
const table = board.closest(".table");
const notationInput = $("notation-input");
const moveList = $("move-list");
const soundToggle = $("sound-toggle");
const cells = [];
const fileLabels = [];
const rankLabels = [];
const marks = new Map();
const markColors = ["#15781b", "#a3272b", "#2458a5", "#bd7600"];
const assets = {
  K: "king",
  Q: "queen",
  S: "spearman",
  R: "rook",
  M: "marquis",
  B: "bishop",
  N: "knight",
  C: "catapult",
  P: "pawn",
};
const royalsOnlyFEN = "3qk4/9/9/9/9/9/9/9/9/3QK4 w - - 0 1";
const query = new URLSearchParams(location.search);
const botSide = ["w", "b"].includes(query.get("bot")) && query.has("run") && query.has("checkpoint")
  ? query.get("bot") : null;
const reviewing = query.has("review");
const analyzing = query.has("analyze");
const analysisLib = typeof MMChessAnalysis !== "undefined" ? MMChessAnalysis : null;
const sounds = {};
const soundSetting = "mmchess4-sound";
const bookSetting = "mmchess4-book";
const engineSetting = "mmchess4-analysis-engine";
const threadsSetting = "mmchess4-analysis-threads";
const tb = typeof MMChessTB !== "undefined" ? MMChessTB : null;

let game = chess.startGame();
let cursor = 0;
let analysisRoot = analysisLib ? analysisLib.createTree(chess.startPosition(), chess) : null;
let analysisNode = analysisRoot;
let analysisEngineId = "";
let analysisEngineSaved = false;
let analysisEngines = [];
let analysisMultiPv = 3;
let analysisMovetime = 8000;
let analysisThreads = 8;
let analysisShowArrows = true;
let analysisLines = [];
let analysisDepth = 0;
let analysisNodes = 0;
let analysisRunning = false;
let analysisDeepening = false;
let analysisHoverArrow = null;
let analysisAbort = null;
let analysisDebounce = null;
let treeMenuNode = null;
let evalBarTargetPct = 50;
let evalBarDisplayPct = 50;
let evalBarVel = 0;
let evalBarLabel = "0.00";
let evalBarWhiteAdv = true;
let evalBarInitialized = false;
let evalBarRaf = 0;
let evalBarLastTs = 0;

let selection = null;
let flipped = botSide === "w";
let mode = "play";
let editor;
let editorSource;
let editorTool = { kind: "move" };
let editorHistory = [];
let editorHistoryIndex = -1;
let editorDrag = null;
let editorHoverCell = null;
let format = "fen";
let focusedSquare = 0;
let dragSource = null;
let dragTarget = null;
let markGesture = null;
let finishMovement;
let soundEnabled = true;
let botRequest;
let botError = "";
let botWdl = null;
let bookOpen = false;
let bookReqId = 0;
let bookHoverMark = null;
let tbReader = null;
let tbSavedHandle = null;
let tbInitPromise = null;
let tbStatusMsg = "";

try {
  soundEnabled = localStorage.getItem(soundSetting) !== "off";
  bookOpen = localStorage.getItem(bookSetting) === "on";
  const savedEng = localStorage.getItem(engineSetting);
  if (savedEng !== null) {
    analysisEngineSaved = true;
    analysisEngineId = savedEng;
  }
  const savedThr = Number.parseInt(localStorage.getItem(threadsSetting) || "", 10);
  if (Number.isFinite(savedThr) && savedThr >= 1 && savedThr <= 24) {
    analysisThreads = savedThr;
  }
} catch {
  // Some browsers restrict storage for local files.
}
if ($("analysis-threads") && [...$("analysis-threads").options].some(o => Number(o.value) === analysisThreads)) {
  $("analysis-threads").value = String(analysisThreads);
}

const isBoardPlayableMode = () => mode === "play" || mode === "analysis";
const currentEntry = () => (mode === "analysis" ? analysisNode : game[cursor]);
const currentPosition = () => (mode === "editor" ? editor : currentEntry().position);
const assetPath = (side, type) => `images/${assets[type]}_${side === "w" ? "light" : "dark"}.svg`;
const humanTurn = () => (mode === "analysis" ? true : currentPosition().side !== botSide);

function botTurn() {
  return mode === "play" && cursor === game.length - 1 && currentEntry().status.result === "*" && !humanTurn();
}

function cancelBotMove() {
  botRequest?.abort();
  botRequest = undefined;
  botError = "";
}

function coordinateAction(action) {
  return analysisLib ? analysisLib.coordinateAction(action, chess) : (() => {
    let s = chess.squareName(action.from) + chess.squareName(action.to);
    if (action.lunge) s += "*";
    if (action.promote) s += `:${action.promote}`;
    return s;
  })();
}

function findCoordinateAction(position, text) {
  if (analysisLib) return analysisLib.findCoordinateAction(position, text, chess);
  for (const action of chess.legalActions(position)) {
    if (coordinateAction(action) === text) return action;
  }
  throw new Error(`Illegal action ${text}`);
}

async function requestBotMove() {
  if (!botTurn() || botRequest || botError) return;
  const request = new AbortController();
  botRequest = request;
  try {
    const response = await fetch("/api/bot", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      signal: request.signal,
      body: JSON.stringify({
        run: query.get("run"),
        checkpoint: Number(query.get("checkpoint")),
        fen: chess.fen(game[0].position),
        actions: game.slice(1).map(entry => coordinateAction(entry.action)),
      }),
    });
    const result = await response.json();
    if (botRequest !== request) return;
    if (!response.ok) throw new Error(result.error ?? "Bot request failed");
    botRequest = undefined;
    botWdl = Array.isArray(result.wdl) ? result.wdl : null;
    makeAction(findCoordinateAction(currentPosition(), result.action));
  } catch (error) {
    if (botRequest !== request) return;
    botRequest = undefined;
    botError = error.message;
    renderGame();
  }
}

async function loadArchivedGame(targetMode = "play") {
  const runParam = targetMode === "analysis" ? query.get("analyze") : query.get("review");
  const run = encodeURIComponent(runParam);
  const iteration = encodeURIComponent(query.get("iteration"));
  const number = encodeURIComponent(query.get("game"));
  try {
    const response = await fetch(`/api/runs/${run}/games/${iteration}/${number}`);
    const archive = await response.json();
    if (!response.ok) throw new Error(archive.error ?? "Game unavailable");
    let entries = chess.startGame(archive.fen ? chess.parseFEN(archive.fen) : chess.startPosition());
    for (const move of archive.actions) {
      if (entries.at(-1).status.result !== "*") break;
      entries = chess.play(entries, findCoordinateAction(entries.at(-1).position, move));
    }
    const final = entries.at(-1);
    if (final.status.result === "*") {
      if (archive.result === 0) {
        final.status = { ...final.status, result: "1/2-1/2", reason: "Self-play ply cap" };
      } else {
        final.status = { ...final.status, result: archive.result > 0 ? "1-0" : "0-1", reason: "Resignation" };
      }
    }
    if (targetMode === "analysis" && analysisLib) {
      $("analysis-description").textContent = `Iteration ${query.get("iteration")} · game ${query.get("game")} · ${archive.phase}`;
      const built = analysisLib.treeFromEntries(entries, chess);
      analysisRoot = built.root;
      analysisNode = built.root;
      analysisLines = [];
      mode = "analysis";
      render();
      triggerAnalysis();
    } else {
      $("play-description").textContent = `Iteration ${query.get("iteration")} · game ${query.get("game")} · ${archive.phase}`;
      replaceGame(entries);
      seek(0);
    }
  } catch (error) {
    $(targetMode === "analysis" ? "analysis-description" : "play-description").textContent = error.message;
  }
}

function element(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function pieceImage(side, type) {
  const image = element("img", "piece");
  image.src = assetPath(side, type);
  image.alt = "";
  image.draggable = false;
  return image;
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

function message(id, text = "", error = false) {
  const node = $(id);
  node.textContent = text;
  node.hidden = !text;
  node.classList.toggle("error", error);
}

function pressed(node, on) {
  node.setAttribute("aria-pressed", on);
}

function renderSoundToggle() {
  for (const btn of [soundToggle, $("analysis-sound-toggle")]) {
    if (!btn) continue;
    pressed(btn, soundEnabled);
    btn.title = soundEnabled ? "Mute sound effects" : "Enable sound effects";
    btn.querySelector("use").setAttribute("href", soundEnabled ? "#icon-sound" : "#icon-muted");
  }
}

function playSound(cue) {
  if (!soundEnabled) return;
  const sound = (sounds[cue] ??= new Audio(`sounds/${cue}.mp3`));
  sound.volume = 0.45;
  sound.currentTime = 0;
  void sound.play().catch(() => {});
}

function playActionSound(action) {
  if (!action) return;
  playSound(action.capture !== null && action.capture !== undefined ? "capture" : "move");
}

function createBoard() {
  for (let square = 0; square < chess.area; square++) {
    const file = chess.fileOf(square);
    const rank = chess.rankOf(square);
    const cell = element("button", "square");
    cell.type = "button";
    cell.dataset.square = square;
    cell.classList.toggle("dark", chess.isDarkSquare(square));
    cell.classList.toggle("white-territory", rank <= 2);
    cell.classList.toggle("black-territory", rank >= 7);

    const fileLabel = element("span", "coord file", chess.files[file]);
    const rankLabel = element("span", "coord rank", rank);
    fileLabel.setAttribute("aria-hidden", "true");
    rankLabel.setAttribute("aria-hidden", "true");
    cell.append(fileLabel, rankLabel);
    cells.push(cell);
    fileLabels.push(fileLabel);
    rankLabels.push(rankLabel);
  }
  orientBoard();
}

function orientBoard() {
  const order = document.createDocumentFragment();
  for (let row = 0; row < chess.rows; row++) {
    for (let column = 0; column < chess.cols; column++) {
      const rank = flipped ? row : chess.rows - 1 - row;
      const file = flipped ? chess.cols - 1 - column : column;
      const square = rank * chess.cols + file;
      const cell = cells[square];
      fileLabels[square].hidden = row !== chess.rows - 1;
      rankLabels[square].hidden = column !== 0;
      cell.classList.toggle("territory-edge-top", (!flipped && rank === 2) || (flipped && rank === 7));
      cell.classList.toggle("territory-edge-bottom", (!flipped && rank === 7) || (flipped && rank === 2));
      order.append(cell);
    }
  }
  board.append(order);
  board.setAttribute("aria-label", `Nine by ten chessboard, ${flipped ? "Black" : "White"} at the bottom`);
  renderMarks();
}

function squareCenter(square) {
  const file = chess.fileOf(square);
  const rank = chess.rankOf(square);
  return {
    x: (flipped ? chess.cols - 1 - file : file) + 0.5,
    y: (flipped ? rank : chess.rows - 1 - rank) + 0.5,
  };
}

function markKey({ from, to }) {
  return `${from}:${to}`;
}

function drawMark({ from, to, color, opacity = 0.75, width = 0.15 }, preview = false) {
  const start = squareCenter(from);
  const attrs = { opacity: preview ? 0.5 : opacity };
  let tag;
  if (from === to) {
    tag = "circle";
    Object.assign(attrs, { cx: start.x, cy: start.y, r: 0.44, fill: "none", stroke: color, "stroke-width": 0.09 });
  } else {
    tag = "path";
    const end = squareCenter(to);
    const dx = end.x - start.x;
    const dy = end.y - start.y;
    const tip = Math.max(0.25, Math.hypot(dx, dy) - 0.12);
    const half = width / 2;
    const head = width * 1.48;
    const shoulder = Math.max(0.05, tip - width * 2.2);
    Object.assign(attrs, {
      fill: color,
      transform: `translate(${start.x} ${start.y}) rotate(${(Math.atan2(dy, dx) * 180) / Math.PI})`,
      d: `M 0,${-half} H ${shoulder} V ${-head} L ${tip},0 ${shoulder},${head} V ${half} H 0 A ${half},${half} 0 0 1 0,${-half} Z`,
    });
  }
  const shape = document.createElementNS("http://www.w3.org/2000/svg", tag);
  for (const [name, value] of Object.entries(attrs)) shape.setAttribute(name, value);
  return shape;
}

function drawLungeLandingRing(sq, color, opacity) {
  const center = squareCenter(sq);
  const ring = document.createElementNS("http://www.w3.org/2000/svg", "circle");
  ring.setAttribute("cx", center.x);
  ring.setAttribute("cy", center.y);
  ring.setAttribute("r", "0.22");
  ring.setAttribute("fill", "none");
  ring.setAttribute("stroke", color);
  ring.setAttribute("stroke-width", "0.065");
  ring.setAttribute("stroke-dasharray", "0.12 0.08");
  ring.setAttribute("opacity", String(opacity));
  return ring;
}

function renderMarks() {
  const preview = markGesture?.to != null ? markGesture : null;
  const previewKey = preview ? markKey(preview) : null;
  const shapes = [];

  if (mode === "analysis" && analysisEngineId && analysisShowArrows && analysisLines.length && analysisLib) {
    const pos = currentPosition();
    const seen = new Set();
    analysisLines.forEach((line, idx) => {
      if (!line.pv?.length) return;
      const { firstAction } = analysisLib.pvUciToSan(pos, [line.pv[0]], chess, 1);
      if (!firstAction) return;
      const target = chess.targetSquare(firstAction);
      const key = `${firstAction.from}:${target}`;
      if (seen.has(key)) return;
      seen.add(key);
      const isBest = idx === 0;
      const color = isBest ? "#2e86c1" : "#589b6e";
      const opacity = isBest ? 0.68 : Math.max(0.32, 0.50 - idx * 0.06);
      const width = isBest ? 0.165 : 0.105;
      shapes.push(drawMark({ from: firstAction.from, to: target, color, opacity, width }));
      if (firstAction.lunge) {
        shapes.push(drawLungeLandingRing(firstAction.to, color, opacity + 0.1));
      }
    });
  }

  if (mode === "analysis" && analysisHoverArrow) {
    shapes.push(drawMark({
      from: analysisHoverArrow.from,
      to: analysisHoverArrow.to,
      color: "#e1ab70",
      opacity: 0.85,
      width: 0.15,
    }));
    if (analysisHoverArrow.lungeSq != null) {
      shapes.push(drawLungeLandingRing(analysisHoverArrow.lungeSq, "#e1ab70", 0.9));
    }
  }

  for (const [key, mark] of marks) {
    if (key !== previewKey) shapes.push(drawMark(mark));
  }
  if (preview) shapes.push(drawMark(preview, true));
  if (bookHoverMark) shapes.push(drawMark(bookHoverMark, true));
  markLayer.replaceChildren(...shapes);
}

function clearMarks() {
  bookHoverMark = null;
  if (!marks.size && !markGesture) {
    renderMarks();
    return;
  }
  const pointerId = markGesture?.pointerId;
  markGesture = null;
  if (pointerId !== undefined && board.hasPointerCapture(pointerId)) board.releasePointerCapture(pointerId);
  marks.clear();
  renderMarks();
}

function pointedSquare(event) {
  const cell = document.elementFromPoint(event.clientX, event.clientY)?.closest("[data-square]");
  return cell && board.contains(cell) ? Number(cell.dataset.square) : null;
}

function renderSquarePiece(cell, occupant) {
  if (cell.occupant === occupant) return;
  cell.occupant = occupant;
  cell.querySelector(".board-piece")?.remove();
  if (!occupant) return;
  const art = element("span", "board-piece");
  art.append(pieceImage(occupant.side, occupant.type));
  cell.append(art);
}

function renderBoard() {
  const position = currentPosition();
  const entry = isBoardPlayableMode() ? currentEntry() : null;
  const checkSquare = entry?.status.check ? chess.checkedRoyalSquare(position, position.side) : -1;
  const last = entry?.action;
  const targetActions = new Map();
  for (const action of selection?.moves ?? []) {
    const t = chess.targetSquare(action);
    if (!targetActions.has(t)) targetActions.set(t, action);
  }

  board.dataset.editorTool = mode === "editor" ? editorTool.kind : "";

  cells.forEach((cell, square) => {
    const occupant = position.board[square];
    const action = targetActions.get(square);
    const target = !!action;
    const playable = isBoardPlayableMode() && entry?.status.result === "*" && occupant?.side === position.side && humanTurn();
    const label = [chess.squareName(square)];
    if (occupant) label.push(`${chess.sideName(occupant.side)} ${chess.names[occupant.type]}`);
    if (action) {
      label.push(action.lunge ? "legal lunge capture" : action.capture !== null ? "legal capture" : "legal move");
    }
    cell.setAttribute("aria-label", label.join(", "));
    cell.tabIndex = square === focusedSquare ? 0 : -1;
    cell.classList.toggle("last", square === last?.to || square === last?.from);
    cell.classList.toggle("last-lunge", !!last?.lunge && square === last?.capture);
    cell.classList.toggle("check", square === checkSquare);
    cell.classList.toggle("selected", selection?.from === square);
    cell.classList.toggle("target", target);
    cell.classList.toggle("capture", target && !action.lunge && action.capture !== null);
    cell.classList.toggle("lunge", target && action.lunge);
    cell.draggable = playable;
    cell.dataset.draggable = playable;
    renderSquarePiece(cell, occupant);
  });
}

function renderPlayer(container, side) {
  const position = currentPosition();
  const name = chess.sideName(side);
  const identity = element("div", "player-name");
  const hasKing = position.board.some(p => p?.side === side && p.type === "K");
  const icon = element("span", "player-icon");
  icon.append(pieceImage(side, hasKing ? "K" : "Q"));
  identity.append(icon, element("span", "", name));

  if (side === position.side && currentEntry().status.result === "*") {
    const indicator = element("span", "turn-indicator");
    indicator.title = "Side to move";
    indicator.setAttribute("aria-hidden", "true");
    identity.append(indicator);
  }

  const capturedWrap = element("div", "captured");
  capturedWrap.setAttribute("aria-label", `${name} captures`);
  const capturedList = chess.capturedPieces(position)[side];
  const counts = new Map();
  for (const type of capturedList) counts.set(type, (counts.get(type) ?? 0) + 1);

  const enemySide = chess.opposite(side);
  for (const type of chess.pieceOrder) {
    const count = counts.get(type) ?? 0;
    if (!count) continue;
    const item = element("span", "captured-piece");
    item.title = `Captured ${chess.sideName(enemySide)} ${chess.names[type]} × ${count}`;
    item.append(pieceImage(enemySide, type));
    if (count > 1) item.append(element("span", "", count));
    capturedWrap.append(item);
  }
  if (!capturedWrap.children.length) capturedWrap.append(element("span", "captured-empty", "No captures"));

  container.replaceChildren(identity, capturedWrap);
}

function renderPlayers() {
  renderPlayer($("top-player"), flipped ? "w" : "b");
  renderPlayer($("bottom-player"), flipped ? "b" : "w");
}

function renderSelection() {
  renderBoard();
}

function renderGame() {
  const { position, status } = currentEntry();
  const ended = status.result !== "*";
  const browsing = cursor < game.length - 1;
  const winner = status.result === "1-0" ? "w" : status.result === "0-1" ? "b" : null;
  const title = winner ? `${chess.sideName(winner)} wins` : ended ? "Draw" : `${chess.sideName(position.side)} to move`;
  const wdlText = botSide && botWdl ? ` · Bot W ${Math.round(botWdl[0] * 100)}%` : "";
  const caption = ended ? status.reason : botTurn() ? (botError || "Bot thinking…")
    : status.check ? "Check" : browsing ? "Play here to branch the game" : `Move ${position.fullmove}${wdlText}`;

  const headline = element("div", "status-main");
  if (!ended || winner) headline.append(pieceImage(winner ?? position.side, "K"));
  headline.append(element("span", "", title));
  $("status").replaceChildren(headline, element("p", `status-detail${status.check && !ended ? " check-text" : ""}`, caption));
  $("counter").replaceChildren(element("strong", "", `${position.halfmove} / 150`), document.createTextNode("No capture/pawn"));
  $("draw").disabled = ended;
  $("draw").hidden = !!botSide;
  $("resign").disabled = ended || (!!botSide && !humanTurn());
  $("bot-retry").hidden = !botTurn() || !botError;

  const previouslyFocused = document.activeElement?.dataset.ply;
  const rows = document.createDocumentFragment();
  let row;
  let active;
  for (let ply = 1; ply < game.length; ply++) {
    const before = game[ply - 1].position;
    if (!row || before.side === "w") {
      row = element("div", "move-row");
      row.append(element("span", "", before.fullmove), element("span"), element("span"));
      rows.append(row);
    }
    const button = element("button", "move", game[ply].notation);
    button.dataset.ply = ply;
    button.setAttribute("aria-label", `${before.fullmove}, ${chess.sideName(before.side)}, ${game[ply].notation}`);
    if (ply === cursor) {
      button.setAttribute("aria-current", "step");
      active = button;
    }
    row.children[before.side === "w" ? 1 : 2].replaceWith(button);
  }
  const result = game.at(-1).status.result;
  if (result !== "*") rows.append(element("div", "move-result", result));
  if (!rows.children.length) rows.append(element("p", "empty-moves", "Moves will appear here."));
  moveList.replaceChildren(rows);

  if (active) {
    if (active.offsetTop < moveList.scrollTop) moveList.scrollTop = active.offsetTop;
    const bottom = active.offsetTop + active.offsetHeight;
    if (bottom > moveList.scrollTop + moveList.clientHeight) moveList.scrollTop = bottom - moveList.clientHeight;
  } else {
    moveList.scrollTop = 0;
  }
  if (previouslyFocused) moveList.querySelector(`[data-ply="${previouslyFocused}"]`)?.focus({ preventScroll: true });

  document.querySelectorAll("[data-step]").forEach(button => {
    button.disabled = ["first", "prev"].includes(button.dataset.step) ? cursor === 0 : !browsing;
  });
}

function buildTray(container, side) {
  if (container.dataset.side === side) return;
  container.dataset.side = side;

  const moveBtn = element("button", "tray-button");
  moveBtn.type = "button";
  moveBtn.dataset.tool = "move";
  moveBtn.title = "Move pieces [Esc]";
  moveBtn.setAttribute("aria-label", "Move pieces");
  moveBtn.append(svgIcon("icon-pointer"));

  const pieceBtns = chess.pieceOrder.map(type => {
    const btn = element("button", "tray-button");
    const label = `${chess.sideName(side)} ${chess.names[type]}`;
    btn.type = "button";
    btn.dataset.tool = "piece";
    btn.dataset.side = side;
    btn.dataset.type = type;
    btn.title = label;
    btn.setAttribute("aria-label", label);
    btn.append(pieceImage(side, type));
    return btn;
  });

  const trashBtn = element("button", "tray-button");
  trashBtn.type = "button";
  trashBtn.dataset.tool = "erase";
  trashBtn.title = "Delete pieces [Del]";
  trashBtn.setAttribute("aria-label", "Delete pieces");
  trashBtn.append(svgIcon("icon-trash"));

  container.replaceChildren(moveBtn, ...pieceBtns, trashBtn);
}

function renderTrays() {
  buildTray($("top-tray"), flipped ? "w" : "b");
  buildTray($("bottom-tray"), flipped ? "b" : "w");
  document.querySelectorAll(".tray-button").forEach(btn => {
    const tool = btn.dataset.tool;
    const isPressed =
      (tool === "move" && editorTool.kind === "move") ||
      (tool === "erase" && editorTool.kind === "erase") ||
      (tool === "piece" &&
        editorTool.kind === "piece" &&
        btn.dataset.side === editorTool.side &&
        btn.dataset.type === editorTool.type);
    pressed(btn, isPressed);
  });
}

function renderEditor() {
  renderTrays();
  board.dataset.editorTool = editorTool.kind;
  pressed($("editor-side-w"), editor.side === "w");
  pressed($("editor-side-b"), editor.side === "b");
  $("editor-undo").disabled = editorHistoryIndex <= 0;
  $("editor-redo").disabled = editorHistoryIndex >= editorHistory.length - 1;
}

function setEditorTool(nextTool) {
  editorTool = nextTool;
  renderEditor();
}

function pushEditorSnapshot() {
  const snapshot = chess.fen(editor);
  if (editorHistory[editorHistoryIndex] === snapshot) {
    renderEditor();
    return;
  }
  editorHistory = editorHistory.slice(0, editorHistoryIndex + 1);
  editorHistory.push(snapshot);
  editorHistoryIndex = editorHistory.length - 1;
  renderEditor();
}

function restoreEditorSnapshot(index) {
  if (index < 0 || index >= editorHistory.length) return;
  editorHistoryIndex = index;
  editor = chess.parseFEN(editorHistory[editorHistoryIndex]);
  message("editor-message");
  render();
}

function renderNotation() {
  const isFen = format === "fen";
  for (const type of ["fen", "pgn"]) {
    const tab = $(`${type}-tab`);
    tab.classList.toggle("active", format === type);
    pressed(tab, format === type);
  }
  if (isFen) {
    notationInput.value = chess.fen(currentPosition());
  } else if (mode === "analysis" && analysisLib) {
    notationInput.value = analysisLib.toBranchedPGN(analysisRoot, chess, { event: "Analysis board" });
  } else {
    notationInput.value = chess.pgn(game);
  }
  notationInput.classList.toggle("pgn", !isFen);
  $("notation-label").textContent = isFen ? "Position FEN" : "Game PGN";
  $("load-notation").textContent = `Load ${format.toUpperCase()}`;
  $("notation-help").textContent = isFen
    ? "Ten ranks (9–0, digits 1–9 = empty squares), files a–i. Accepts 2-, 4-, or 6-field FEN."
    : "Lunge: Se3*. Promotion: :B, :N, :C (plus :R, :S, :M on ranks 9/0). Mate: #, stalemate: =.";
  message("notation-message");
}

function movementGeometry(transition) {
  const { action, reverse } = transition ?? {};
  if (!action || matchMedia("(prefers-reduced-motion: reduce)").matches) return;
  const from = () => cells[action.from].querySelector(".board-piece");
  const to = () => cells[action.to].querySelector(".board-piece");
  return { start: (reverse ? to : from)()?.getBoundingClientRect(), destination: reverse ? from : to };
}

function animateMovement(movement) {
  if (!movement) return;
  const image = movement.destination();
  if (!image?.animate) return;
  const end = image.getBoundingClientRect();
  if (!end.width || !end.height) return;

  const frame = table.getBoundingClientRect();
  const start = movement.start;
  const x = start ? start.left + start.width / 2 - end.left - end.width / 2 : 0;
  const y = start ? start.top + start.height / 2 - end.top - end.height / 2 : 0;
  const distance = Math.hypot(x, y);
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
  table.append(proxy);
  image.classList.add("piece-in-transit");

  const animation = proxy.animate(
    [
      { transform: `translate(${x}px, ${y}px) scale(${scale})`, opacity: traveling ? 1 : 0.5 },
      { transform: "translate(0, 0) scale(1)", opacity: 1 },
    ],
    { duration: traveling ? Math.min(260, 145 + distance / 4) : 140, easing: "cubic-bezier(.2,.7,.3,1)", fill: "backwards" },
  );

  finishMovement = () => {
    finishMovement = undefined;
    animation.onfinish = null;
    animation.cancel();
    proxy.remove();
    image.classList.remove("piece-in-transit");
  };
  animation.onfinish = finishMovement;
}

function stopAnalysisStream(notifyServer = false) {
  clearTimeout(analysisDebounce);
  analysisDebounce = null;
  analysisAbort?.abort();
  analysisAbort = null;
  analysisRunning = false;
  analysisDeepening = false;
  analysisHoverArrow = null;
  if (notifyServer && (location.protocol === "http:" || location.protocol === "https:")) {
    fetch("/api/analyze/stop", { method: "POST" }).catch(() => {});
  }
}

function makeTreeButton(node, isMain) {
  const btn = element("button", isMain ? "move tree-move" : "tree-var-move");
  btn.type = "button";
  btn.dataset.nodeId = node.id;
  btn.append(document.createTextNode(node.notation));
  if (isMain && node.eval?.lines?.[0]) {
    btn.append(element("span", "tree-move-eval", node.eval.lines[0].display));
  }
  if (node === analysisNode) btn.setAttribute("aria-current", "step");
  btn.nodeRef = node;
  return btn;
}

function appendVariationLine(container, firstNode, asSub) {
  const span = element("span", asSub ? "sub-variation" : "variation-line");
  if (asSub) span.append(document.createTextNode("("));
  let cur = firstNode;
  let needNum = true;
  while (cur) {
    const before = cur.parent.position;
    if (before.side === "w") {
      span.append(element("span", "var-num", `${before.fullmove}.`));
    } else if (needNum) {
      span.append(element("span", "var-num", `${before.fullmove}...`));
    }
    needNum = false;
    span.append(makeTreeButton(cur, false), document.createTextNode(" "));

    if (cur !== firstNode && cur.parent.children.length > 1 && cur === cur.parent.children[0]) {
      for (const sub of cur.parent.children.slice(1)) {
        span.append(appendVariationLine(container, sub, true), document.createTextNode(" "));
        needNum = true;
      }
    }
    cur = cur.children[0] ?? null;
  }
  if (asSub) span.append(document.createTextNode(")"));
  return span;
}

function applyEvalBarFill(pct) {
  const clamped = Math.max(0, Math.min(100, pct));
  $("eval-bar-fill").style.transform = `scaleY(${(clamped / 100).toFixed(4)})`;
}

function stopEvalBarAnim() {
  if (evalBarRaf) {
    cancelAnimationFrame(evalBarRaf);
    evalBarRaf = 0;
  }
  evalBarLastTs = 0;
  evalBarVel = 0;
}

function stepEvalBar(ts) {
  const dt = evalBarLastTs ? Math.min(0.05, Math.max(0.001, (ts - evalBarLastTs) / 1000)) : 1 / 60;
  evalBarLastTs = ts;

  const omega = 7.5;
  const offset = evalBarDisplayPct - evalBarTargetPct;
  const decay = Math.exp(-omega * dt);
  const nextOffset = (offset + (evalBarVel + omega * offset) * dt) * decay;
  const nextVel = (evalBarVel - omega * (evalBarVel + omega * offset) * dt) * decay;
  evalBarDisplayPct = evalBarTargetPct + nextOffset;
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
  if (line.tb != null) return "TB";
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
  if (mode !== "analysis" || !analysisEngineId) {
    bar.hidden = true;
    stopEvalBarAnim();
    evalBarInitialized = false;
    return;
  }
  bar.hidden = false;
  bar.classList.toggle("flipped", flipped);

  let hasValue = false;
  let whitePct = 50;
  let label = "0.00";
  let whiteAdv = true;
  if (analysisNode.status.result === "1-0") {
    hasValue = true;
    whitePct = 100;
    label = "1-0";
    whiteAdv = true;
  } else if (analysisNode.status.result === "0-1") {
    hasValue = true;
    whitePct = 0;
    label = "0-1";
    whiteAdv = false;
  } else if (analysisNode.status.result === "1/2-1/2") {
    hasValue = true;
    whitePct = 50;
    label = "1/2";
    whiteAdv = true;
  } else if (analysisLines[0]) {
    const top = analysisLines[0];
    hasValue = true;
    whitePct = top.whitePct ?? 50;
    label = formatEvalBarLabel(top);
    whiteAdv = top.mate != null
      ? top.mate > 0
      : top.tb != null
        ? top.tb > 0
        : top.cp != null
          ? top.cp >= 0
          : whitePct >= 50;
  }

  if (hasValue) {
    evalBarTargetPct = whitePct;
    evalBarLabel = label;
    evalBarWhiteAdv = whiteAdv;
  } else if (!evalBarInitialized) {
    evalBarTargetPct = 50;
    evalBarLabel = "0.00";
    evalBarWhiteAdv = true;
  }

  const showAtBottom = flipped ? !evalBarWhiteAdv : evalBarWhiteAdv;
  $("eval-score-top").textContent = showAtBottom ? "" : evalBarLabel;
  $("eval-score-bottom").textContent = showAtBottom ? evalBarLabel : "";

  if (!evalBarInitialized || window.matchMedia?.("(prefers-reduced-motion: reduce)").matches) {
    stopEvalBarAnim();
    evalBarDisplayPct = evalBarTargetPct;
    evalBarInitialized = true;
    applyEvalBarFill(evalBarDisplayPct);
    return;
  }

  if ((Math.abs(evalBarTargetPct - evalBarDisplayPct) >= 0.03 || Math.abs(evalBarVel) >= 0.05) && !evalBarRaf) {
    evalBarLastTs = 0;
    evalBarRaf = requestAnimationFrame(stepEvalBar);
  }
}

function renderEnginePanel() {
  const sel = $("analysis-engine");
  if (sel.value !== analysisEngineId && [...sel.options].some(o => o.value === analysisEngineId)) {
    sel.value = analysisEngineId;
  }
  const hasEng = Boolean(analysisEngineId);
  const canDeeper = hasEng && analysisNode.status.result === "*";
  $("analysis-toolbar").hidden = false;
  $("analysis-lines").hidden = false;
  $("analysis-multipv").disabled = !hasEng;
  $("analysis-speed").disabled = !hasEng;
  $("analysis-threads").disabled = !hasEng;
  $("analysis-arrows-toggle").disabled = !hasEng;
  $("analysis-rerun").disabled = !hasEng;
  const deeperBtn = $("analysis-deeper");
  deeperBtn.disabled = !canDeeper;
  deeperBtn.textContent = analysisDeepening ? "■" : "+";
  pressed(deeperBtn, analysisDeepening);
  deeperBtn.title = analysisDeepening ? "Stop deeper evaluation" : "Continue deeper evaluation";
  deeperBtn.setAttribute("aria-label", analysisDeepening ? "Stop deeper evaluation" : "Continue deeper evaluation");

  if (!hasEng) {
    $("analysis-meta").textContent = analysisEngines.length ? "Select an engine" : "Offline (start dashboard server)";
    $("analysis-lines").replaceChildren(element("p", "pv-empty", "Select an engine above to view live MultiPV evaluation."));
    renderEvalBar();
    return;
  }

  if (analysisNode.status.result !== "*") {
    $("analysis-meta").textContent = analysisNode.status.reason || "Terminal position";
    $("analysis-lines").replaceChildren(element("p", "pv-empty", "Game over in this position."));
    renderEvalBar();
    return;
  }

  const metaParts = [];
  if (analysisDepth > 0) metaParts.push(`d=${analysisDepth}`);
  if (analysisNodes > 0) metaParts.push(`${(analysisNodes / 1000).toFixed(analysisNodes >= 10000 ? 0 : 1)}k n`);
  if (analysisRunning) metaParts.push(analysisDeepening ? "deeper…" : "running…");
  $("analysis-meta").textContent = metaParts.join(" · ") || "Ready";

  const wrap = $("analysis-lines");
  if (!analysisLines.length || !analysisLib) {
    wrap.replaceChildren(element("p", "pv-empty", analysisRunning ? "Searching…" : "Waiting for analysis…"));
    renderEvalBar();
    return;
  }

  const pos = analysisNode.position;
  const nodes = analysisLines.map((line, idx) => {
    const btn = element("button", "pv-line");
    btn.type = "button";
    const disp = line.display ?? "0.00";
    const signCls = (disp.startsWith("+") || disp.startsWith("#") || disp.startsWith("M") || disp === "TB+")
      ? "pos"
      : (disp.startsWith("-") || disp === "TB-")
        ? "neg"
        : "";
    const badge = element("span", `pv-score${signCls ? ` ${signCls}` : ""}`, disp);
    const { sanList, firstAction } = analysisLib.pvUciToSan(pos, line.pv ?? [], chess, 8);
    const movesEl = element("span", "pv-moves");
    if (sanList.length) {
      const startNum = pos.side === "w" ? `${pos.fullmove}.` : `${pos.fullmove}...`;
      const lead = element("strong", "", `${startNum}${sanList[0]}`);
      movesEl.append(lead);
      let side = pos.side;
      let fm = pos.fullmove;
      for (let i = 1; i < sanList.length; i++) {
        if (side === "w") side = "b";
        else { side = "w"; fm++; }
        const tok = side === "w" ? ` ${fm}.${sanList[i]}` : ` ${sanList[i]}`;
        movesEl.append(document.createTextNode(tok));
      }
    } else {
      movesEl.textContent = (line.pv ?? []).join(" ");
    }
    btn.append(badge, movesEl);
    if (firstAction) {
      const target = chess.targetSquare(firstAction);
      btn.addEventListener("mouseenter", () => {
        analysisHoverArrow = { from: firstAction.from, to: target, lungeSq: firstAction.lunge ? firstAction.to : null };
        renderMarks();
      });
      btn.addEventListener("mouseleave", () => {
        if (!analysisHoverArrow) return;
        analysisHoverArrow = null;
        renderMarks();
      });
      btn.addEventListener("click", () => {
        analysisHoverArrow = null;
        makeAction(firstAction);
      });
    }
    return btn;
  });
  wrap.replaceChildren(...nodes);
  renderEvalBar();
}

function renderAnalysisTree() {
  const { position, status } = analysisNode;
  const ended = status.result !== "*";
  const winner = status.result === "1-0" ? "w" : status.result === "0-1" ? "b" : null;
  const title = winner ? `${chess.sideName(winner)} wins` : ended ? "Draw" : `${chess.sideName(position.side)} to move`;
  const caption = ended ? status.reason : status.check ? "Check" : `Ply ${analysisNode.ply}${analysisLib && !analysisLib.isMainline(analysisNode) ? " · variation" : ""}`;

  const headline = element("div", "status-main");
  if (!ended || winner) headline.append(pieceImage(winner ?? position.side, "K"));
  headline.append(element("span", "", title));
  $("analysis-status").replaceChildren(headline, element("p", `status-detail${status.check && !ended ? " check-text" : ""}`, caption));
  $("analysis-counter").replaceChildren(element("strong", "", `${position.halfmove} / 150`), document.createTextNode("No capture/pawn"));

  const canPromote = Boolean(analysisNode.parent && analysisLib && !analysisLib.isMainline(analysisNode));
  const canDelete = Boolean(analysisNode.parent);
  $("analysis-promote").disabled = !canPromote;
  $("analysis-delete").disabled = !canDelete;

  const treeEl = $("analysis-tree");
  const frag = document.createDocumentFragment();
  let row = null;
  let activeEl = null;

  let cur = analysisRoot.children[0] ?? null;
  while (cur) {
    const before = cur.parent.position;
    const sid = cur.parent.children.slice(1);

    if (before.side === "w") {
      row = element("div", "move-row");
      const btn = makeTreeButton(cur, true);
      if (cur === analysisNode) activeEl = btn;
      row.append(element("span", "", before.fullmove), btn, element("span"));
      frag.append(row);

      if (sid.length) {
        row.children[2].replaceWith(element("span", "tree-ellipsis", "…"));
        row = null;
        const vbox = element("div", "variation-block");
        for (const alt of sid) vbox.append(appendVariationLine(vbox, alt, false));
        frag.append(vbox);
      }
    } else {
      const btn = makeTreeButton(cur, true);
      if (cur === analysisNode) activeEl = btn;
      if (row) {
        row.children[2].replaceWith(btn);
        row = null;
      } else {
        row = element("div", "move-row");
        row.append(element("span", "", before.fullmove), element("span", "tree-ellipsis", "…"), btn);
        frag.append(row);
        row = null;
      }
      if (sid.length) {
        const vbox = element("div", "variation-block");
        for (const alt of sid) vbox.append(appendVariationLine(vbox, alt, false));
        frag.append(vbox);
      }
    }
    cur = cur.children[0] ?? null;
  }

  const tail = analysisLib ? analysisLib.mainlineTail(analysisRoot) : analysisRoot;
  if (tail.status.result !== "*") frag.append(element("div", "move-result", tail.status.result));
  if (!frag.children.length) frag.append(element("p", "empty-moves", "Play moves on the board to build variations."));
  treeEl.replaceChildren(frag);

  const curBtn = activeEl || [...treeEl.querySelectorAll("[data-node-id]")].find(b => Number(b.dataset.nodeId) === analysisNode.id);
  if (curBtn) {
    if (curBtn.offsetTop < treeEl.scrollTop) treeEl.scrollTop = curBtn.offsetTop;
    const bottom = curBtn.offsetTop + curBtn.offsetHeight;
    if (bottom > treeEl.scrollTop + treeEl.clientHeight) treeEl.scrollTop = bottom - treeEl.clientHeight;
  } else {
    treeEl.scrollTop = 0;
  }

  document.querySelectorAll("[data-astep]").forEach(b => {
    const s = b.dataset.astep;
    b.disabled = (s === "first" || s === "prev") ? !analysisNode.parent : !analysisNode.children.length;
  });
}

function updateAnalysisTreeEval(node) {
  const btn = $("analysis-tree").querySelector(`.move-row > button[data-node-id="${node.id}"]`);
  if (!btn) return;
  const text = node.eval?.lines?.[0]?.display;
  let badge = btn.querySelector(".tree-move-eval");
  if (!text) {
    badge?.remove();
    return;
  }
  if (!badge) {
    badge = element("span", "tree-move-eval", text);
    btn.append(badge);
  } else {
    badge.textContent = text;
  }
}

function triggerAnalysis(force = false, opts = {}) {
  const deeper = Boolean(opts.deeper);
  stopAnalysisStream();
  if (mode !== "analysis" || !analysisLib) return;

  const targetNode = analysisNode;
  if (!analysisEngineId) {
    analysisLines = [];
    analysisDepth = 0;
    analysisNodes = 0;
    renderEnginePanel();
    renderMarks();
    return;
  }

  if (targetNode.status.result !== "*") {
    analysisLines = [];
    analysisDepth = 0;
    analysisNodes = 0;
    renderEnginePanel();
    renderMarks();
    return;
  }

  const cached = targetNode.eval;
  if (!force && cached && cached.engineId === analysisEngineId &&
      cached.movetime >= analysisMovetime && cached.multipv >= analysisMultiPv) {
    analysisLines = cached.lines.slice(0, analysisMultiPv);
    analysisDepth = cached.depth;
    analysisNodes = cached.nodes;
    renderEnginePanel();
    renderMarks();
    return;
  }

  let reqMovetime = analysisMovetime;
  if (deeper) {
    const prevMt = (cached && cached.engineId === analysisEngineId && cached.multipv === analysisMultiPv)
      ? (cached.movetime || analysisMovetime)
      : analysisMovetime;
    reqMovetime = Math.min(300000, Math.max(prevMt * 3, analysisMovetime * 3, 15000));
  }

  const preserveExisting = deeper && Boolean(
    cached && cached.engineId === analysisEngineId && cached.multipv === analysisMultiPv && analysisLines.length > 0
  );
  const minDepth = preserveExisting ? analysisDepth : 0;

  if (!preserveExisting) {
    analysisLines = [];
    analysisDepth = 0;
    analysisNodes = 0;
  }
  analysisRunning = true;
  analysisDeepening = deeper;
  renderEnginePanel();

  analysisDebounce = setTimeout(async () => {
    if (mode !== "analysis" || analysisNode !== targetNode || !analysisEngineId) return;
    const controller = new AbortController();
    analysisAbort = controller;
    const fen = chess.fen(analysisRoot.position);
    const actions = analysisLib.pathActions(targetNode);
    const pieceCount = targetNode.position.board.reduce((n, p) => n + (p ? 1 : 0), 0);

    try {
      const response = await fetch("/api/analyze/stream", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        signal: controller.signal,
        body: JSON.stringify({
          engine: analysisEngineId,
          fen,
          actions,
          pieceCount,
          multipv: analysisMultiPv,
          movetime: reqMovetime,
          threads: analysisThreads,
        }),
      });
      if (!response.ok || !response.body) {
        throw new Error(`HTTP ${response.status}`);
      }
      const reader = response.body.getReader();
      const decoder = new TextDecoder();
      let buf = "";

      while (true) {
        const { value, done } = await reader.read();
        if (done) break;
        if (analysisAbort !== controller) return;
        buf += decoder.decode(value, { stream: true });
        let sep;
        while ((sep = buf.indexOf("\n\n")) !== -1) {
          const chunk = buf.slice(0, sep);
          buf = buf.slice(sep + 2);
          for (const raw of chunk.split("\n")) {
            if (!raw.startsWith("data: ")) continue;
            let payload;
            try { payload = JSON.parse(raw.slice(6)); } catch { continue; }
            if (Array.isArray(payload.lines) && payload.lines.length) {
              if (!preserveExisting || (payload.depth ?? 0) > minDepth) {
                targetNode.eval = {
                  engineId: analysisEngineId,
                  multipv: analysisMultiPv,
                  movetime: reqMovetime,
                  depth: payload.depth ?? 0,
                  nodes: payload.nodes ?? 0,
                  lines: payload.lines,
                };
                if (analysisNode === targetNode && mode === "analysis") {
                  analysisLines = payload.lines;
                  analysisDepth = payload.depth ?? 0;
                  analysisNodes = payload.nodes ?? 0;
                  renderEnginePanel();
                  renderMarks();
                  updateAnalysisTreeEval(targetNode);
                }
              }
            }
            if (payload.done && analysisNode === targetNode && mode === "analysis") {
              if (preserveExisting && targetNode.eval) {
                targetNode.eval.movetime = Math.max(targetNode.eval.movetime || 0, reqMovetime);
              }
              analysisRunning = false;
              analysisDeepening = false;
              renderEnginePanel();
            }
          }
        }
      }
    } catch (err) {
      if (err?.name === "AbortError") return;
      if (analysisNode === targetNode && mode === "analysis") {
        analysisRunning = false;
        analysisDeepening = false;
        $("analysis-meta").textContent = err?.message || "Analysis error";
      }
    } finally {
      if (analysisAbort === controller) {
        analysisAbort = null;
        analysisRunning = false;
        analysisDeepening = false;
        if (analysisNode === targetNode && mode === "analysis") renderEnginePanel();
      }
    }
  }, 80);
}

function selectAnalysisNode(nextNode, transition) {
  if (!nextNode || nextNode === analysisNode) return;
  closeTreeMenu();
  analysisNode = nextNode;
  selection = null;
  render(transition);
  triggerAnalysis();
}

function openAnalysisWithRoot(root, targetNode = root, description = "") {
  cancelBotMove();
  cancelEditorDrag();
  analysisRoot = root;
  analysisNode = targetNode;
  selection = null;
  mode = "analysis";
  $("analysis-description").textContent = description;
  render();
  triggerAnalysis();
}

function openAnalysis() {
  if (mode === "analysis") return;
  cancelBotMove();
  cancelEditorDrag();
  selection = null;
  mode = "analysis";
  render();
  triggerAnalysis();
}

function closeTreeMenu() {
  treeMenuNode = null;
  $("tree-menu").hidden = true;
}

function openTreeMenu(node, x, y) {
  treeMenuNode = node;
  const menu = $("tree-menu");
  const isMain = analysisLib ? analysisLib.isMainline(node) : true;
  menu.querySelector('[data-tree-cmd="promote-main"]').disabled = isMain || !node.parent;
  menu.querySelector('[data-tree-cmd="promote-one"]').disabled = isMain || !node.parent;
  menu.querySelector('[data-tree-cmd="delete"]').disabled = !node.parent;
  menu.hidden = false;
  const vw = window.innerWidth;
  const vh = window.innerHeight;
  const rect = menu.getBoundingClientRect();
  menu.style.left = `${Math.max(8, Math.min(x, vw - rect.width - 8))}px`;
  menu.style.top = `${Math.max(8, Math.min(y, vh - rect.height - 8))}px`;
}

function render(transition) {
  clearMarks();
  closeTreeMenu();
  finishMovement?.();
  if (mode !== "analysis") stopAnalysisStream();
  const movement = movementGeometry(transition);
  const editing = mode === "editor";
  const analyzingMode = mode === "analysis";
  document.querySelector(".workspace").dataset.mode = mode;
  for (const panel of ["play", "editor", "analysis"]) {
    const active = panel === mode;
    $(`${panel}-panel`).hidden = !active;
    $(`nav-${panel}`).classList.toggle("active", active);
    pressed($(`nav-${panel}`), active);
  }
  $("top-player").hidden = editing;
  $("bottom-player").hidden = editing;
  $("top-tray").hidden = !editing;
  $("bottom-tray").hidden = !editing;
  $("pgn-tab").hidden = editing;
  $("export-states").hidden = editing;
  document.title = `MMChess 4.14 · ${editing ? "Board editor" : analyzingMode ? "Analysis board" : "Local play"}`;
  renderBoard();
  if (editing) {
    renderEditor();
    $("eval-bar").hidden = true;
  } else {
    renderPlayers();
    if (analyzingMode) {
      renderAnalysisTree();
      renderEnginePanel();
    } else {
      renderGame();
      $("eval-bar").hidden = true;
    }
  }
  renderNotation();
  renderBook();
  animateMovement(movement);
  if (botTurn()) queueMicrotask(requestBotMove);
}

function replaceGame(entries, transition) {
  cancelBotMove();
  cancelEditorDrag();
  game = entries;
  cursor = game.length - 1;
  selection = null;
  mode = "play";
  render(transition);
}

function makeAction(action, animate = true) {
  const transition = animate ? { action } : undefined;
  if (mode === "analysis" && analysisLib) {
    const nextNode = analysisLib.playMove(analysisNode, action, chess);
    analysisNode = nextNode;
    selection = null;
    render(transition);
    if (nextNode.status.result === "*") playActionSound(action);
    else playSound("game-end");
    triggerAnalysis();
    return;
  }
  replaceGame(chess.play(game.slice(0, cursor + 1), action), transition);
  if (currentEntry().status.result === "*") playActionSound(action);
  else playSound("game-end");
}

function selectSource(from, toggle = false) {
  if (toggle && selection && selection.from === from) selection = null;
  else selection = { from, moves: [...chess.legalActions(currentPosition(), { from })] };
  renderSelection();
}

function focusSquare(square, focus = true) {
  cells[focusedSquare].tabIndex = -1;
  focusedSquare = square;
  cells[square].tabIndex = 0;
  if (focus) cells[square].focus({ preventScroll: true });
}

function playTarget(square, animate = true) {
  const choices = selection?.moves.filter(action => chess.targetSquare(action) === square) ?? [];
  if (!choices.length) return false;
  if (choices.length === 1) makeAction(choices[0], animate);
  else showPromotion(choices, animate);
  return true;
}

function showPromotion(choices, animate) {
  const dialog = $("promotion-dialog");
  const position = currentPosition();
  const { to } = choices[0];
  const side = position.side;
  $("promotion-title").textContent = `Promote pawn on ${chess.squareName(to)}?`;

  const ordered = [
    ...choices.filter(action => action.promote),
    ...choices.filter(action => !action.promote),
  ];
  const options = $("promotion-options");
  options.classList.toggle("six", ordered.length > 4);
  options.classList.toggle("seven", ordered.length === 7);

  const buttons = ordered.map(action => {
    const type = action.promote ?? "P";
    const label = action.promote ? chess.names[action.promote] : "Keep Pawn";
    const button = element("button", `button${action.promote ? " primary" : ""}`);
    button.append(pieceImage(side, type), element("span", "", label));
    button.addEventListener("click", () => {
      dialog.close();
      makeAction(action, animate);
      focusSquare(to);
    });
    return button;
  });

  options.replaceChildren(...buttons);
  dialog.showModal();
}

function setEditorPosition(position, recordHistory = true) {
  editor = position;
  message("editor-message");
  if (recordHistory) pushEditorSnapshot();
  render();
}

function applyEditorSquare(square, occupant) {
  const prev = editor.board[square];
  if (prev === occupant || (prev && occupant && prev.side === occupant.side && prev.type === occupant.type)) {
    return false;
  }
  editor.board[square] = occupant;
  editor.halfmove = 0;
  message("editor-message");
  renderSquarePiece(cells[square], occupant);
  renderNotation();
  return true;
}

function openEditor() {
  if (mode === "editor") return;
  cancelBotMove();
  if (editorSource !== currentEntry().position) {
    editorSource = currentEntry().position;
    editor = chess.parseFEN(chess.fen(editorSource));
    editorHistory = [chess.fen(editor)];
    editorHistoryIndex = 0;
    editorTool = { kind: "move" };
    message("editor-message");
  }
  selection = null;
  format = "fen";
  mode = "editor";
  render();
}

function seek(index) {
  const next = Math.max(0, Math.min(index, game.length - 1));
  if (next === cursor) return;
  cancelBotMove();
  const after = game[Math.max(next, cursor)];
  const transition = Math.abs(next - cursor) === 1
    ? { action: after.action, reverse: next < cursor }
    : undefined;
  cursor = next;
  selection = null;
  render(transition);
  if (transition) playActionSound(after.action);
}

// ---------------------------------------------------------------------------
// Editor pointer gestures (drag from trays, move/fling-delete, sweep paint)
// ---------------------------------------------------------------------------
function highlightEditorHover(cell) {
  if (editorHoverCell === cell) return;
  editorHoverCell?.classList.remove("drag-over");
  editorHoverCell = cell;
  editorHoverCell?.classList.add("drag-over");
}

function createDragGhost(side, type, clientX, clientY) {
  const rect = cells[0].getBoundingClientRect();
  const size = Math.max(36, rect.width * 0.96);
  const ghost = element("div", "drag-ghost");
  ghost.style.width = `${size}px`;
  ghost.style.height = `${size}px`;
  ghost.style.left = `${clientX}px`;
  ghost.style.top = `${clientY}px`;
  ghost.append(pieceImage(side, type));
  document.body.append(ghost);
  return ghost;
}

function cancelEditorDrag() {
  if (!editorDrag) return;
  if (editorDrag.mode === "move" && editorDrag.fromSquare !== undefined) {
    cells[editorDrag.fromSquare].querySelector(".board-piece")?.classList.remove("piece-in-transit");
  }
  editorDrag.ghost?.remove();
  board.classList.remove("editor-dragging");
  highlightEditorHover(null);
  editorDrag = null;
}

function handleTrayPointerDown(event) {
  if (mode !== "editor" || event.button !== 0 || editorDrag) return;
  const button = event.target.closest(".tray-button");
  if (!button) return;
  const tool = button.dataset.tool;
  if (tool === "move") {
    setEditorTool({ kind: "move" });
    return;
  }
  if (tool === "erase") {
    setEditorTool({ kind: "erase" });
    return;
  }
  if (tool === "piece") {
    event.preventDefault();
    editorDrag = {
      pointerId: event.pointerId,
      mode: "tray",
      side: button.dataset.side,
      type: button.dataset.type,
      startX: event.clientX,
      startY: event.clientY,
      active: false,
      ghost: null,
    };
  }
}

$("top-tray").addEventListener("pointerdown", handleTrayPointerDown);
$("bottom-tray").addEventListener("pointerdown", handleTrayPointerDown);

board.addEventListener("pointerdown", event => {
  if (mode === "editor") {
    if (event.button !== 0 || editorDrag) return;
    const cell = event.target.closest("[data-square]");
    if (!cell) return;
    event.preventDefault();
    const sq = Number(cell.dataset.square);
    focusSquare(sq, false);

    if (editorTool.kind === "move") {
      const occupant = editor.board[sq];
      if (!occupant) return;
      editorDrag = {
        pointerId: event.pointerId,
        mode: "move",
        fromSquare: sq,
        occupant,
        startX: event.clientX,
        startY: event.clientY,
        active: false,
        ghost: null,
      };
      return;
    }

    if (editorTool.kind === "piece") {
      const existing = editor.board[sq];
      const same = existing && existing.side === editorTool.side && existing.type === editorTool.type;
      const sweepAction = same ? "erase" : "place";
      const occupant = sweepAction === "place" ? chess.piece(editorTool.side, editorTool.type) : null;
      const changed = applyEditorSquare(sq, occupant);
      editorDrag = {
        pointerId: event.pointerId,
        mode: "sweep",
        sweepAction,
        side: editorTool.side,
        type: editorTool.type,
        lastSq: sq,
        changed,
      };
      return;
    }

    if (editorTool.kind === "erase") {
      const changed = applyEditorSquare(sq, null);
      editorDrag = {
        pointerId: event.pointerId,
        mode: "sweep",
        sweepAction: "erase",
        lastSq: sq,
        changed,
      };
    }
    return;
  }

  if (!isBoardPlayableMode() || event.button !== 2 || markGesture || dragSource) return;
  const cell = event.target.closest("[data-square]");
  if (!cell) return;
  event.preventDefault();
  board.setPointerCapture(event.pointerId);
  const from = Number(cell.dataset.square);
  const red = event.shiftKey || event.ctrlKey;
  const blue = event.altKey || event.metaKey || event.getModifierState?.("AltGraph");
  const color = markColors[(red ? 1 : 0) + (blue ? 2 : 0)];
  markGesture = { from, to: from, color, pointerId: event.pointerId };
  renderMarks();
});

document.addEventListener("pointermove", event => {
  if (!editorDrag || editorDrag.pointerId !== event.pointerId) return;

  if (editorDrag.mode === "tray" || editorDrag.mode === "move") {
    if (!editorDrag.active) {
      if (Math.hypot(event.clientX - editorDrag.startX, event.clientY - editorDrag.startY) <= 4) return;
      editorDrag.active = true;
      const side = editorDrag.mode === "tray" ? editorDrag.side : editorDrag.occupant.side;
      const type = editorDrag.mode === "tray" ? editorDrag.type : editorDrag.occupant.type;
      editorDrag.ghost = createDragGhost(side, type, event.clientX, event.clientY);
      if (editorDrag.mode === "move") {
        cells[editorDrag.fromSquare].querySelector(".board-piece")?.classList.add("piece-in-transit");
        board.classList.add("editor-dragging");
      }
    }
    editorDrag.ghost.style.left = `${event.clientX}px`;
    editorDrag.ghost.style.top = `${event.clientY}px`;
    const hoverSq = pointedSquare(event);
    highlightEditorHover(hoverSq !== null ? cells[hoverSq] : null);
    return;
  }

  if (editorDrag.mode === "sweep") {
    const hoverSq = pointedSquare(event);
    if (hoverSq === null || hoverSq === editorDrag.lastSq) return;
    editorDrag.lastSq = hoverSq;
    const occupant = editorDrag.sweepAction === "place" ? chess.piece(editorDrag.side, editorDrag.type) : null;
    if (applyEditorSquare(hoverSq, occupant)) editorDrag.changed = true;
  }
});

document.addEventListener("pointerup", event => {
  if (!editorDrag || editorDrag.pointerId !== event.pointerId) return;
  const drag = editorDrag;
  cancelEditorDrag();

  if (drag.mode === "tray") {
    if (!drag.active) {
      setEditorTool({ kind: "piece", side: drag.side, type: drag.type });
      return;
    }
    const dest = pointedSquare(event);
    if (dest !== null && applyEditorSquare(dest, chess.piece(drag.side, drag.type))) {
      pushEditorSnapshot();
    }
    return;
  }

  if (drag.mode === "move") {
    if (!drag.active) return;
    const dest = pointedSquare(event);
    if (dest === null) {
      if (applyEditorSquare(drag.fromSquare, null)) pushEditorSnapshot();
    } else if (dest !== drag.fromSquare) {
      editor.board[drag.fromSquare] = null;
      editor.board[dest] = drag.occupant;
      editor.halfmove = 0;
      message("editor-message");
      renderSquarePiece(cells[drag.fromSquare], null);
      renderSquarePiece(cells[dest], drag.occupant);
      renderNotation();
      pushEditorSnapshot();
    }
    return;
  }

  if (drag.mode === "sweep" && drag.changed) {
    pushEditorSnapshot();
  }
});

document.addEventListener("pointercancel", event => {
  if (editorDrag?.pointerId === event.pointerId) {
    const changed = editorDrag.mode === "sweep" && editorDrag.changed;
    cancelEditorDrag();
    if (changed) pushEditorSnapshot();
  }
});

board.addEventListener("click", event => {
  if (!isBoardPlayableMode()) return;
  const cell = event.target.closest("[data-square]");
  if (!cell || event.button !== 0) return;
  const square = Number(cell.dataset.square);
  focusSquare(square, false);
  const position = currentPosition();
  if (position.board[square]) clearMarks();
  if (currentEntry().status.result !== "*" || !humanTurn() || playTarget(square)) return;
  if (position.board[square]?.side === position.side) selectSource(square, true);
  else {
    selection = null;
    renderSelection();
  }
});

board.addEventListener("contextmenu", event => {
  event.preventDefault();
  const cell = event.target.closest("[data-square]");
  if (mode === "editor" && cell && applyEditorSquare(Number(cell.dataset.square), null)) {
    pushEditorSnapshot();
  }
});

board.addEventListener("pointermove", event => {
  if (markGesture?.pointerId !== event.pointerId) return;
  const to = pointedSquare(event);
  if (to === markGesture.to) return;
  markGesture.to = to;
  renderMarks();
});

board.addEventListener("pointerup", event => {
  if (markGesture?.pointerId !== event.pointerId) return;
  const { from, color } = markGesture;
  const to = pointedSquare(event);
  markGesture = null;
  if (to !== null) {
    const mark = { from, to, color };
    const key = markKey(mark);
    if (marks.get(key)?.color === color) marks.delete(key);
    else marks.set(key, mark);
  }
  renderMarks();
});

for (const type of ["pointercancel", "lostpointercapture"]) {
  board.addEventListener(type, event => {
    if (markGesture?.pointerId !== event.pointerId) return;
    markGesture = null;
    renderMarks();
  });
}

board.addEventListener("keydown", event => {
  const directions = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, 1], ArrowDown: [0, -1] };
  const direction = directions[event.key];
  const cell = event.target.closest("[data-square]");
  if (!direction || !cell) return;
  event.preventDefault();
  const square = Number(cell.dataset.square);
  const orientation = flipped ? -1 : 1;
  const file = chess.fileOf(square) + direction[0] * orientation;
  const rank = chess.rankOf(square) + direction[1] * orientation;
  if (file >= 0 && file < chess.cols && rank >= 0 && rank < chess.rows) focusSquare(rank * chess.cols + file);
});

table.addEventListener("dragstart", event => {
  if (!isBoardPlayableMode() || markGesture) {
    event.preventDefault();
    return;
  }
  const cell = event.target.closest('.square[data-draggable="true"]');
  if (!cell) return;
  clearMarks();
  finishMovement?.();
  const from = Number(cell.dataset.square);
  dragSource = from;
  selectSource(from);
  event.dataTransfer.effectAllowed = "move";
  event.dataTransfer.setData("text/plain", chess.squareName(from));
  const preview = cell.querySelector(".board-piece");
  const { width, height } = preview.getBoundingClientRect();
  event.dataTransfer.setDragImage(preview, width / 2, height / 2);
});

function highlightDrag(cell) {
  if (dragTarget === cell) return;
  dragTarget?.classList.remove("drag-over");
  dragTarget = cell;
  dragTarget?.classList.add("drag-over");
}

board.addEventListener("dragover", event => {
  if (!isBoardPlayableMode()) return;
  const cell = event.target.closest(".target");
  highlightDrag(dragSource !== null ? cell : null);
  if (dragSource !== null && cell) {
    event.preventDefault();
    event.dataTransfer.dropEffect = "move";
  }
});

board.addEventListener("dragleave", event => {
  if (isBoardPlayableMode() && !board.contains(event.relatedTarget)) highlightDrag(null);
});

board.addEventListener("drop", event => {
  if (!isBoardPlayableMode() || dragSource === null) return;
  event.preventDefault();
  const cell = event.target.closest("[data-square]");
  highlightDrag(null);
  dragSource = null;
  if (cell) playTarget(Number(cell.dataset.square), false);
});

document.addEventListener("dragend", () => {
  dragSource = null;
  highlightDrag(null);
});

$("nav-editor").addEventListener("click", openEditor);
$("nav-analysis").addEventListener("click", openAnalysis);
$("nav-play").addEventListener("click", () => {
  if (mode === "play") return;
  cancelEditorDrag();
  mode = "play";
  render();
});

$("new-game").addEventListener("click", () => {
  const dialog = $("new-game-dialog");
  dialog.returnValue = "";
  dialog.showModal();
});
$("new-game-dialog").addEventListener("close", event => {
  if (event.target.returnValue !== "start") return;
  replaceGame(chess.startGame(chess.startPosition()));
});

$("bot-retry").addEventListener("click", () => {
  botError = "";
  renderGame();
  requestBotMove();
});

$("draw").addEventListener("click", () => {
  const dialog = $("draw-dialog");
  dialog.returnValue = "";
  dialog.showModal();
});
$("draw-dialog").addEventListener("close", event => {
  if (event.target.returnValue !== "draw") return;
  replaceGame(chess.agreeDraw(game.slice(0, cursor + 1)));
  playSound("game-end");
});

$("resign").addEventListener("click", () => {
  const side = chess.sideName(currentPosition().side);
  const opp = chess.sideName(chess.opposite(currentPosition().side));
  $("resign-title").textContent = `Resign as ${side}?`;
  $("resign-copy").textContent = `${side} resigns and ${opp} wins.`;
  const dialog = $("resign-dialog");
  dialog.returnValue = "";
  dialog.showModal();
});
$("resign-dialog").addEventListener("close", event => {
  if (event.target.returnValue !== "resign") return;
  replaceGame(chess.resign(game.slice(0, cursor + 1)));
  playSound("game-end");
});

function toggleSound() {
  soundEnabled = !soundEnabled;
  if (!soundEnabled) Object.values(sounds).forEach(sound => sound.pause());
  try {
    localStorage.setItem(soundSetting, soundEnabled ? "on" : "off");
  } catch {
    // The toggle still works for the current page.
  }
  renderSoundToggle();
}

soundToggle.addEventListener("click", toggleSound);
$("analysis-sound-toggle").addEventListener("click", toggleSound);

function flipBoard() {
  finishMovement?.();
  flipped = !flipped;
  orientBoard();
  if (mode === "editor") renderTrays();
  else renderPlayers();
  renderEvalBar();
}

document.querySelectorAll(".flip").forEach(button => button.addEventListener("click", flipBoard));

document.querySelector(".history-controls").addEventListener("click", event => {
  const step = event.target.closest("[data-step]")?.dataset.step;
  if (step) seek({ first: 0, prev: cursor - 1, next: cursor + 1, last: game.length - 1 }[step]);
});

moveList.addEventListener("click", event => {
  const ply = event.target.closest("[data-ply]")?.dataset.ply;
  if (ply) seek(Number(ply));
});

document.addEventListener("keydown", event => {
  if (event.defaultPrevented || event.target.closest?.("textarea, input, select, dialog")) return;
  if (mode === "play") {
    if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
      event.preventDefault();
      seek(cursor + (event.key === "ArrowLeft" ? -1 : 1));
    } else if (event.key.toLowerCase() === "b" && !event.ctrlKey && !event.metaKey && !event.altKey) {
      toggleBook();
    }
    if (event.key === "Escape" && selection) {
      selection = null;
      renderSelection();
    }
    return;
  }

  if (mode === "analysis") {
    if (event.key === "Home" || (event.shiftKey && event.key === "ArrowLeft")) {
      event.preventDefault();
      selectAnalysisNode(analysisRoot);
    } else if (event.key === "End" || (event.shiftKey && event.key === "ArrowRight")) {
      event.preventDefault();
      let cur = analysisNode;
      while (cur.children.length) cur = cur.children[0];
      selectAnalysisNode(cur);
    } else if (event.key === "ArrowLeft") {
      event.preventDefault();
      if (analysisNode.parent) {
        selectAnalysisNode(analysisNode.parent, { action: analysisNode.action, reverse: true });
      }
    } else if (event.key === "ArrowRight") {
      event.preventDefault();
      if (analysisNode.children[0]) {
        selectAnalysisNode(analysisNode.children[0], { action: analysisNode.children[0].action });
      }
    } else if ((event.key === "ArrowUp" || event.key === "ArrowDown") && analysisLib) {
      event.preventDefault();
      const sib = analysisLib.siblingCycle(analysisNode, event.key === "ArrowUp" ? -1 : 1);
      if (sib) selectAnalysisNode(sib);
      else if (event.key === "ArrowUp" && analysisNode.parent) selectAnalysisNode(analysisNode.parent);
      else if (event.key === "ArrowDown" && analysisNode.children[0]) selectAnalysisNode(analysisNode.children[0]);
    } else if (event.key.toLowerCase() === "b" && !event.ctrlKey && !event.metaKey && !event.altKey) {
      toggleBook();
    } else if (event.key.toLowerCase() === "f" && !event.ctrlKey && !event.metaKey && !event.altKey) {
      flipBoard();
    } else if (event.key === "Escape") {
      closeTreeMenu();
      if (selection) {
        selection = null;
        renderSelection();
      }
    }
    return;
  }

  if (mode === "editor") {
    if (event.key === "Escape") {
      setEditorTool({ kind: "move" });
    } else if (event.key === "Delete" || event.key === "Backspace") {
      event.preventDefault();
      setEditorTool({ kind: "erase" });
    } else if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "z") {
      event.preventDefault();
      if (event.shiftKey) restoreEditorSnapshot(editorHistoryIndex + 1);
      else restoreEditorSnapshot(editorHistoryIndex - 1);
    } else if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "y") {
      event.preventDefault();
      restoreEditorSnapshot(editorHistoryIndex + 1);
    } else if (event.key.toLowerCase() === "f" && !event.ctrlKey && !event.metaKey && !event.altKey) {
      flipBoard();
    }
  }
});

for (const side of ["w", "b"]) {
  $(`editor-side-${side}`).addEventListener("click", () => {
    if (editor.side === side) return;
    editor.side = side;
    message("editor-message");
    pushEditorSnapshot();
    renderNotation();
  });
}

$("reset-editor").addEventListener("click", () => setEditorPosition(chess.startPosition()));
$("clear-editor").addEventListener("click", () => setEditorPosition(chess.emptyPosition()));
$("royals-editor").addEventListener("click", () => setEditorPosition(chess.parseFEN(royalsOnlyFEN)));
$("editor-undo").addEventListener("click", () => restoreEditorSnapshot(editorHistoryIndex - 1));
$("editor-redo").addEventListener("click", () => restoreEditorSnapshot(editorHistoryIndex + 1));

$("play-position").addEventListener("click", () => {
  try {
    replaceGame(chess.startGame(chess.parseFEN(chess.fen(editor))));
  } catch (error) {
    message("editor-message", error.message, true);
  }
});

$("analyze-game").addEventListener("click", () => {
  if (!analysisLib) return;
  const built = analysisLib.treeFromEntries(game, chess);
  const target = built.nodes[cursor] ?? built.root;
  openAnalysisWithRoot(built.root, target, "");
});

$("analyze-position").addEventListener("click", () => {
  if (!analysisLib) return;
  try {
    const pos = chess.parseFEN(chess.fen(editor));
    const root = analysisLib.createTree(pos, chess);
    openAnalysisWithRoot(root, root, "Analyzing edited position.");
  } catch (error) {
    message("editor-message", error.message, true);
  }
});

$("reset-analysis").addEventListener("click", () => {
  if (!analysisLib) return;
  const root = analysisLib.createTree(chess.startPosition(), chess);
  openAnalysisWithRoot(root, root, "");
});

$("analysis-engine").addEventListener("change", event => {
  analysisEngineId = event.target.value;
  try { localStorage.setItem(engineSetting, analysisEngineId); } catch {}
  triggerAnalysis(true);
});
$("analysis-multipv").addEventListener("change", event => {
  analysisMultiPv = Number(event.target.value) || 3;
  triggerAnalysis(true);
});
$("analysis-speed").addEventListener("change", event => {
  analysisMovetime = Number(event.target.value) || 8000;
  triggerAnalysis(true);
});
$("analysis-threads").addEventListener("change", event => {
  const val = Number.parseInt(event.target.value, 10);
  analysisThreads = (Number.isFinite(val) && val >= 1 && val <= 24) ? val : 8;
  try { localStorage.setItem(threadsSetting, String(analysisThreads)); } catch {}
  triggerAnalysis(true);
});
$("analysis-arrows-toggle").addEventListener("click", () => {
  analysisShowArrows = !analysisShowArrows;
  pressed($("analysis-arrows-toggle"), analysisShowArrows);
  renderMarks();
});
$("analysis-rerun").addEventListener("click", () => triggerAnalysis(true));
$("analysis-deeper").addEventListener("click", () => {
  if (!analysisEngineId || analysisNode.status.result !== "*") return;
  if (analysisDeepening) {
    stopAnalysisStream(true);
    renderEnginePanel();
  } else {
    triggerAnalysis(true, { deeper: true });
  }
});

$("analysis-panel").querySelector(".history-controls").addEventListener("click", event => {
  const step = event.target.closest("[data-astep]")?.dataset.astep;
  if (!step) return;
  if (step === "first") selectAnalysisNode(analysisRoot);
  else if (step === "prev" && analysisNode.parent) selectAnalysisNode(analysisNode.parent, { action: analysisNode.action, reverse: true });
  else if (step === "next" && analysisNode.children[0]) selectAnalysisNode(analysisNode.children[0], { action: analysisNode.children[0].action });
  else if (step === "last") {
    let cur = analysisNode;
    while (cur.children.length) cur = cur.children[0];
    selectAnalysisNode(cur);
  }
});

$("analysis-tree").addEventListener("click", event => {
  const btn = event.target.closest("[data-node-id]");
  if (btn?.nodeRef) selectAnalysisNode(btn.nodeRef);
});
$("analysis-tree").addEventListener("contextmenu", event => {
  const btn = event.target.closest("[data-node-id]");
  if (!btn?.nodeRef) return;
  event.preventDefault();
  openTreeMenu(btn.nodeRef, event.clientX, event.clientY);
});
$("analysis-promote").addEventListener("click", () => {
  if (!analysisLib || !analysisNode.parent) return;
  analysisLib.promoteToMainline(analysisNode);
  render();
});
$("analysis-delete").addEventListener("click", () => {
  if (!analysisLib || !analysisNode.parent) return;
  const next = analysisLib.deleteFromHere(analysisNode);
  analysisNode = next;
  render();
  triggerAnalysis();
});
$("analysis-book-toggle").addEventListener("click", () => toggleBook());

$("tree-menu").addEventListener("click", event => {
  const cmd = event.target.closest("[data-tree-cmd]")?.dataset.treeCmd;
  const target = treeMenuNode;
  closeTreeMenu();
  if (!cmd || !target || !analysisLib) return;
  if (cmd === "promote-main") {
    analysisLib.promoteToMainline(target);
    render();
  } else if (cmd === "promote-one") {
    analysisLib.promoteOneLevel(target);
    render();
  } else if (cmd === "delete") {
    let inSubtree = false;
    for (let c = analysisNode; c; c = c.parent) {
      if (c === target) { inSubtree = true; break; }
    }
    const fallback = analysisLib.deleteFromHere(target);
    if (inSubtree) analysisNode = fallback;
    render();
    triggerAnalysis();
  } else if (cmd === "copy-fen") {
    void navigator.clipboard?.writeText(chess.fen(target.position)).catch(() => {});
  }
});
document.addEventListener("click", event => {
  if (!$("tree-menu").hidden && !event.target.closest("#tree-menu")) closeTreeMenu();
});

for (const type of ["fen", "pgn"]) {
  $(`${type}-tab`).addEventListener("click", () => {
    if (format === type) return;
    format = type;
    renderNotation();
  });
}

function loadNotation() {
  try {
    if (format === "pgn") {
      const entries = chess.parsePGN(notationInput.value);
      if (mode === "analysis" && analysisLib) {
        const built = analysisLib.treeFromEntries(entries, chess);
        openAnalysisWithRoot(built.root, built.tail, "Loaded from PGN.");
      } else {
        replaceGame(entries);
      }
    } else {
      const position = chess.parseFEN(notationInput.value);
      if (mode === "editor") setEditorPosition(position);
      else if (mode === "analysis" && analysisLib) {
        const root = analysisLib.createTree(position, chess);
        openAnalysisWithRoot(root, root, "Loaded from FEN.");
      } else replaceGame(chess.startGame(position));
    }
    message("notation-message", `${format.toUpperCase()} loaded.`);
  } catch (error) {
    message("notation-message", error.message, true);
  }
}

$("load-notation").addEventListener("click", loadNotation);
notationInput.addEventListener("keydown", event => {
  if (event.key === "Enter" && (event.ctrlKey || event.metaKey)) loadNotation();
});

$("copy-notation").addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(notationInput.value);
    message("notation-message", `${format.toUpperCase()} copied.`);
  } catch {
    notationInput.focus();
    notationInput.select();
    if (document.execCommand("copy")) message("notation-message", `${format.toUpperCase()} copied.`);
    else message("notation-message", "Text selected. Use your keyboard to copy it.");
  }
});

function downloadText(filename, text) {
  const blob = new Blob([text], { type: "application/x-chess-pgn;charset=utf-8" });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = filename;
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

$("export-states").addEventListener("click", () => {
  const run = query.get("review") ?? query.get("run");
  const event = reviewing
    ? `${run} iter ${query.get("iteration")} game ${query.get("game")}`
    : botSide
      ? `Play vs bot (${run} ckpt ${query.get("checkpoint")})`
      : "Local play";
  const white = botSide === "w" ? `Bot (${run} ckpt ${query.get("checkpoint")})` : "White";
  const black = botSide === "b" ? `Bot (${run} ckpt ${query.get("checkpoint")})` : "Black";
  const filename = reviewing
    ? `${run}-iter${query.get("iteration")}-game${query.get("game")}-states.pgn`
    : "mmchess-4.14-states.pgn";
  downloadText(filename, chess.pgn(game, { annotateFEN: true, event, white, black }));
  message("notation-message", "Board states PGN exported.");
});

createBoard();
renderSoundToggle();
const trainingLink = $("training-dashboard");
const trainingRun = query.get("run") ?? query.get("review") ?? query.get("analyze");
if (trainingRun) {
  trainingLink.href = "/?" + new URLSearchParams({ run: trainingRun });
  trainingLink.hidden = false;
} else if (location.protocol === "http:" || location.protocol === "https:") {
  fetch("/api/runs")
    .then(response => {
      trainingLink.hidden = !response.ok || !response.headers.get("content-type")?.includes("application/json");
    })
    .catch(() => {});
}
if (location.protocol === "http:" || location.protocol === "https:") {
  fetch("/api/engines")
    .then(r => (r.ok && r.headers.get("content-type")?.includes("application/json") ? r.json() : []))
    .then(list => {
      if (!Array.isArray(list) || !list.length) return;
      analysisEngines = list;
      const sel = $("analysis-engine");
      const groups = new Map();
      for (const eng of list) {
        const opt = new Option(eng.label, eng.id);
        if (eng.group) {
          if (!groups.has(eng.group)) {
            const og = document.createElement("optgroup");
            og.label = eng.group;
            groups.set(eng.group, og);
            sel.append(og);
          }
          groups.get(eng.group).append(opt);
        } else {
          sel.append(opt);
        }
      }
      if (analysisEngineId && list.some(e => e.id === analysisEngineId)) {
        sel.value = analysisEngineId;
      } else if (analysisEngineSaved && analysisEngineId === "") {
        sel.value = "";
      } else {
        analysisEngineId = list[0].id;
        sel.value = analysisEngineId;
      }
      if (mode === "analysis") {
        renderEnginePanel();
        triggerAnalysis();
      }
    })
    .catch(() => {});
}
if (botSide) {
  $("play-title").textContent = "Play vs bot";
  $("play-description").textContent = `You play ${chess.sideName(chess.opposite(botSide))} · checkpoint ${query.get("checkpoint")}`;
} else if (reviewing) {
  $("play-title").textContent = "Game review";
  $("play-description").textContent = "Loading archived game…";
}
if (analyzing) {
  mode = "analysis";
  $("analysis-description").textContent = "Loading archived game…";
  render();
  loadArchivedGame("analysis");
} else if (query.get("mode") === "editor") {
  openEditor();
} else {
  render();
}
if (reviewing) loadArchivedGame("play");

async function initTablebaseSource() {
  if (!tb || tbReader) return;
  if (location.protocol === "http:" || location.protocol === "https:") {
    const httpSrc = new tb.HttpRelativeSource("tablebases/");
    if (await httpSrc.detect()) {
      tbReader = new tb.TablebaseReader(httpSrc);
      tbStatusMsg = "";
      return;
    }
  }
  const saved = await tb.loadSavedDirHandle();
  if (saved) {
    try {
      const perm = await saved.queryPermission?.({ mode: "read" });
      if (perm === "granted") {
        const src = await tb.openDirHandleSource(saved);
        if (src.fileCount > 0) {
          tbReader = new tb.TablebaseReader(src);
          tbSavedHandle = null;
          tbStatusMsg = "";
          return;
        }
      }
      tbSavedHandle = saved;
    } catch {
      tbSavedHandle = null;
    }
  }
}

function setBookMessage(text, actions = []) {
  const box = element("div", "book-empty");
  box.append(element("p", "", text));
  if (actions.length) {
    const row = element("div", "book-actions");
    row.append(...actions);
    box.append(row);
  }
  $("book-body").replaceChildren(box);
}

async function chooseTablebaseFolder() {
  if (!tb) return;
  const canPicker =
    typeof window.showDirectoryPicker === "function" &&
    (location.protocol === "https:" || location.hostname === "localhost" || location.hostname === "127.0.0.1");
  if (canPicker) {
    try {
      const handle = await window.showDirectoryPicker({ mode: "read" });
      const src = await tb.openDirHandleSource(handle);
      if (src.fileCount > 0) {
        await tb.saveDirHandle(handle);
        tbReader = new tb.TablebaseReader(src);
        tbSavedHandle = null;
        tbStatusMsg = "";
        renderBook();
        return;
      }
      tbStatusMsg = "No .mmtb tablebase files found in that folder.";
      renderBook();
      return;
    } catch (err) {
      if (err?.name === "AbortError") return;
    }
  }
  $("tb-folder-input").click();
}

async function reconnectSavedFolder() {
  if (!tb || !tbSavedHandle) return;
  try {
    const perm = await tbSavedHandle.requestPermission?.({ mode: "read" });
    if (perm !== "granted") return;
    const src = await tb.openDirHandleSource(tbSavedHandle);
    if (src.fileCount > 0) {
      tbReader = new tb.TablebaseReader(src);
      tbSavedHandle = null;
      tbStatusMsg = "";
      renderBook();
    } else {
      tbStatusMsg = "Saved folder has no .mmtb files.";
      renderBook();
    }
  } catch {
    chooseTablebaseFolder();
  }
}

function toggleBook(forceState) {
  bookOpen = typeof forceState === "boolean" ? forceState : !bookOpen;
  try {
    localStorage.setItem(bookSetting, bookOpen ? "on" : "off");
  } catch {
    // Ignore storage restriction on file://.
  }
  renderBook();
}

async function renderBook() {
  const sidebar = document.querySelector(".sidebar");
  const toggleBtn = $("book-toggle");
  const aToggleBtn = $("analysis-book-toggle");
  const card = $("book-card");
  const summaryEl = $("book-summary");
  const bodyEl = $("book-body");
  const show = isBoardPlayableMode() && bookOpen;

  const targetHost = mode === "analysis" ? $("analysis-game-body") : $("play-panel").querySelector(".game-body");
  if (targetHost && card.parentElement !== targetHost) targetHost.append(card);

  pressed(toggleBtn, bookOpen);
  if (aToggleBtn) pressed(aToggleBtn, bookOpen);
  sidebar.dataset.book = show ? "open" : "closed";
  card.hidden = !show;
  bookHoverMark = null;
  renderMarks();
  if (!show) return;

  $("book-source").textContent = tbReader ? tbReader.source.label : "";

  if (!tb) {
    summaryEl.hidden = true;
    setBookMessage("Tablebase reader failed to initialize.");
    return;
  }

  if (!tbReader) {
    summaryEl.hidden = true;
    if (!tbInitPromise) {
      setBookMessage("Checking for local tablebases…");
      tbInitPromise = initTablebaseSource().finally(() => {
        if (bookOpen && isBoardPlayableMode()) renderBook();
      });
      return;
    }
    if (!tbReader) {
      const actions = [];
      if (tbSavedHandle) {
        const reBtn = element("button", "button primary", `Reconnect "${tbSavedHandle.name}"`);
        reBtn.addEventListener("click", reconnectSavedFolder);
        actions.push(reBtn);
      }
      const pickBtn = element("button", `button${tbSavedHandle ? "" : " primary"}`, "Select tablebase folder…");
      pickBtn.addEventListener("click", chooseTablebaseFolder);
      actions.push(pickBtn);
      setBookMessage(
        tbStatusMsg || "Select the folder containing .mmtb tablebase files (reads slices on demand).",
        actions,
      );
      return;
    }
  }

  const reqId = ++bookReqId;
  const pos = currentPosition();
  const entry = currentEntry();
  const pieces = pos.board.reduce((n, p) => n + (p ? 1 : 0), 0);

  if (pieces > 6) {
    summaryEl.hidden = true;
    setBookMessage("Not in tablebase.");
    return;
  }

  if (entry.status.result !== "*") {
    const winSide = entry.status.result === "1-0" ? "White wins" : entry.status.result === "0-1" ? "Black wins" : "Draw";
    summaryEl.hidden = false;
    summaryEl.className = `book-summary ${entry.status.result === "1/2-1/2" ? "draw" : "win"}`;
    summaryEl.replaceChildren(
      element("span", "", entry.status.reason || winSide),
      element("span", "", winSide),
    );
    setBookMessage("No further moves in this terminal position.");
    return;
  }

  summaryEl.hidden = true;
  setBookMessage("Probing tablebase…");

  let analysis;
  try {
    analysis = await tbReader.analyzePosition(pos, chess);
  } catch (err) {
    if (reqId !== bookReqId) return;
    setBookMessage(err?.message || "Failed to read tablebase block.");
    return;
  }
  if (reqId !== bookReqId || !bookOpen || !isBoardPlayableMode()) return;

  if (!analysis.supported) {
    setBookMessage("Not in tablebase.");
    return;
  }

  const knownCount = analysis.winning.length + analysis.drawn.length + analysis.losing.length;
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
    if (summaryParts.length) {
      rightText = summaryParts.join(" · ");
    } else if (analysis.wdl === 0) {
      rightText = "Draw";
    } else if (analysis.cursed) {
      rightText = analysis.wdl > 0 ? "Cursed win" : "Blessed loss";
    } else {
      rightText = analysis.wdl > 0 ? "Win (WDL)" : "Loss (WDL)";
    }
  }
  summaryEl.hidden = false;
  summaryEl.className = `book-summary ${verdictCls}`;
  summaryEl.replaceChildren(element("span", "", leftText), element("span", "", rightText));

  const groups = [
    { key: "win", label: "Winning", moves: analysis.winning },
    { key: "draw", label: "Drawn", moves: analysis.drawn },
    { key: "loss", label: "Losing", moves: analysis.losing },
    { key: "unknown", label: "Unknown", moves: analysis.unknown || [] },
  ].filter(g => g.moves.length > 0);

  if (!groups.length) {
    setBookMessage("No legal moves.");
    return;
  }

  const tableEl = element("table", "tb-moves");
  const tbody = document.createElement("tbody");
  const arrowColors = { win: "#15781b", draw: "#2458a5", loss: "#a3272b", unknown: "#8a847c" };

  for (const group of groups) {
    const hdrRow = element("tr", `tb-group-row ${group.key}`);
    const th = document.createElement("th");
    th.colSpan = 2;
    th.textContent = group.label;
    hdrRow.append(th);
    tbody.append(hdrRow);

    for (const move of group.moves) {
      const row = element("tr", "tb-move");
      row.tabIndex = 0;
      const tdSan = element("td", "tb-san", move.san);
      const tdBadges = element("td", "tb-badges");

      if (group.key === "unknown") {
        tdBadges.append(element("span", "tb-badge unknown", "Unknown"));
      } else {
        if (move.terminal) {
          tdBadges.append(element("span", `tb-badge ${group.key}`, move.terminal));
        } else if (move.dtm !== null) {
          tdBadges.append(element("span", `tb-badge ${group.key}`, `DTM ${move.dtm}`));
        } else if (group.key === "win") {
          tdBadges.append(element("span", "tb-badge win", move.over150 ? "Cursed win" : "Win"));
        } else if (group.key === "loss") {
          tdBadges.append(element("span", "tb-badge loss", move.over150 ? "Blessed loss" : "Loss"));
        } else {
          tdBadges.append(element("span", "tb-badge draw", "Draw"));
        }
        if (move.dtz !== null && !move.terminal) {
          tdBadges.append(element("span", "tb-badge", `DTZ ${move.dtz}`));
        }
        if (move.over150) {
          const warn = element("span", "tb-badge warn", ">150");
          warn.title = "Exceeds 150-ply rule without capture or pawn move";
          tdBadges.append(warn);
        }
      }

      const showPreview = () => {
        bookHoverMark = { from: move.action.from, to: chess.targetSquare(move.action), color: arrowColors[group.key] };
        renderMarks();
      };
      const hidePreview = () => {
        if (!bookHoverMark) return;
        bookHoverMark = null;
        renderMarks();
      };
      const playBookMove = () => {
        if (currentEntry().status.result !== "*" || !humanTurn()) return;
        bookHoverMark = null;
        makeAction(move.action);
      };

      row.addEventListener("mouseenter", showPreview);
      row.addEventListener("focus", showPreview);
      row.addEventListener("mouseleave", hidePreview);
      row.addEventListener("blur", hidePreview);
      row.addEventListener("click", playBookMove);
      row.addEventListener("keydown", e => {
        if (e.key === "Enter" || e.key === " ") {
          e.preventDefault();
          playBookMove();
        }
      });

      row.append(tdSan, tdBadges);
      tbody.append(row);
    }
  }

  tableEl.append(tbody);
  bodyEl.replaceChildren(tableEl);
}

$("book-toggle").addEventListener("click", () => toggleBook());
$("book-close").addEventListener("click", () => toggleBook(false));
$("book-folder").addEventListener("click", chooseTablebaseFolder);
$("tb-folder-input").addEventListener("change", event => {
  const files = event.target.files;
  if (!files?.length || !tb) return;
  const src = new tb.FileMapSource(files);
  if (src.fileCount > 0) {
    tbReader = new tb.TablebaseReader(src);
    tbSavedHandle = null;
    tbStatusMsg = "";
  } else {
    tbStatusMsg = "No .mmtb tablebase files found in that folder.";
  }
  event.target.value = "";
  renderBook();
});
