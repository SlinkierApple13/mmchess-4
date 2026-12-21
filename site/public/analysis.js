(function (root, factory) {
  const api = factory();
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  root.MMChessAnalysis = api;
})(typeof globalThis !== "undefined" ? globalThis : this, function () {
  "use strict";

  let nextNodeId = 1;

  const GLYPH_META = {
    "?!": { glyph: "?!", cls: "inaccuracy", label: "Inaccuracy" },
    "?": { glyph: "?", cls: "mistake", label: "Mistake" },
    "??": { glyph: "??", cls: "blunder", label: "Blunder" },
    "!": { glyph: "!", cls: "good", label: "Good move" },
    "!!": { glyph: "!!", cls: "brilliant", label: "Brilliant move" },
    "!?": { glyph: "!?", cls: "interesting", label: "Interesting move" },
  };

  const BOARD_TERMINAL_REASONS = new Set([
    "Both royals captured",
    "Checkmate",
    "Stalemate",
    "Insufficient material",
    "150 plies without capture or pawn move",
    "Threefold repetition",
  ]);

  function isBoardTerminal(node) {
    return Boolean(node?.status && node.status.result !== "*" && BOARD_TERMINAL_REASONS.has(node.status.reason));
  }

  function nodeWhiteWinPct(node) {
    if (!node) return null;
    if (isBoardTerminal(node)) {
      const res = node.status.result;
      if (res === "1-0") return 100;
      if (res === "0-1") return 0;
      if (res === "1/2-1/2") return 50;
    }
    const top = node.eval?.lines?.[0];
    if (!top) return null;
    if (top.mate != null) return top.mate > 0 ? 100 : 0;
    if (top.tb != null && top.cp == null) return top.tb > 0 ? 96 : top.tb < 0 ? 4 : 50;
    if (top.cp != null) {
      const x = Math.max(-2500, Math.min(2500, top.cp));
      return 100 / (1 + Math.exp(-0.00368208 * x));
    }
    if (top.whitePct != null) return top.whitePct;
    return null;
  }

  function classifyMove(node) {
    if (!node || !node.parent) return null;
    if (node.userNag === "") return null;
    if (node.userNag && GLYPH_META[node.userNag]) {
      return { ...GLYPH_META[node.userNag], manual: true, winDrop: null };
    }
    const beforeW = nodeWhiteWinPct(node.parent);
    const afterW = nodeWhiteWinPct(node);
    if (beforeW == null || afterW == null) return null;
    if (node.parent.eval?.lines?.[0]?.pv?.[0] === node.uci) return null;
    const mover = node.parent.position.side;
    const before = mover === "w" ? beforeW : 100 - beforeW;
    const after = mover === "w" ? afterW : 100 - afterW;
    const winDrop = before - after;
    if (winDrop >= 15) return { ...GLYPH_META["??"], manual: false, winDrop };
    if (winDrop >= 10) return { ...GLYPH_META["?"], manual: false, winDrop };
    if (winDrop >= 5) return { ...GLYPH_META["?!"], manual: false, winDrop };
    return null;
  }

  function summarizeMainline(root) {
    const out = {
      w: { inaccuracy: 0, mistake: 0, blunder: 0 },
      b: { inaccuracy: 0, mistake: 0, blunder: 0 },
      total: 0,
      evaluated: 0,
    };
    let cur = root?.children?.[0] ?? null;
    while (cur) {
      out.total++;
      if (nodeWhiteWinPct(cur.parent) != null && nodeWhiteWinPct(cur) != null) out.evaluated++;
      const ann = classifyMove(cur);
      if (ann && (ann.cls === "inaccuracy" || ann.cls === "mistake" || ann.cls === "blunder")) {
        const side = cur.parent.position.side;
        if (side === "w" || side === "b") out[side][ann.cls]++;
      }
      cur = cur.children[0] ?? null;
    }
    return out;
  }

  function sameAction(a, b) {
    return Boolean(
      a && b &&
      a.from === b.from &&
      a.to === b.to &&
      (a.capture ?? null) === (b.capture ?? null) &&
      Boolean(a.lunge) === Boolean(b.lunge) &&
      (a.promote ?? null) === (b.promote ?? null)
    );
  }

  function coordinateAction(action, chess) {
    let s = chess.squareName(action.from) + chess.squareName(action.to);
    if (action.lunge) s += "*";
    if (action.promote) s += `:${action.promote}`;
    return s;
  }

  function findCoordinateAction(position, text, chess) {
    for (const action of chess.legalActions(position)) {
      if (coordinateAction(action, chess) === text) return action;
    }
    throw new Error(`Illegal action ${text}`);
  }

  function createTree(position, chess) {
    const start = chess ? chess.startGame(position)[0] : { position, key: "", status: { check: false, result: "*", reason: "" } };
    return {
      id: nextNodeId++,
      parent: null,
      ply: 0,
      position: start.position,
      key: start.key,
      action: null,
      notation: "",
      uci: "",
      status: start.status,
      children: [],
      eval: null,
      userNag: null,
    };
  }

  function pathEntries(node) {
    const list = [];
    let cur = node;
    while (cur) {
      list.push({
        position: cur.position,
        key: cur.key,
        action: cur.action,
        notation: cur.notation,
        status: cur.status,
      });
      cur = cur.parent;
    }
    list.reverse();
    return list;
  }

  function pathActions(node) {
    const list = [];
    let cur = node;
    while (cur && cur.parent) {
      list.push(cur.uci);
      cur = cur.parent;
    }
    list.reverse();
    return list;
  }

  function treeFromEntries(entries, chess) {
    const root = createTree(entries[0].position, chess);
    root.key = entries[0].key;
    root.status = entries[0].status;
    let cur = root;
    const nodes = [root];
    for (let i = 1; i < entries.length; i++) {
      const e = entries[i];
      const child = {
        id: nextNodeId++,
        parent: cur,
        ply: i,
        position: e.position,
        key: e.key,
        action: e.action,
        notation: e.notation,
        uci: coordinateAction(e.action, chess),
        status: e.status,
        children: [],
        eval: null,
        userNag: null,
      };
      cur.children.push(child);
      cur = child;
      nodes.push(child);
    }
    return { root, tail: cur, nodes };
  }

  function playMove(node, action, chess) {
    const existing = node.children.find(ch => sameAction(ch.action, action));
    if (existing) return existing;
    if (isBoardTerminal(node)) {
      throw new Error("The game has ended.");
    }
    const entries = pathEntries(node);
    const tail = entries.at(-1);
    if (tail && tail.status?.result !== "*") {
      entries[entries.length - 1] = { ...tail, status: { ...tail.status, result: "*", reason: "" } };
    }
    const updated = chess.play(entries, action);
    const nextEntry = updated.at(-1);
    const child = {
      id: nextNodeId++,
      parent: node,
      ply: node.ply + 1,
      position: nextEntry.position,
      key: nextEntry.key,
      action: nextEntry.action,
      notation: nextEntry.notation,
      uci: coordinateAction(nextEntry.action, chess),
      status: nextEntry.status,
      children: [],
      eval: null,
      userNag: null,
    };
    node.children.push(child);
    return child;
  }

  function isMainline(node) {
    let cur = node;
    while (cur && cur.parent) {
      if (cur.parent.children[0] !== cur) return false;
      cur = cur.parent;
    }
    return true;
  }

  function promoteToMainline(node) {
    let cur = node;
    while (cur && cur.parent) {
      const p = cur.parent;
      const idx = p.children.indexOf(cur);
      if (idx > 0) {
        p.children.splice(idx, 1);
        p.children.unshift(cur);
      }
      cur = p;
    }
    return node;
  }

  function promoteOneLevel(node) {
    let cur = node;
    while (cur && cur.parent) {
      const p = cur.parent;
      const idx = p.children.indexOf(cur);
      if (idx > 0) {
        p.children[idx] = p.children[idx - 1];
        p.children[idx - 1] = cur;
        return true;
      }
      cur = p;
    }
    return false;
  }

  function deleteFromHere(node) {
    if (!node || !node.parent) return node;
    const p = node.parent;
    const idx = p.children.indexOf(node);
    if (idx >= 0) p.children.splice(idx, 1);
    return p;
  }

  function siblingCycle(node, delta) {
    if (!node || !node.parent || node.parent.children.length <= 1) return null;
    const arr = node.parent.children;
    const idx = arr.indexOf(node);
    if (idx < 0) return null;
    return arr[(idx + delta + arr.length) % arr.length];
  }

  function mainlineTail(node) {
    let cur = node;
    while (cur.children.length) cur = cur.children[0];
    return cur;
  }

  function serializeBranch(firstNode, chess, annotateFEN = false) {
    const parts = [];
    let cur = firstNode;
    let needNum = true;
    while (cur) {
      const before = cur.parent.position;
      const g = classifyMove(cur)?.glyph || "";
      const tok = `${cur.notation}${g}`;
      let moveStr;
      if (before.side === "w") {
        moveStr = `${before.fullmove}.${tok}`;
      } else if (needNum) {
        moveStr = `${before.fullmove}...${tok}`;
      } else {
        moveStr = tok;
      }
      if (annotateFEN && chess) {
        moveStr += ` { ${chess.fen(cur.position)} }`;
      }
      parts.push(moveStr);
      needNum = false;
      const p = cur.parent;
      if (cur === p.children[0]) {
        for (let i = 1; i < p.children.length; i++) {
          parts.push(`(${serializeBranch(p.children[i], chess, annotateFEN)})`);
          needNum = true;
        }
      }
      cur = cur.children[0] ?? null;
    }
    return parts.join(annotateFEN ? "\n" : " ");
  }

  function toBranchedPGN(root, chess, headers = {}) {
    const tail = mainlineTail(root);
    const result = headers.result && headers.result !== "*" ? headers.result : tail.status.result;
    const annotateFEN = Boolean(headers.annotateFEN);
    const tagList = [
      ["Event", headers.event ?? "Analysis"],
      ["Site", headers.site ?? "https://mmchess.mmcr.online"],
      ["Date", headers.date ?? new Date().toISOString().slice(0, 10)],
      ["Round", headers.round ?? "-"],
      ["White", headers.white ?? "White"],
      ["Black", headers.black ?? "Black"],
      ["Result", result],
      ["Variant", "MMChess 4.14"],
    ];
    const rootFen = chess.fen(root.position);
    if (rootFen !== chess.fen(chess.startPosition())) {
      tagList.push(["SetUp", "1"], ["FEN", rootFen]);
    }
    const tags = tagList.map(([k, v]) => `[${k} "${String(v).replaceAll('"', '\\"')}"]`).join("\n");
    const moves = root.children.length ? serializeBranch(root.children[0], chess, annotateFEN) : "";
    const sep = annotateFEN ? "\n" : " ";
    const body = moves ? `${moves}${sep}${result}` : result;
    return `${tags}\n\n${body}`;
  }

  function pvUciToSan(position, uciList, chess, maxPlies = 10) {
    let entries;
    try {
      entries = chess.startGame(position);
    } catch {
      return { sanList: [], firstAction: null };
    }
    const sanList = [];
    let firstAction = null;
    for (let i = 0; i < uciList.length && i < maxPlies; i++) {
      let action = null;
      try {
        const curPos = entries.at(-1).position;
        action = findCoordinateAction(curPos, uciList[i], chess);
        entries = chess.play(entries, action);
      } catch {
        break;
      }
      if (i === 0) firstAction = action;
      sanList.push(entries.at(-1).notation);
    }
    return { sanList, firstAction };
  }

  function scoreToWhitePct(scoreObj) {
    if (!scoreObj) return { whitePct: 50, display: "0.00" };
    if (scoreObj.mate != null) {
      return {
        whitePct: scoreObj.mate > 0 ? 100 : 0,
        display: scoreObj.mate > 0 ? `#${scoreObj.mate}` : `-#${Math.abs(scoreObj.mate)}`,
      };
    }
    if (scoreObj.tb != null) {
      return {
        whitePct: scoreObj.tb > 0 ? 96 : 4,
        display: scoreObj.tb > 0 ? "TB+" : "TB-",
      };
    }
    const cp = scoreObj.cp ?? 0;
    const x = Math.max(-2500, Math.min(2500, cp));
    const expScore = 1 / (1 + Math.exp(-0.00368208 * x));
    const whitePct = Math.round(Math.max(4, Math.min(96, 100 * expScore)) * 10) / 10;
    const hundredths = Math.round(cp);
    const display = hundredths === 0 ? "0.00" : `${hundredths > 0 ? "+" : ""}${(hundredths / 100).toFixed(2)}`;
    return { whitePct, display };
  }

  return {
    coordinateAction,
    findCoordinateAction,
    createTree,
    pathEntries,
    pathActions,
    treeFromEntries,
    playMove,
    isMainline,
    promoteToMainline,
    promoteOneLevel,
    deleteFromHere,
    siblingCycle,
    mainlineTail,
    toBranchedPGN,
    pvUciToSan,
    scoreToWhitePct,
    GLYPH_META,
    isBoardTerminal,
    nodeWhiteWinPct,
    classifyMove,
    summarizeMainline,
  };
});
