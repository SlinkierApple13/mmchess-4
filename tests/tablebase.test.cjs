"use strict";

const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const path = require("node:path");

const MM = require("../rules.js");
const TB = require("../tablebase.js");

const TB_DIR = path.resolve(__dirname, "..", "tablebases");
const EXE = path.join(TB_DIR, "mmtb_gen.exe");
const EXE5 = path.join(TB_DIR, "mmtb5_gen.exe");

class NodeDirSource {
  constructor(dir, excludeSet = null) {
    this.dir = dir;
    this.label = dir;
    this.excludeSet = excludeSet;
  }
  hasFile(name) {
    if (this.excludeSet && this.excludeSet.has(name)) return false;
    return fs.existsSync(path.join(this.dir, name));
  }
  async readRange(name, start, end) {
    const fd = fs.openSync(path.join(this.dir, name), "r");
    try {
      const len = end - start;
      const buf = Buffer.allocUnsafe(len);
      const bytesRead = fs.readSync(fd, buf, 0, len, start);
      return new Uint8Array(buf.buffer, buf.byteOffset, bytesRead);
    } finally {
      fs.closeSync(fd);
    }
  }
}

function cppProbe(fen) {
  const out = execFileSync(EXE, ["--probe", fen, "--dir", TB_DIR], { encoding: "utf8" });
  const m = out.match(/Result:\s*(WIN|LOSS|DRAW)\s*\|\s*DTM:\s*(-?\d+)\s*plies\s*\|\s*DTZ:\s*(-?\d+)\s*plies/);
  assert.ok(m, `Unexpected --probe output for ${fen}: ${out}`);
  const wdl = m[1] === "WIN" ? 1 : m[1] === "LOSS" ? -1 : 0;
  const dtm = wdl === 0 ? null : Number(m[2]);
  const dtz = wdl === 0 ? null : Number(m[3]);
  return { wdl, dtm, dtz };
}

function cppProbe5(fen) {
  const out = execFileSync(EXE5, ["--probe", fen, "--dir", TB_DIR], { encoding: "utf8" });
  const m = out.match(/Result:\s*(WIN|CURSED_WIN|DRAW|BLESSED_LOSS|LOSS)\s*\|\s*K=(3|5)/);
  assert.ok(m, `Unexpected --probe5 output for ${fen}: ${out}`);
  const s = m[1];
  const wdl = (s === "WIN" || s === "CURSED_WIN") ? 1 : (s === "LOSS" || s === "BLESSED_LOSS") ? -1 : 0;
  const cursed = s === "CURSED_WIN" || s === "BLESSED_LOSS";
  return { wdl, cursed, numClasses: Number(m[2]) };
}

