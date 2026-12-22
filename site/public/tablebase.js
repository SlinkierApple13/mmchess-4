(function (root, factory) {
  const fz = typeof require === "function" ? require("./vendor/fzstd.js") : root.fzstd;
  const api = factory(fz);
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  root.MMChessTB = api;
})(typeof globalThis !== "undefined" ? globalThis : this, function (fzstd) {
  "use strict";

  const COLS = 9;
  const ROWS = 10;
  const S = COLS * ROWS; // 90
  const HALF_COLS = 5;
  const HALF_ROWS = 5;
  const PAWN_N = 72;
  const PAIR90_N = (S * (S - 1)) / 2; // 4005
  const TRIPLE90_N = (S * (S - 1) * (S - 2)) / 6; // 117480
  const WP_MIN = 18;
  const WP_MAX = 89;
  const BP_MIN = 0;
  const BP_MAX = 71;

  const WHITE = 0;
  const BLACK = 1;

  const FLAG_IS_3V1 = 1 << 0;
  const FLAG_HAS_Y_SYM = 1 << 1;
  const FLAG_SAME_PAIR = 1 << 2;
  const FLAG_IS_3PC = 1 << 3;
  const FLAG_HALF_TURN = 1 << 4;

  const PT = Object.freeze({ K: 0, Q: 1, S: 2, R: 3, M: 4, B: 5, N: 6, C: 7, P: 8, NONE: 255 });
  const PT_CHAR = ["K", "Q", "S", "R", "M", "B", "N", "C", "P"];

  // Precomputed symmetry and pair lookup tables matching mmtb_gen.cc exactly
  const FLIP_X = new Uint8Array(S);
  const FLIP_Y = new Uint8Array(S);
  const QUAD_ID = new Int8Array(S).fill(-1);
  const HALF_ID = new Int8Array(S).fill(-1);
  const PAIR90_IDX = Array.from({ length: S }, () => new Int16Array(S).fill(-1));
  const PAIR72_IDX = Array.from({ length: PAWN_N }, () => new Int16Array(PAWN_N).fill(-1));

  (function initTables() {
    let qcnt = 0;
    let hcnt = 0;
    for (let s = 0; s < S; s++) {
      const x = s % COLS;
      const y = (s / COLS) | 0;
      FLIP_X[s] = y * COLS + (COLS - 1 - x);
      FLIP_Y[s] = (ROWS - 1 - y) * COLS + x;
      if (x < HALF_COLS && y < HALF_ROWS) QUAD_ID[s] = qcnt++;
      if (x < HALF_COLS) HALF_ID[s] = hcnt++;
    }
    let p90 = 0;
    for (let a = 0; a < S; a++) {
      for (let b = a + 1; b < S; b++) {
        PAIR90_IDX[a][b] = PAIR90_IDX[b][a] = p90++;
      }
    }
    let p72 = 0;
    for (let a = 0; a < PAWN_N; a++) {
      for (let b = a + 1; b < PAWN_N; b++) {
        PAIR72_IDX[a][b] = PAIR72_IDX[b][a] = p72++;
      }
    }
  })();

  function tbFilename(is3pc, is3v1, p1, p2) {
    if (is3pc) return `K${PT_CHAR[p1]}_K.mmtb`;
    if (is3v1) return `K${PT_CHAR[p1]}${PT_CHAR[p2]}_K.mmtb`;
    return `K${PT_CHAR[p1]}_K${PT_CHAR[p2]}.mmtb`;
  }

  function triple90Idx(a, b, c) {
    if (a > b) { const t = a; a = b; b = t; }
    if (b > c) { const t = b; b = c; c = t; }
    if (a > b) { const t = a; a = b; b = t; }
    return Math.trunc((c * (c - 1) * (c - 2)) / 6) + ((b * (b - 1)) >> 1) + a;
  }

  function decodeW5Header(buf) {
    const u8 = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
    if (u8.byteLength < 64) throw new Error("Truncated MMW5414 header");
    const magic = String.fromCharCode(...u8.subarray(0, 7));
    if (magic !== "MMW5414" || u8[7] !== 0) throw new Error("Invalid MMW5414 magic");
    const dv = new DataView(u8.buffer, u8.byteOffset, 64);
    const version = dv.getUint32(8, true);
    if (version !== 1) throw new Error(`Unsupported MMW5414 version ${version}`);
    return {
      version,
      flags: dv.getUint32(12, true),
      ptA: u8[16],
      ptB: u8[17],
      ptC: u8[18],
      numClasses: u8[19],
      wkCount: u8[20],
      blockShift: u8[21],
      nAxes: u8[22],
      axisPerm: [u8[24], u8[25], u8[26], u8[27], u8[28]],
      numStates: Number(dv.getBigUint64(32, true)),
      legalStates: Number(dv.getBigUint64(40, true)),
      numBlocks: dv.getUint32(48, true),
      zstdLevel: dv.getUint32(52, true),
      totalCompBytes: Number(dv.getBigUint64(56, true)),
    };
  }

  function decodeW5Block(comp, cnt, numClasses) {
    const mode = comp[0];
    if (mode === 0) {
      const out = new Uint8Array(cnt);
      out.fill(comp[1]);
      return out;
    }
    const readVarint = (buf, st) => {
      let v = 0, sh = 0;
      while (st.pos < buf.length) {
        const b = buf[st.pos++];
        v |= (b & 0x7f) << sh;
        if (!(b & 0x80)) return v >>> 0;
        sh += 7;
      }
      throw new Error("Truncated varint in MMW5414 block");
    };
    if (mode === 1) {
      const maj = comp[1];
      const out = new Uint8Array(cnt);
      out.fill(maj);
      if (comp.byteLength > 2) {
        const dec = fzstd.decompress(comp.subarray(2));
        const st = { pos: 0 };
        let idx = 0;
        const shift = numClasses === 3 ? 1 : 2;
        const mask = numClasses === 3 ? 1 : 3;
        while (st.pos < dec.length) {
          const tok = readVarint(dec, st);
          const gap = tok >>> shift;
          const alt = tok & mask;
          idx += gap;
          out[idx] = alt >= maj ? alt + 1 : alt;
        }
      }
      return out;
    }
    if (mode === 2) {
      const dec = fzstd.decompress(comp.subarray(1));
      const out = new Uint8Array(cnt);
      const st = { pos: 0 };
      let oi = 0;
      while (st.pos < dec.length) {
        const v = dec[st.pos++];
        const run = readVarint(dec, st) + 1;
        out.fill(v, oi, oi + run);
        oi += run;
      }
      return out;
    }
    if (mode === 3) {
      const dec = fzstd.decompress(comp.subarray(1));
      const out = new Uint8Array(cnt);
      let p = 0;
      if (numClasses === 3) {
        for (let i = 0; i < cnt; i += 5) {
          let v = dec[p++];
          for (let j = 0; j < 5 && i + j < cnt; j++) {
            out[i + j] = v % 3;
            v = (v / 3) | 0;
          }
        }
      } else {
        for (let i = 0; i < cnt; i += 3) {
          let v = dec[p++];
          for (let j = 0; j < 3 && i + j < cnt; j++) {
            out[i + j] = v % 5;
            v = (v / 5) | 0;
          }
        }
      }
      return out;
    }
    if (mode === 4) {
      return fzstd.decompress(comp.subarray(1));
    }
    throw new Error(`Unsupported MMW5414 block mode=${mode}`);
  }

  function decodeW5Class(cls, numClasses) {
    if (numClasses === 3) {
      if (cls === 0) return { wdl: -1, cursed: false };
      if (cls === 1) return { wdl: 0, cursed: false };
      return { wdl: 1, cursed: false };
    }
    if (cls === 0) return { wdl: -1, cursed: false };
    if (cls === 1) return { wdl: -1, cursed: true };
    if (cls === 2) return { wdl: 0, cursed: false };
    if (cls === 3) return { wdl: 1, cursed: true };
    return { wdl: 1, cursed: false };
  }

  function decodeHeader(buf, expectedMagic = "MMTB414") {
    const u8 = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
    if (u8.byteLength < 64) throw new Error(`Truncated ${expectedMagic} header`);
    const magic = String.fromCharCode(...u8.subarray(0, 7));
    if (magic !== expectedMagic || u8[7] !== 0) throw new Error(`Invalid ${expectedMagic} magic`);
    const dv = new DataView(u8.buffer, u8.byteOffset, 64);
    const version = dv.getUint32(8, true);
    if (version !== 2) throw new Error(`Unsupported ${expectedMagic} version ${version}`);
    return {
      version,
      flags: dv.getUint32(12, true),
      p1: u8[16],
      p2: u8[17],
      wkCount: u8[18],
      bytesPerState: u8[19],
      blockShift: u8[20],
      p1SqCount: u8[21],
      p2SqCount: u8[22],
      numStates: Number(dv.getBigUint64(24, true)),
      numBlocks: dv.getUint32(32, true),
      zstdLevel: dv.getUint32(36, true),
      totalCompBytes: Number(dv.getBigUint64(48, true)),
    };
  }

  function decodeDtzValue(raw, inBlkIdx, bps) {
    if (bps === 1) return raw[inBlkIdx];
    if (bps === 2) {
      const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
      return dv.getUint16(inBlkIdx * 2, true);
    }
    throw new Error(`Unsupported DTZ bytesPerState=${bps}`);
  }

  function decodeValue(raw, inBlkIdx, bps) {
    if (bps === 1) {
      const v = (raw[inBlkIdx] << 24) >> 24;
      if (v === 0) return { wdl: 0, dtm: null, dtz: null };
      if (v > 0) return { wdl: 1, dtm: 2 * v - 1, dtz: null };
      return { wdl: -1, dtm: 2 * (-v - 1), dtz: null };
    }
    if (bps === 2) {
      const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
      const v = dv.getInt16(inBlkIdx * 2, true);
      if (v === 0) return { wdl: 0, dtm: null, dtz: null };
      if (v > 0) return { wdl: 1, dtm: v - 1, dtz: null };
      return { wdl: -1, dtm: -v - 1, dtz: null };
    }
    throw new Error(`Unsupported bytesPerState=${bps}`);
  }

  function locatePosition(position) {
    const wp = [];
    const bp = [];
    for (let sq = 0; sq < S; sq++) {
      const occ = position.board[sq];
      if (!occ) continue;
      const entry = { side: occ.side === "w" ? WHITE : BLACK, pt: PT[occ.type], sq };
      (entry.side === WHITE ? wp : bp).push(entry);
    }
    const pieceCount = wp.length + bp.length;
    if (pieceCount > 5) {
      return { supported: false, reason: "too-many-pieces", pieceCount };
    }
    const turn = position.side === "w" ? WHITE : BLACK;
    const hasRoyal = list => list.some(pc => pc.pt === PT.K || pc.pt === PT.Q);
    if (!hasRoyal(wp) || !hasRoyal(bp)) {
      return { supported: false, reason: "missing-royal", pieceCount };
    }
    if (pieceCount === 2) {
      return { supported: true, trivialDraw: true, endgameName: "K vs K" };
    }

    const splitSide2 = list => {
      let rk = -1, rq = -1, other = -1, opt = PT.NONE;
      for (const pc of list) {
        if (pc.pt === PT.K) rk = pc.sq;
        else if (pc.pt === PT.Q) rq = pc.sq;
        else { other = pc.sq; opt = pc.pt; }
      }
      if (list.length === 1) return { ksq: rk >= 0 ? rk : rq, pt: PT.NONE, osq: -1 };
      if (rk >= 0 && rq >= 0) return { ksq: rk, pt: PT.Q, osq: rq };
      if (rk >= 0 || rq >= 0) return { ksq: rk >= 0 ? rk : rq, pt: opt, osq: other };
      return null;
    };

    if (pieceCount === 3) {
      const wStrong = wp.length === 2;
      const info = splitSide2(wStrong ? wp : bp);
      if (!info) return { supported: false, reason: "missing-royal", pieceCount };
      let sk = info.ksq, sp = info.osq, ok = (wStrong ? bp[0] : wp[0]).sq, t = turn;
      if (!wStrong) {
        sk = FLIP_Y[sk]; sp = FLIP_Y[sp]; ok = FLIP_Y[ok]; t = 1 - t;
      }
      const idx = t * (S * S * S) + ((sk * S + sp) * S + ok);
      const filename = tbFilename(true, false, info.pt, PT.NONE);
      const isPawnless3pc = info.pt !== PT.P;
      const dtzFilename = isPawnless3pc ? null : filename.replace(/\.mmtb$/, ".mmdtz");
      return { supported: true, filename, dtzFilename, isPawnless3pc, index: idx };
    }

    if (wp.length === 2 && bp.length === 2) {
      const wi = splitSide2(wp);
      const bi = splitSide2(bp);
      if (!wi || !bi) return { supported: false, reason: "missing-royal", pieceCount };
      let wk = wi.ksq, wa = wi.osq, wpt = wi.pt;
      let bk = bi.ksq, bb = bi.osq, bpt = bi.pt;
      let t = turn;
      let ca = wpt, cb = bpt;
      if (wpt > bpt || (wpt === bpt && t === BLACK)) {
        const nwk = FLIP_Y[bk], nwa = FLIP_Y[bb], nbk = FLIP_Y[wk], nbb = FLIP_Y[wa];
        wk = nwk; wa = nwa; bk = nbk; bb = nbb;
        ca = bpt; cb = wpt; t = 1 - t;
      }
      const filename = tbFilename(false, false, ca, cb);
      if (ca === PT.P && (wa < WP_MIN || wa > WP_MAX)) {
        return { supported: false, reason: "unreachable-pawn", filename };
      }
      if (cb === PT.P && (bb < BP_MIN || bb > BP_MAX)) {
        return { supported: false, reason: "unreachable-pawn", filename };
      }
      if ((wk % COLS) >= HALF_COLS) {
        wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb];
      }
      const hasY = !(ca === PT.Q || cb === PT.Q || ca === PT.P || cb === PT.P);
      if (hasY && ((wk / COLS) | 0) >= HALF_ROWS) {
        wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb];
      }
      const wkId = hasY ? QUAD_ID[wk] : HALF_ID[wk];
      const p1Sq = ca === PT.P ? PAWN_N : S;
      const p2Sq = cb === PT.P ? PAWN_N : S;
      const p1Id = ca === PT.P ? (wa - WP_MIN) : wa;
      const p2Id = bb;
      const wkN = hasY ? 25 : 50;
      const halfN = wkN * p1Sq * p2Sq * S;
      const local = (((wkId * p1Sq + p1Id) * p2Sq + p2Id) * S) + bk;
      return {
        supported: true,
        filename,
        dtzFilename: filename.replace(/\.mmtb$/, ".mmdtz"),
        isPawnless3pc: false,
        index: t * halfN + local,
      };
    }

    if (pieceCount === 5) {
      const extractSide = list => {
        let rk = -1, rq = -1;
        const oth = [];
        for (const pc of list) {
          if (pc.pt === PT.K) rk = pc.sq;
          else if (pc.pt === PT.Q) rq = pc.sq;
          else oth.push({ pt: pc.pt, sq: pc.sq });
        }
        let royalSq;
        if (rk >= 0 && rq >= 0) {
          royalSq = rk;
          oth.push({ pt: PT.Q, sq: rq });
        } else {
          royalSq = rk >= 0 ? rk : rq;
        }
        oth.sort((x, y) => x.pt - y.pt);
        return { royalSq, oth };
      };

      const flipSides = bp.length > wp.length;
      const slist = flipSides ? bp : wp;
      const wlist = flipSides ? wp : bp;
      const t = flipSides ? 1 - turn : turn;
      const sExt = extractSide(slist);
      const wExt = extractSide(wlist);
      let wk = sExt.royalSq;
      let bk = wExt.royalSq;
      const sOth = sExt.oth.map(x => ({ pt: x.pt, sq: flipSides ? FLIP_Y[x.sq] : x.sq }));
      const wOth = wExt.oth.map(x => ({ pt: x.pt, sq: flipSides ? FLIP_Y[x.sq] : x.sq }));
      if (flipSides) {
        wk = FLIP_Y[wk];
        bk = FLIP_Y[bk];
      }

      const is4v1 = slist.length === 4;
      if (!is4v1) {
        if (sOth.length !== 2 || wOth.length !== 1) return { supported: false, reason: "unsupported-royals", pieceCount };
        const a = sOth[0].pt, b = sOth[1].pt, c = wOth[0].pt;
        if (a === PT.Q && b === PT.Q) return { supported: false, reason: "unsupported-royals", pieceCount };
        let p1 = sOth[0].sq, p2 = sOth[1].sq, cs = wOth[0].sq;
        if ((a === PT.P && p1 < WP_MIN) || (b === PT.P && p2 < WP_MIN) || (c === PT.P && cs > BP_MAX)) {
          return { supported: false, reason: "illegal-pawn-rank", pieceCount };
        }
        const filename = `K${PT_CHAR[a]}${PT_CHAR[b]}_K${PT_CHAR[c]}.mmw5`;
        const hasY = !(a === PT.Q || c === PT.Q || a === PT.P || b === PT.P || c === PT.P);
        if ((wk % COLS) >= HALF_COLS) {
          wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; cs = FLIP_X[cs]; bk = FLIP_X[bk];
        }
        if (hasY && ((wk / COLS) | 0) >= HALF_ROWS) {
          wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; cs = FLIP_Y[cs]; bk = FLIP_Y[bk];
        }
        const wkId = hasY ? QUAD_ID[wk] : HALF_ID[wk];
        const wkN = hasY ? 25 : 50;
        if (a === b) {
          return {
            supported: true, isW5: true, filename,
            dims: [2, wkN, a === PT.P ? (PAWN_N * (PAWN_N - 1)) / 2 : PAIR90_N, c === PT.P ? PAWN_N : S, S],
            coords: [t, wkId, a === PT.P ? PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN] : PAIR90_IDX[p1][p2], cs, bk],
          };
        }
        return {
          supported: true, isW5: true, filename,
          dims: [2, wkN, a === PT.P ? PAWN_N : S, b === PT.P ? PAWN_N : S, c === PT.P ? PAWN_N : S, S],
          coords: [t, wkId, a === PT.P ? (p1 - WP_MIN) : p1, b === PT.P ? (p2 - WP_MIN) : p2, cs, bk],
        };
      }

      // 4v1
      if (sOth.length !== 3 || wOth.length !== 0) return { supported: false, reason: "unsupported-royals", pieceCount };
      for (const pc of sOth) if (pc.pt === PT.P) return { supported: false, reason: "pawn-5pc", pieceCount };
      const a = sOth[0].pt, b = sOth[1].pt, c = sOth[2].pt;
      if (a === PT.Q && b === PT.Q) return { supported: false, reason: "unsupported-royals", pieceCount };
      let p1 = sOth[0].sq, p2 = sOth[1].sq, p3 = sOth[2].sq;
      const filename = `K${PT_CHAR[a]}${PT_CHAR[b]}${PT_CHAR[c]}_K.mmw5`;
      const hasY = a !== PT.Q;
      if ((wk % COLS) >= HALF_COLS) {
        wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; p3 = FLIP_X[p3]; bk = FLIP_X[bk];
      }
      if (hasY && ((wk / COLS) | 0) >= HALF_ROWS) {
        wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; p3 = FLIP_Y[p3]; bk = FLIP_Y[bk];
      }
      const wkId = hasY ? QUAD_ID[wk] : HALF_ID[wk];
      const wkN = hasY ? 25 : 50;
      if (a === b && b === c) {
        return {
          supported: true, isW5: true, filename,
          dims: [2, wkN, TRIPLE90_N, S],
          coords: [t, wkId, triple90Idx(p1, p2, p3), bk],
        };
      }
      if (a === b) {
        return {
          supported: true, isW5: true, filename,
          dims: [2, wkN, PAIR90_N, S, S],
          coords: [t, wkId, PAIR90_IDX[p1][p2], p3, bk],
        };
      }
      if (b === c) {
        return {
          supported: true, isW5: true, filename,
          dims: [2, wkN, S, PAIR90_N, S],
          coords: [t, wkId, p1, PAIR90_IDX[p2][p3], bk],
        };
      }
      return {
        supported: true, isW5: true, filename,
        dims: [2, wkN, S, S, S, S],
        coords: [t, wkId, p1, p2, p3, bk],
      };
    }

    // 3-vs-1
    const wStrong = wp.length === 3;
    const slist = wStrong ? wp : bp;
    const wlist = wStrong ? bp : wp;
    let ok = wlist[0].sq;
    let rk = -1, rq = -1;
    const others = [];
    for (const pc of slist) {
      if (pc.pt === PT.K) rk = pc.sq;
      else if (pc.pt === PT.Q) rq = pc.sq;
      else others.push({ pt: pc.pt, sq: pc.sq });
    }
    let sk, p1, p2, a, b;
    if (rk >= 0 && rq >= 0 && others.length === 1) {
      sk = rk; a = PT.Q; p1 = rq; b = others[0].pt; p2 = others[0].sq;
    } else if (others.length === 2 && (rk >= 0 || rq >= 0)) {
      sk = rk >= 0 ? rk : rq;
      if (others[0].pt > others[1].pt) others.reverse();
      a = others[0].pt; p1 = others[0].sq;
      b = others[1].pt; p2 = others[1].sq;
    } else {
      return { supported: false, reason: "unsupported-royals", pieceCount };
    }
    let t = turn;
    if (!wStrong) {
      sk = FLIP_Y[sk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; ok = FLIP_Y[ok];
      t = 1 - t;
    }
    const filename = tbFilename(false, true, a, b);
    if (a === PT.P && (p1 < WP_MIN || p1 > WP_MAX)) {
      return { supported: false, reason: "unreachable-pawn", filename };
    }
    if (b === PT.P && (p2 < BP_MIN + 18 || p2 > WP_MAX)) { // WP_MIN..WP_MAX
      if (p2 < WP_MIN || p2 > WP_MAX) {
        return { supported: false, reason: "unreachable-pawn", filename };
      }
    }
    if ((sk % COLS) >= HALF_COLS) {
      sk = FLIP_X[sk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; ok = FLIP_X[ok];
    }
    const hasY = !(a === PT.Q || a === PT.P || b === PT.P);
    if (hasY && ((sk / COLS) | 0) >= HALF_ROWS) {
      sk = FLIP_Y[sk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; ok = FLIP_Y[ok];
    }
    const wkId = hasY ? QUAD_ID[sk] : HALF_ID[sk];
    const wkN = hasY ? 25 : 50;
    const same = a === b;
    let pcnt = 0, pc = 0;
    if (same) {
      if (a === PT.P) {
        pcnt = (PAWN_N * (PAWN_N - 1)) / 2;
        pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN];
      } else {
        pcnt = (S * (S - 1)) / 2;
        pc = PAIR90_IDX[p1][p2];
      }
    } else {
      const p1Sq = a === PT.P ? PAWN_N : S;
      const p2Sq = b === PT.P ? PAWN_N : S;
      pcnt = p1Sq * p2Sq;
      const i1 = a === PT.P ? (p1 - WP_MIN) : p1;
      const i2 = b === PT.P ? (p2 - WP_MIN) : p2;
      pc = i1 * p2Sq + i2;
    }
    const halfN = wkN * pcnt * S;
    const local = (wkId * pcnt + pc) * S + ok;
    return {
      supported: true,
      filename,
      dtzFilename: filename.replace(/\.mmtb$/, ".mmdtz"),
      isPawnless3pc: false,
      index: t * halfN + local,
    };
  }

  // Storage backends
  class FileMapSource {
    constructor(fileList) {
      this.files = new Map();
      this._tbCount = 0;
      this._dtzCount = 0;
      this._w5Count = 0;
      for (const file of fileList) {
        if (file.name.endsWith(".mmtb")) {
          this.files.set(file.name, file);
          this._tbCount++;
        } else if (file.name.endsWith(".mmdtz")) {
          this.files.set(file.name, file);
          this._dtzCount++;
        } else if (file.name.endsWith(".mmw5")) {
          this.files.set(file.name, file);
          this._w5Count++;
        }
      }
      const parts = [`${this._tbCount} TB`];
      if (this._dtzCount > 0) parts.push(`${this._dtzCount} DTZ`);
      if (this._w5Count > 0) parts.push(`${this._w5Count} 5pc`);
      this.label = (this._dtzCount > 0 || this._w5Count > 0) ? parts.join(" + ") : `${this._tbCount} local files`;
    }
    get fileCount() { return this._tbCount + this._w5Count; }
    hasFile(name) { return this.files.has(name); }
    async readRange(name, start, end) {
      const f = this.files.get(name);
      if (!f) throw new Error(`Missing tablebase file ${name}`);
      return new Uint8Array(await f.slice(start, end).arrayBuffer());
    }
  }

  class DirHandleSource {
    constructor(dirHandle, knownNames, tbCount, dtzCount, w5Count = 0) {
      this.dir = dirHandle;
      this.handles = new Map();
      this._names = knownNames; // Map<name, FileHandle>
      this._tbCount = tbCount;
      this._dtzCount = dtzCount;
      this._w5Count = w5Count;
      this.label = dirHandle.name || "Selected folder";
    }
    get fileCount() { return this._tbCount + this._w5Count; }
    hasFile(name) { return this._names.has(name); }
    async readRange(name, start, end) {
      let fh = this.handles.get(name);
      if (!fh) {
        fh = this._names.get(name) || await this.dir.getFileHandle(name);
        this.handles.set(name, fh);
      }
      const file = await fh.getFile();
      return new Uint8Array(await file.slice(start, end).arrayBuffer());
    }
  }

  async function openDirHandleSource(dirHandle) {
    const names = new Map();
    let tbCount = 0;
    let dtzCount = 0;
    let w5Count = 0;
    for await (const [name, handle] of dirHandle.entries()) {
      if (handle.kind !== "file") continue;
      if (name.endsWith(".mmtb")) {
        names.set(name, handle);
        tbCount++;
      } else if (name.endsWith(".mmdtz")) {
        names.set(name, handle);
        dtzCount++;
      } else if (name.endsWith(".mmw5")) {
        names.set(name, handle);
        w5Count++;
      }
    }
    if (!tbCount && !w5Count) {
      // Check one subdirectory level named "tablebases"
      try {
        const sub = await dirHandle.getDirectoryHandle("tablebases");
        return openDirHandleSource(sub);
      } catch {
        // Fall through
      }
    }
    return new DirHandleSource(dirHandle, names, tbCount, dtzCount, w5Count);
  }

  class HttpRelativeSource {
    constructor(baseUrl = "tablebases/") {
      this.baseUrl = baseUrl.endsWith("/") ? baseUrl : `${baseUrl}/`;
      this.fullCache = new Map();
      this.supportsRange = true;
      this.label = "HTTP ./tablebases/";
      this.fileCount = null;
    }
    hasFile() { return true; }
    async detect() {
      try {
        const res = await fetch(`${this.baseUrl}KQ_K.mmtb`, { headers: { Range: "bytes=0-63" } });
        if (!res.ok) return false;
        const buf = new Uint8Array(await res.arrayBuffer());
        if (buf.byteLength < 64) return false;
        decodeHeader(buf.subarray(0, 64));
        if (res.status === 200) {
          this.supportsRange = false;
          this.fullCache.set("KQ_K.mmtb", buf);
        } else {
          this.supportsRange = true;
        }
        return true;
      } catch {
        return false;
      }
    }
    async readRange(name, start, end) {
      if (this.fullCache.has(name)) {
        return this.fullCache.get(name).subarray(start, end);
      }
      if (!this.supportsRange) {
        const res = await fetch(`${this.baseUrl}${name}`);
        if (!res.ok) throw new Error(`HTTP ${res.status} fetching ${name}`);
        const buf = new Uint8Array(await res.arrayBuffer());
        this.fullCache.set(name, buf);
        return buf.subarray(start, end);
      }
      const res = await fetch(`${this.baseUrl}${name}`, {
        headers: { Range: `bytes=${start}-${end - 1}` },
      });
      if (res.status === 200) {
        // Fallback if server ignored Range header
        this.supportsRange = false;
        const buf = new Uint8Array(await res.arrayBuffer());
        this.fullCache.set(name, buf);
        return buf.subarray(start, end);
      }
      if (res.status !== 206) throw new Error(`HTTP ${res.status} range-reading ${name}`);
      return new Uint8Array(await res.arrayBuffer());
    }
  }

  class TablebaseReader {
    constructor(source, maxBlocks = 256) {
      this.source = source;
      this.maxBlocks = maxBlocks;
      this.meta = new Map();       // filename -> { hdr, offsets, payloadStart }
      this.metaPending = new Map();
      this.dtzMeta = new Map();    // dtzFilename -> { hdr, offsets, payloadStart } | null
      this.dtzMetaPending = new Map();
      this.w5Meta = new Map();     // filename.mmw5 -> { hdr, offsets, payloadStart } | null
      this.w5MetaPending = new Map();
      this.blocks = new Map();     // "file:blk" -> Uint8Array
      this.blockPending = new Map();
    }

    async _readTableMeta(filename, expectedMagic) {
      if (!this.source.hasFile(filename)) throw new Error(`Missing ${filename}`);
      const headBuf = await this.source.readRange(filename, 0, 64);
      const hdr = decodeHeader(headBuf, expectedMagic);
      const offCount = hdr.numBlocks + 1;
      const offBytes = await this.source.readRange(filename, 64, 64 + offCount * 8);
      const dv = new DataView(offBytes.buffer, offBytes.byteOffset, offBytes.byteLength);
      const offsets = new Float64Array(offCount);
      for (let i = 0; i < offCount; i++) {
        offsets[i] = Number(dv.getBigUint64(i * 8, true));
      }
      return { hdr, offsets, payloadStart: 64 + offCount * 8 };
    }

    async _getMeta(filename) {
      if (this.meta.has(filename)) return this.meta.get(filename);
      if (this.metaPending.has(filename)) return this.metaPending.get(filename);
      const promise = (async () => {
        try {
          const m = await this._readTableMeta(filename, "MMTB414");
          this.meta.set(filename, m);
          return m;
        } finally {
          this.metaPending.delete(filename);
        }
      })();
      this.metaPending.set(filename, promise);
      return promise;
    }

    async _getDtzMeta(dtzFilename) {
      if (!dtzFilename) return null;
      if (this.dtzMeta.has(dtzFilename)) return this.dtzMeta.get(dtzFilename);
      if (this.dtzMetaPending.has(dtzFilename)) return this.dtzMetaPending.get(dtzFilename);
      const promise = (async () => {
        try {
          if (!this.source.hasFile(dtzFilename)) {
            this.dtzMeta.set(dtzFilename, null);
            return null;
          }
          const m = await this._readTableMeta(dtzFilename, "MMDZ414");
          this.dtzMeta.set(dtzFilename, m);
          return m;
        } catch {
          this.dtzMeta.set(dtzFilename, null);
          return null;
        } finally {
          this.dtzMetaPending.delete(dtzFilename);
        }
      })();
      this.dtzMetaPending.set(dtzFilename, promise);
      return promise;
    }

    async _getW5Meta(filename) {
      if (this.w5Meta.has(filename)) return this.w5Meta.get(filename);
      if (this.w5MetaPending.has(filename)) return this.w5MetaPending.get(filename);
      const promise = (async () => {
        try {
          if (!this.source.hasFile(filename)) {
            this.w5Meta.set(filename, null);
            return null;
          }
          const headBuf = await this.source.readRange(filename, 0, 64);
          const hdr = decodeW5Header(headBuf);
          const offCount = hdr.numBlocks + 1;
          const offBytes = await this.source.readRange(filename, 64, 64 + offCount * 8);
          const dv = new DataView(offBytes.buffer, offBytes.byteOffset, offBytes.byteLength);
          const offsets = new Float64Array(offCount);
          for (let i = 0; i < offCount; i++) {
            offsets[i] = Number(dv.getBigUint64(i * 8, true));
          }
          const m = { hdr, offsets, payloadStart: 64 + offCount * 8 };
          this.w5Meta.set(filename, m);
          return m;
        } catch {
          this.w5Meta.set(filename, null);
          return null;
        } finally {
          this.w5MetaPending.delete(filename);
        }
      })();
      this.w5MetaPending.set(filename, promise);
      return promise;
    }

    async _getW5Block(filename, m, blk, cnt) {
      const key = `${filename}:${blk}`;
      if (this.blocks.has(key)) {
        const val = this.blocks.get(key);
        this.blocks.delete(key);
        this.blocks.set(key, val);
        return val;
      }
      if (this.blockPending.has(key)) return this.blockPending.get(key);
      const promise = (async () => {
        try {
          const start = m.payloadStart + m.offsets[blk];
          const end = m.payloadStart + m.offsets[blk + 1];
          const comp = await this.source.readRange(filename, start, end);
          const raw = decodeW5Block(comp, cnt, m.hdr.numClasses);
          if (this.blocks.size >= this.maxBlocks) {
            const oldestKey = this.blocks.keys().next().value;
            this.blocks.delete(oldestKey);
          }
          this.blocks.set(key, raw);
          return raw;
        } finally {
          this.blockPending.delete(key);
        }
      })();
      this.blockPending.set(key, promise);
      return promise;
    }

    async _getBlock(filename, m, blk) {
      const key = `${filename}:${blk}`;
      if (this.blocks.has(key)) {
        const val = this.blocks.get(key);
        this.blocks.delete(key);
        this.blocks.set(key, val);
        return val;
      }
      if (this.blockPending.has(key)) return this.blockPending.get(key);
      const promise = (async () => {
        try {
          const start = m.payloadStart + m.offsets[blk];
          const end = m.payloadStart + m.offsets[blk + 1];
          const comp = await this.source.readRange(filename, start, end);
          const raw = fzstd.decompress(comp);
          if (this.blocks.size >= this.maxBlocks) {
            const oldestKey = this.blocks.keys().next().value;
            this.blocks.delete(oldestKey);
          }
          this.blocks.set(key, raw);
          return raw;
        } finally {
          this.blockPending.delete(key);
        }
      })();
      this.blockPending.set(key, promise);
      return promise;
    }

    async probePosition(position) {
      const loc = locatePosition(position);
      if (!loc.supported) return loc;
      if (loc.trivialDraw) {
        return { supported: true, wdl: 0, cursed: false, dtm: null, dtz: null, filename: null };
      }
      if (!this.source.hasFile(loc.filename)) {
        return { supported: false, reason: "missing-file", filename: loc.filename };
      }
      if (loc.isW5) {
        const m = await this._getW5Meta(loc.filename);
        if (!m) {
          return { supported: false, reason: "missing-file", filename: loc.filename };
        }
        const { hdr } = m;
        let idx = loc.coords[0];
        for (let i = 0; i < hdr.nAxes - 1; i++) {
          const ax = hdr.axisPerm[i];
          idx = idx * loc.dims[ax] + loc.coords[ax];
        }
        const blkSize = 1 << hdr.blockShift;
        const blk = Math.floor(idx / blkSize);
        const inBlk = idx - blk * blkSize;
        const cnt = Math.min(blkSize, hdr.numStates - blk * blkSize);
        const raw = await this._getW5Block(loc.filename, m, blk, cnt);
        const dec = decodeW5Class(raw[inBlk], hdr.numClasses);
        return { supported: true, wdl: dec.wdl, cursed: dec.cursed, dtm: null, dtz: null, filename: loc.filename };
      }
      const m = await this._getMeta(loc.filename);
      const { hdr } = m;
      const blk = Math.floor(loc.index / (1 << hdr.blockShift));
      const inBlk = loc.index - blk * (1 << hdr.blockShift);
      const raw = await this._getBlock(loc.filename, m, blk);
      const decoded = decodeValue(raw, inBlk, hdr.bytesPerState);
      let dtz = null;
      if (decoded.wdl !== 0) {
        if (loc.isPawnless3pc) {
          dtz = decoded.dtm;
        } else if (loc.dtzFilename) {
          const dm = await this._getDtzMeta(loc.dtzFilename);
          if (dm) {
            const dBlk = Math.floor(loc.index / (1 << dm.hdr.blockShift));
            const dInBlk = loc.index - dBlk * (1 << dm.hdr.blockShift);
            const dRaw = await this._getBlock(loc.dtzFilename, dm, dBlk);
            dtz = decodeDtzValue(dRaw, dInBlk, dm.hdr.bytesPerState);
          }
        }
      }
      return { supported: true, wdl: decoded.wdl, cursed: false, dtm: decoded.dtm, dtz, filename: loc.filename };
    }

    async analyzePosition(position, chess) {
      let pieceCount = 0;
      for (let sq = 0; sq < S; sq++) {
        if (position.board[sq]) pieceCount++;
      }
      if (pieceCount > 6) {
        return { supported: false, reason: "too-many-pieces", pieceCount };
      }

      const cur = await this.probePosition(position);

      const actions = [...chess.legalActions(position)];
      const baseEntry = [{
        position: { ...position, halfmove: 0 },
        key: chess.repetitionKey(position),
        status: { check: false, result: "*", reason: "" },
      }];

      const winning = [];
      const drawn = [];
      const losing = [];
      const unknown = [];

      for (const action of actions) {
        const isZeroing =
          (action.capture !== null && action.capture !== undefined) ||
          position.board[action.from]?.type === "P";
        const nextEntry = chess.play(baseEntry, action).at(-1);
        const { notation, status } = nextEntry;
        let outcome, dtm = null, dtz = null, terminal = null, over150 = false;

        if (status.result === "1-0" || status.result === "0-1") {
          outcome = "win";
          dtm = 1;
          dtz = 1;
          terminal = status.reason; // "Checkmate", "Stalemate", or "Both royals captured"
          over150 = false;
        } else if (status.result === "1/2-1/2") {
          outcome = "draw";
          terminal = status.reason || "Draw";
        } else {
          const child = await this.probePosition(nextEntry.position);
          if (!child.supported) {
            unknown.push({
              action,
              san: notation,
              outcome: "unknown",
              dtm: null,
              dtz: null,
              terminal: null,
              over150: false,
            });
            continue;
          }
          if (child.wdl === -1) outcome = "win";
          else if (child.wdl === 0) outcome = "draw";
          else outcome = "loss";
          if (child.dtm !== null) dtm = child.dtm + 1;
          if (outcome !== "draw") {
            if (isZeroing) {
              dtz = child.dtz !== null ? 1 : null;
              over150 = child.dtz !== null ? (child.dtz > 150) : !!child.cursed;
            } else {
              dtz = child.dtz !== null ? child.dtz + 1 : null;
              over150 = dtz !== null
                ? (position.halfmove + dtz > 150)
                : (dtm !== null
                    ? (position.halfmove + dtm > 150)
                    : (!!child.cursed || (cur.supported && cur.wdl === 1 && cur.cursed && outcome === "win")));
            }
          }
        }

        const moveInfo = {
          action,
          san: notation,
          outcome,
          dtm,
          dtz,
          terminal,
          over150,
        };
        if (outcome === "win") winning.push(moveInfo);
        else if (outcome === "draw") drawn.push(moveInfo);
        else losing.push(moveInfo);
      }

      const knownCount = winning.length + drawn.length + losing.length;
      if (!cur.supported && knownCount === 0) {
        return cur;
      }

      const bySan = (a, b) => a.san.localeCompare(b.san);
      const capFirstBySan = (a, b) => {
        const ac = a.action.capture !== null || a.action.promote ? 0 : 1;
        const bc = b.action.capture !== null || b.action.promote ? 0 : 1;
        return ac - bc || bySan(a, b);
      };
      winning.sort((a, b) =>
        (a.over150 ? 1 : 0) - (b.over150 ? 1 : 0) ||
        (a.dtm ?? 9999) - (b.dtm ?? 9999) ||
        (a.dtz ?? 9999) - (b.dtz ?? 9999) ||
        bySan(a, b)
      );
      drawn.sort(capFirstBySan);
      losing.sort((a, b) =>
        (b.over150 ? 1 : 0) - (a.over150 ? 1 : 0) ||
        (b.dtm ?? -1) - (a.dtm ?? -1) ||
        (b.dtz ?? -1) - (a.dtz ?? -1) ||
        bySan(a, b)
      );
      unknown.sort(capFirstBySan);

      const partial = unknown.length > 0;
      let wdl, cursed, dtm, dtz, atLeastDraw = false;
      if (cur.supported) {
        wdl = cur.wdl;
        cursed = !!cur.cursed;
        dtm = cur.dtm;
        dtz = cur.dtz;
      } else {
        if (winning.length > 0) {
          wdl = 1;
          cursed = winning.every(m => m.over150);
          dtm = (!partial && winning.every(m => m.dtm !== null)) ? winning[0].dtm : null;
          dtz = (!partial && winning.every(m => m.dtz !== null)) ? winning[0].dtz : null;
        } else if (!partial) {
          if (drawn.length > 0) {
            wdl = 0;
            cursed = false;
            dtm = null;
            dtz = null;
          } else {
            wdl = -1;
            cursed = losing.some(m => m.over150);
            dtm = losing.every(m => m.dtm !== null) ? losing[0].dtm : null;
            dtz = losing.every(m => m.dtz !== null) ? losing[0].dtz : null;
          }
        } else {
          wdl = null;
          cursed = false;
          dtm = null;
          dtz = null;
        }
        atLeastDraw = partial && winning.length === 0 && drawn.length > 0;
      }

      return {
        supported: true,
        partial,
        atLeastDraw,
        side: position.side,
        wdl,
        cursed,
        dtm,
        dtz,
        filename: cur.filename ?? null,
        winning,
        drawn,
        losing,
        unknown,
      };
    }
  }

  // IndexedDB persistence for user-selected FileSystemDirectoryHandle (zero hardcoded path)
  const IDB_NAME = "mmchess4-tablebases";
  const IDB_STORE = "handles";
  const IDB_KEY = "dir";

  function openHandleDB() {
    if (typeof indexedDB === "undefined") return Promise.resolve(null);
    return new Promise(resolve => {
      const req = indexedDB.open(IDB_NAME, 1);
      req.onupgradeneeded = () => req.result.createObjectStore(IDB_STORE);
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => resolve(null);
    });
  }

  async function saveDirHandle(handle) {
    const db = await openHandleDB();
    if (!db) return;
    await new Promise(resolve => {
      const tx = db.transaction(IDB_STORE, "readwrite");
      tx.objectStore(IDB_STORE).put(handle, IDB_KEY);
      tx.oncomplete = () => resolve();
      tx.onerror = () => resolve();
    });
  }

  async function loadSavedDirHandle() {
    const db = await openHandleDB();
    if (!db) return null;
    return new Promise(resolve => {
      const tx = db.transaction(IDB_STORE, "readonly");
      const req = tx.objectStore(IDB_STORE).get(IDB_KEY);
      req.onsuccess = () => resolve(req.result || null);
      req.onerror = () => resolve(null);
    });
  }

  return {
    PT,
    tbFilename,
    locatePosition,
    FileMapSource,
    DirHandleSource,
    HttpRelativeSource,
    TablebaseReader,
    openDirHandleSource,
    saveDirHandle,
    loadSavedDirHandle,
  };
});
