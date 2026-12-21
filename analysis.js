(function (root, factory) {
  const api = factory();
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  root.MMChessAnalysis = api;
})(typeof globalThis !== "undefined" ? globalThis : this, function () {
  "use strict";

  let nextNodeId = 1;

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
    if (node.status.result !== "*") {
      throw new Error("The game has ended.");
    }
    const entries = pathEntries(node);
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

  function serializeBranch(firstNode) {
    const parts = [];
    let cur = firstNode;
    let needNum = true;
    while (cur) {
      const before = cur.parent.position;
      if (before.side === "w") {
        parts.push(`${before.fullmove}.${cur.notation}`);
      } else if (needNum) {
        parts.push(`${before.fullmove}...${cur.notation}`);
      } else {
        parts.push(cur.notation);
      }
      needNum = false;
      const p = cur.parent;
      if (cur === p.children[0]) {
        for (let i = 1; i < p.children.length; i++) {
          parts.push(`(${serializeBranch(p.children[i])})`);
          needNum = true;
        }
      }
      cur = cur.children[0] ?? null;
    }
    return parts.join(" ");
  }

  function toBranchedPGN(root, chess, headers = {}) {
    const tail = mainlineTail(root);
    const result = tail.status.result;
    const tagList = [
      ["Event", headers.event ?? "Analysis"],
      ["Site", headers.site ?? "Local"],
      ["Date", headers.date ?? new Date().toISOString().slice(0, 10)],
      ["Round", headers.round ?? "-"],
      ["White", headers.white ?? "White"],
      ["Black", headers.black ?? "Black"],
      ["Result", result],
    ];
    const rootFen = chess.fen(root.position);
    if (rootFen !== chess.fen(chess.startPosition())) {
      tagList.push(["SetUp", "1"], ["FEN", rootFen]);
    }
    const tags = tagList.map(([k, v]) => `[${k} "${String(v).replaceAll('"', '\\"')}"]`).join("\n");
    const moves = root.children.length ? serializeBranch(root.children[0]) : "";
    const body = moves ? `${moves} ${result}` : result;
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
  };
});