const TEST_FENS = [
  "4k4/4P4/4K4/9/9/9/9/9/9/9 w - - 0 1",
  "4k4/4P4/4K4/9/9/9/9/9/9/9 b - - 0 1",
  "k8/P8/K8/9/9/9/9/9/9/9 w - - 0 1",
  "k8/P8/1K7/9/9/9/9/9/9/9 b - - 0 1",
  "4k4/9/9/9/9/9/9/4P4/9/4K4 w - - 0 1",
  "4k4/4P4/9/9/9/9/9/9/9/3QK4 w - - 0 1",
  "4K4/9/9/9/9/9/9/9/4p4/4k4 b - - 0 1",
  "4k4/9/9/9/9/9/9/9/9/3QK4 w - - 0 1",
  "4k4/9/9/9/9/9/9/9/9/3KQ4 b - - 0 1",
  "4qk3/9/9/9/9/9/9/9/9/3QK4 w - - 0 1",
  "4k4/3q5/9/9/9/9/9/9/9/3QK4 b - - 0 1",
  "4k4/9/3p5/9/9/9/9/9/9/3QK4 b - - 0 1",
  "4k4/9/9/9/9/9/9/9/1p7/Q3K4 b - - 0 1",
  "4k4/4P4/9/9/9/9/9/4p4/9/4K4 w - - 0 1",
  "4k4/4P4/9/9/9/9/9/4p4/9/4K4 b - - 0 1",
  "4k4/4s4/9/9/9/9/4S4/9/9/4K4 w - - 0 1",
  "4k4/4s4/9/9/9/9/4S4/9/9/4K4 b - - 0 1",
  "4k4/9/9/9/4P4/9/4s4/9/9/4K4 b - - 0 1",
  "4k4/4c4/9/9/9/9/9/4M4/9/4K4 w - - 0 1",
  "4k4/4n4/9/9/9/9/9/4M4/9/4K4 w - - 0 1",
  "4k4/4r4/9/9/9/9/9/4P4/9/4K4 w - - 0 1",
  "4k4/4P4/4P4/9/9/9/9/9/9/4K4 w - - 0 1",
  "k8/P8/1P7/9/9/9/9/9/9/2K6 b - - 0 1",
  "4k4/9/9/9/9/9/9/4B4/4B4/4K4 w - - 0 1",
  "4k4/9/9/9/9/9/9/4B3B/9/4K4 w - - 0 1",
  "4k4/9/9/9/9/9/9/4S4/4M4/4K4 w - - 0 1",
  "4k4/9/9/9/4P4/9/9/7r1/9/4K4 w - - 0 1",
  "4c4/9/4k4/9/4P4/9/9/9/9/4K4 w - - 0 1",
  "K8/9/9/9/9/9/9/k8/9/8M w - - 0 1", // classic K+M vs K cornering
  "9/9/9/9/k8/9/9/9/K2M3n1/9 w - - 0 1", // 183-ply K+M vs K+N
  "2k6/9/9/9/9/9/9/1S7/9/K7m b - - 0 1", // 172-ply K+S vs K+M
];

(async function main() {
  const reader = new TB.TablebaseReader(new NodeDirSource(TB_DIR));

  // 1. Check 2-piece K vs K
  const kvsk = await reader.analyzePosition(MM.parseFEN("4k4/9/9/9/9/9/9/9/9/4K4 w - - 0 1"), MM);
  assert.equal(kvsk.supported, true);
  assert.equal(kvsk.wdl, 0);
  assert.equal(kvsk.winning.length, 0);
  assert.equal(kvsk.losing.length, 0);
  assert.ok(kvsk.drawn.length > 0);
  console.log("PASS: 2-piece K vs K trivial draw");

  // 2. Check >5 pieces returns supported: false cleanly
  const big = await reader.analyzePosition(MM.startPosition(), MM);
  assert.equal(big.supported, false);
  assert.equal(big.reason, "too-many-pieces");
  console.log("PASS: >5 pieces handled cleanly");

  // 3. Cross-check 29 diverse positions + full move-list sorting & parity against mmtb_gen.exe
  for (const fen of TEST_FENS) {
    const pos = MM.parseFEN(fen);
    MM.validatePosition(pos);
    const jsRes = await reader.probePosition(pos);
    const cppRes = cppProbe(fen);
    assert.equal(jsRes.supported, true, `Not supported: ${fen}`);
    assert.equal(jsRes.wdl, cppRes.wdl, `WDL mismatch for ${fen}: ${jsRes.wdl} vs ${cppRes.wdl}`);
    assert.equal(jsRes.dtm, cppRes.dtm, `DTM mismatch for ${fen}: ${jsRes.dtm} vs ${cppRes.dtm}`);
    assert.equal(jsRes.dtz, cppRes.dtz, `DTZ mismatch for ${fen}: ${jsRes.dtz} vs ${cppRes.dtz}`);

    const analysis = await reader.analyzePosition(pos, MM);
    assert.equal(analysis.supported, true);
    assert.equal(analysis.dtz, jsRes.dtz, `Analysis DTZ mismatch for ${fen}`);
    const totalLegal = [...MM.legalActions(pos)].length;
    assert.equal(
      analysis.winning.length + analysis.drawn.length + analysis.losing.length,
      totalLegal,
      `Move count mismatch for ${fen}`
    );

    if (jsRes.wdl === 1) {
      assert.ok(analysis.winning.length > 0, `Expected winning moves for ${fen}`);
      assert.equal(analysis.winning[0].dtm, jsRes.dtm, `Best winning DTM mismatch for ${fen}`);
      for (let i = 1; i < analysis.winning.length; i++) {
        assert.ok(analysis.winning[i - 1].dtm <= analysis.winning[i].dtm, `Winning sort failed for ${fen}`);
      }
    } else if (jsRes.wdl === 0) {
      assert.equal(analysis.winning.length, 0, `Draw position cannot have winning moves: ${fen}`);
      assert.ok(analysis.drawn.length > 0, `Draw position must have drawn moves: ${fen}`);
    } else {
      assert.equal(analysis.winning.length, 0, `Losing position cannot have winning moves: ${fen}`);
      assert.equal(analysis.drawn.length, 0, `Losing position cannot have drawn moves: ${fen}`);
      if (analysis.losing.length > 0) {
        assert.equal(analysis.losing[0].dtm, jsRes.dtm, `Best resistance DTM mismatch for ${fen}`);
        for (let i = 1; i < analysis.losing.length; i++) {
          assert.ok(analysis.losing[i - 1].dtm >= analysis.losing[i].dtm, `Losing sort failed for ${fen}`);
        }
      }
    }
  }
  console.log(`PASS: All ${TEST_FENS.length} 3-piece & 4-piece FENs matched mmtb_gen.exe WDL/DTM/DTZ and sorting rules!`);

  // 4. Verify pawnless 3pc DTZ === DTM and KP_K DTZ < DTM
  const km = await reader.probePosition(MM.parseFEN("K8/9/9/9/9/9/9/k8/9/8M w - - 0 1"));
  assert.equal(km.dtz, km.dtm, "Pawnless 3pc DTZ must equal DTM");
  const kp = await reader.probePosition(MM.parseFEN("4k4/9/9/9/9/9/9/4P4/9/4K4 w - - 0 1"));
  assert.equal(kp.dtz, 1, "Immediate winning pawn push should have DTZ=1");
  assert.ok(kp.dtz < kp.dtm, "KP_K winning pawn push should have DTZ < DTM");

  // 5. Exact 150-ply boundary tests
  // 5a. halfmove=149 with pawn push (zeroing, dtz=1, over150=false) vs quiet King moves (dtz>=2, over150=true)
  const kp149 = await reader.analyzePosition(MM.parseFEN("4k4/9/9/9/9/9/9/4P4/9/4K4 w - - 149 80"), MM);
  const kpZeroMoves = kp149.winning.filter(m => m.action.from === MM.toSquare(4, 2));
  const kpQuietMoves = kp149.winning.filter(m => m.action.from !== MM.toSquare(4, 2));
  assert.ok(kpZeroMoves.length > 0 && kpQuietMoves.length > 0);
  for (const m of kpZeroMoves) {
    assert.equal(m.dtz, 1);
    assert.equal(m.over150, false);
  }
  for (const m of kpQuietMoves) {
    assert.ok(m.dtz >= 2);
    assert.equal(m.over150, true);
  }
  const firstOverIdx = kp149.winning.findIndex(m => m.over150);
  if (firstOverIdx !== -1) {
    for (let i = 0; i < firstOverIdx; i++) assert.equal(kp149.winning[i].over150, false);
    for (let i = firstOverIdx; i < kp149.winning.length; i++) assert.equal(kp149.winning[i].over150, true);
  }

  // 5b. halfmove=149 terminal mate/stalemate (dtz=1, over150=false) vs quiet dtz=2 (148 vs 149) and dtz=3 (147 vs 148)
  const mateFen149 = "k8/9/1K7/2R6/9/9/9/9/9/9 w - - 149 80";
  const mateFen147 = "k8/9/1K7/2R6/9/9/9/9/9/9 w - - 147 80";
  const mateFen148 = "k8/9/1K7/2R6/9/9/9/9/9/9 w - - 148 80";
  const a147 = await reader.analyzePosition(MM.parseFEN(mateFen147), MM);
  const a148 = await reader.analyzePosition(MM.parseFEN(mateFen148), MM);
  const a149 = await reader.analyzePosition(MM.parseFEN(mateFen149), MM);
  const term149 = a149.winning.find(m => m.terminal);
  assert.ok(term149, "Expected terminal mate/stalemate move");
  assert.equal(term149.dtz, 1);
  assert.equal(term149.over150, false);

  const quietDtz3_147 = a147.winning.find(m => !m.terminal && m.dtz === 3);
  const quietDtz3_148 = a148.winning.find(m => !m.terminal && m.dtz === 3);
  assert.ok(quietDtz3_147 && quietDtz3_148, "Expected quiet dtz=3 winning move in K+R vs K");
  assert.equal(quietDtz3_147.over150, false, "147 + 3 <= 150 must not trigger over150");
  assert.equal(quietDtz3_148.over150, true, "148 + 3 > 150 must trigger over150");

  const loss148 = await reader.analyzePosition(MM.parseFEN("k8/9/1K7/3R5/9/9/9/9/9/9 b - - 148 80"), MM);
  const loss149 = await reader.analyzePosition(MM.parseFEN("k8/9/1K7/3R5/9/9/9/9/9/9 b - - 149 80"), MM);
  const quietDtz2_148 = loss148.losing.find(m => !m.terminal && m.dtz === 2);
  const quietDtz2_149 = loss149.losing.find(m => !m.terminal && m.dtz === 2);
  assert.ok(quietDtz2_148 && quietDtz2_149, "Expected quiet dtz=2 losing move in K+R vs K");
  assert.equal(quietDtz2_148.over150, false, "148 + 2 <= 150 must not trigger over150");
  assert.equal(quietDtz2_149.over150, true, "149 + 2 > 150 must trigger over150");

  console.log("PASS: Exact 150-ply boundary, DTZ sorting, and zeroing checks!");

  // 6. Verify 5-piece .mmw5 tables (KQB_KR, KRB_KR, KBB_KN) + 4-piece capture handoff + error reasons
  const TEST_FENS_5PC = [
    // KQB_KR (White stronger, unpowered & powered royals, W/D/L, captures into 4pc)
    "4k4/4r4/9/9/9/9/9/4B4/3Q5/4K4 w - - 0 1",
    "4k4/4r4/9/9/9/9/4Q4/4B4/9/4K4 w - - 0 1",
    "4k4/4r4/9/9/9/9/4B4/9/9/3QK4 w - - 0 1",
    "4k4/9/3r5/9/9/9/9/4B4/3K5/3Q5 w - - 0 1",
    "4k4/9/9/9/9/4r4/3B5/4Q4/9/4K4 w - - 0 1", // e4 rook capturable by Qd2 -> 4pc DTM/DTZ
    "k8/9/1K7/3Q5/2B6/9/9/9/9/7r1 w - - 0 1", // WIN
    "k8/9/1K7/3Q5/2B6/9/9/9/9/7r1 b - - 0 1", // LOSS
    "k8/9/1K7/9/2B6/9/9/9/9/3Q3r1 w - - 0 1", // Q on own back rank -> K powered
    // KQB_KR (Black stronger -> FLIP_Y color/rank mirror)
    "4k4/3q5/4b4/9/9/9/9/9/4R4/4K4 b - - 0 1",
    "7R1/9/9/9/9/9/2b6/3q5/2k6/K8 b - - 0 1", // WIN
    "7R1/9/9/9/9/9/2b6/3q5/2k6/K8 w - - 0 1", // LOSS
    "R8/9/9/9/9/9/2b6/3q5/9/K2k5 b - - 0 1",
    // KRB_KR (K=3, White & Black stronger, W/D/L)
    "4k4/4r4/9/9/9/9/4B4/4R4/9/4K4 w - - 0 1",
    "k8/9/1K7/2R6/3B5/9/9/9/9/7r1 w - - 0 1", // WIN
    "k8/9/1K7/2R6/3B5/9/9/9/9/7r1 b - - 0 1", // LOSS
    "7R1/9/9/9/9/9/3b5/2r6/2k6/K8 b - - 0 1", // Black WIN
    "7R1/9/9/9/9/9/3b5/2r6/2k6/K8 w - - 0 1", // White DRAW
    // KBB_KN (same_ab=true, PAIR90_IDX, K=5, W/D/L)
    "4k4/4n4/9/9/9/9/4B4/4B4/9/4K4 w - - 0 1",
    "k8/9/1K7/2B6/3B5/9/9/9/9/7n1 w - - 0 1", // WIN
    "k8/9/1K7/2B6/3B5/9/9/9/9/7n1 b - - 0 1", // LOSS
    "7N1/9/9/9/9/9/3b5/2b6/2k6/K8 w - - 0 1", // White LOSS (Black stronger)
  ];

  const seen5Outcomes = new Set();
  let checkedCapture4pc = false;
  for (const fen of TEST_FENS_5PC) {
    const pos = MM.parseFEN(fen);
    MM.validatePosition(pos);
    const jsRes = await reader.probePosition(pos);
    const cppRes = cppProbe5(fen);
    assert.equal(jsRes.supported, true, `5pc not supported: ${fen}`);
    assert.equal(jsRes.wdl, cppRes.wdl, `5pc WDL mismatch for ${fen}: ${jsRes.wdl} vs ${cppRes.wdl}`);
    assert.equal(!!jsRes.cursed, cppRes.cursed, `5pc cursed mismatch for ${fen}`);
    assert.equal(jsRes.dtm, null, `5pc dtm should be null for ${fen}`);
    assert.equal(jsRes.dtz, null, `5pc dtz should be null for ${fen}`);
    seen5Outcomes.add(jsRes.wdl);

    const analysis = await reader.analyzePosition(pos, MM);
    assert.equal(analysis.supported, true);
    const totalLegal = [...MM.legalActions(pos)].length;
    assert.equal(
      analysis.winning.length + analysis.drawn.length + analysis.losing.length,
      totalLegal,
      `5pc move count mismatch for ${fen}`
    );

    if (jsRes.wdl === 1) {
      assert.ok(analysis.winning.length > 0, `5pc WIN must have winning moves: ${fen}`);
    } else if (jsRes.wdl === 0) {
      assert.equal(analysis.winning.length, 0, `5pc DRAW cannot have winning moves: ${fen}`);
      assert.ok(analysis.drawn.length > 0, `5pc DRAW must have drawn moves: ${fen}`);
    } else {
      assert.equal(analysis.winning.length, 0, `5pc LOSS cannot have winning moves: ${fen}`);
      assert.equal(analysis.drawn.length, 0, `5pc LOSS cannot have drawn moves: ${fen}`);
    }

    for (const m of [...analysis.winning, ...analysis.drawn, ...analysis.losing]) {
      if (m.action.capture !== null && m.action.capture !== undefined) {
        if (!m.terminal && m.outcome !== "draw") {
          assert.notEqual(m.dtm, null, `4pc capture should attach DTM in ${fen} (${m.san})`);
          assert.notEqual(m.dtz, null, `4pc capture should attach DTZ in ${fen} (${m.san})`);
          checkedCapture4pc = true;
        }
      } else if (!m.terminal) {
        assert.equal(m.dtm, null, `Quiet 5pc move should have dtm=null in ${fen} (${m.san})`);
        assert.equal(m.dtz, null, `Quiet 5pc move should have dtz=null in ${fen} (${m.san})`);
      }
    }
  }
  assert.ok(seen5Outcomes.has(1) && seen5Outcomes.has(0) && seen5Outcomes.has(-1), "Expected WIN/DRAW/LOSS coverage in 5pc tests");
  assert.ok(checkedCapture4pc, "Expected at least one non-draw 4pc capture move from a 5pc position");

  const missing5Reader = new TB.TablebaseReader(new NodeDirSource(TB_DIR, new Set(["KQS_KN.mmw5"])));
  const miss5 = await missing5Reader.analyzePosition(MM.parseFEN("4k4/4n4/9/9/9/9/9/4S4/4Q4/4K4 w - - 0 1"), MM);
  assert.equal(miss5.supported, false);
  assert.equal(miss5.reason, "missing-file");
  assert.equal(miss5.filename, "KQS_KN.mmw5");

  const pawn5 = await reader.analyzePosition(MM.parseFEN("4k4/9/9/9/9/9/9/4P4/3BB4/4K4 w - - 0 1"), MM);
  assert.equal(pawn5.supported, false);
  assert.equal(pawn5.reason, "pawn-5pc");

  console.log(`PASS: All ${TEST_FENS_5PC.length} 5-piece .mmw5 FENs, 4-piece capture handoffs, and error cases verified!`);

  // 7. Partial-knowledge fallback tests (6pc -> 5pc, 5pc pawn/uninstalled -> 4pc, never all-unknown)
  const cap6WinPos = MM.parseFEN("k8/9/1K7/3Q5/2B6/1n7/9/9/9/7r1 w - - 0 1");
  const cap6Win = await reader.analyzePosition(cap6WinPos, MM);
  assert.equal(cap6Win.supported, true);
  assert.equal(cap6Win.partial, true);
  assert.equal(cap6Win.wdl, 1);
  assert.ok(cap6Win.winning.some(m => m.san === "Bxb4"), "6pc capture into KQB_KR should be in winning");
  assert.ok(cap6Win.unknown.length > 0, "Quiet 6pc moves should be unknown");
  assert.equal(
    cap6Win.winning.length + cap6Win.drawn.length + cap6Win.losing.length + cap6Win.unknown.length,
    [...MM.legalActions(cap6WinPos)].length
  );

  const cap6UnknownPos = MM.parseFEN("4k4/4r4/4n4/3B5/9/9/4Q4/9/9/4K4 w - - 0 1");
  const cap6Unknown = await reader.analyzePosition(cap6UnknownPos, MM);
  assert.equal(cap6Unknown.supported, true);
  assert.equal(cap6Unknown.partial, true);
  assert.equal(cap6Unknown.wdl, null);
  assert.ok(cap6Unknown.losing.length > 0 && cap6Unknown.unknown.length > 0);

  const noCap6 = await reader.analyzePosition(MM.parseFEN("4k4/4r4/9/9/9/9/4B4/3N5/4S4/4K4 w - - 0 1"), MM);
  assert.equal(noCap6.supported, false);
  assert.equal(noCap6.reason, "too-many-pieces");

  const missingPawn5Reader = new TB.TablebaseReader(new NodeDirSource(TB_DIR, new Set(["KRP_KR.mmw5"])));
  const pawn5CapPos = MM.parseFEN("4k4/9/4r4/9/9/4R4/4P4/9/9/4K4 w - - 0 1");
  const pawn5Cap = await missingPawn5Reader.analyzePosition(pawn5CapPos, MM);
  assert.equal(pawn5Cap.supported, true);
  assert.equal(pawn5Cap.partial, true);
  assert.equal(pawn5Cap.wdl, 1);
  const rx = pawn5Cap.winning.find(m => m.san === "Rxe7+");
  assert.ok(rx, "5pc pawn capture into KR_KP should be in winning");
  assert.notEqual(rx.dtm, null);
  assert.equal(rx.dtz, 1);
  assert.ok(pawn5Cap.unknown.length > 0);

  const miss5CapPos = MM.parseFEN("4k4/9/4n4/4S4/9/9/9/9/4Q4/4K4 w - - 0 1");
  const miss5Cap = await missing5Reader.analyzePosition(miss5CapPos, MM);
  assert.equal(miss5Cap.supported, true);
  assert.equal(miss5Cap.partial, true);
  assert.equal(miss5Cap.wdl, 1);
  const sx = miss5Cap.winning.find(m => m.san === "Sxe7+");
  assert.ok(sx && sx.dtm !== null && sx.dtz === 1);
  assert.ok(miss5Cap.unknown.length > 0);

  console.log("PASS: Partial-knowledge 6-piece & 5-piece Book fallback and no-all-unknown rules verified!");
})();
