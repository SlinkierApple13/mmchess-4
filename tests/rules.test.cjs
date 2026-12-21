"use strict";

const assert = require("node:assert/strict");
const MMChess4 = require("../rules.js");

const sq = name => {
  const file = MMChess4.files.indexOf(name[0]);
  const rank = Number(name.slice(1));
  const idx = MMChess4.toSquare(file, rank);
  assert.notEqual(idx, -1, `Invalid square name ${name}`);
  return idx;
};

function test(name, fn) {
  try {
    fn();
    console.log(`PASS: ${name}`);
  } catch (err) {
    console.error(`FAIL: ${name}`);
    throw err;
  }
}

test("1. Initial board setup (9x10), piece counts, a0 dark parity, c0=M d0=Q e0=K f0=S", () => {
  const pos = MMChess4.startPosition();
  assert.equal(MMChess4.cols, 9);
  assert.equal(MMChess4.rows, 10);
  assert.equal(MMChess4.area, 90);
  assert.equal(MMChess4.files, "abcdefghi");
  assert.equal(MMChess4.isDarkSquare(sq("a0")), true);
  assert.equal(MMChess4.isDarkSquare(sq("b0")), false);
  assert.equal(MMChess4.isDarkSquare(sq("g0")), true);
  assert.equal(MMChess4.isDarkSquare(sq("e1")), false);
  assert.equal(MMChess4.isDarkSquare(sq("i9")), false);
  assert.equal(MMChess4.isDarkSquare(sq("a9")), false);

  assert.deepEqual(pos.board[sq("c0")], { side: "w", type: "M" });
  assert.deepEqual(pos.board[sq("d0")], { side: "w", type: "Q" });
  assert.deepEqual(pos.board[sq("e0")], { side: "w", type: "K" });
  assert.deepEqual(pos.board[sq("f0")], { side: "w", type: "S" });
  assert.deepEqual(pos.board[sq("g0")], { side: "w", type: "B" });
  assert.deepEqual(pos.board[sq("e1")], { side: "w", type: "B" });
  assert.deepEqual(pos.board[sq("b1")], { side: "w", type: "N" });
  assert.deepEqual(pos.board[sq("h1")], { side: "w", type: "N" });

  assert.deepEqual(pos.board[sq("c9")], { side: "b", type: "M" });
  assert.deepEqual(pos.board[sq("d9")], { side: "b", type: "Q" });
  assert.deepEqual(pos.board[sq("e9")], { side: "b", type: "K" });
  assert.deepEqual(pos.board[sq("f9")], { side: "b", type: "S" });
  assert.deepEqual(pos.board[sq("h8")], { side: "b", type: "N" });

  let whiteCount = 0;
  let blackCount = 0;
  for (const p of pos.board) {
    if (p?.side === "w") whiteCount++;
    if (p?.side === "b") blackCount++;
  }
  assert.equal(whiteCount, 21);
  assert.equal(blackCount, 21);
  assert.equal(MMChess4.fen(pos), "rcmqksbcr/1n2b2n1/ppppppppp/9/9/9/9/PPPPPPPPP/1N2B2N1/RCMQKSBCR w - - 0 1");
});

test("2. FEN parsing: 6-field, 4-field, 2-field, 9 empty rows, reject 0 empty row and invalid widths", () => {
  const f6 = MMChess4.parseFEN("rcmqksbcr/1n2b2n1/ppppppppp/9/9/9/9/PPPPPPPPP/1N2B2N1/RCMQKSBCR w - - 4 12");
  assert.equal(f6.side, "w");
  assert.equal(f6.halfmove, 4);
  assert.equal(f6.fullmove, 12);

  const f4 = MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/9/4K4 b 7 3");
  assert.equal(f4.side, "b");
  assert.equal(f4.halfmove, 7);
  assert.equal(f4.fullmove, 3);
  assert.equal(MMChess4.placementFEN(f4), "4k4/9/9/9/9/9/9/9/9/4K4");

  const f2 = MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/9/4K4 b");
  assert.equal(f2.side, "b");
  assert.equal(f2.halfmove, 0);
  assert.equal(f2.fullmove, 1);

  assert.throws(() => MMChess4.parseFEN("4k4/0/0/0/0/0/0/0/0/4K4 w"));
  assert.throws(() => MMChess4.parseFEN("4k4/9/9/9 w"));
  assert.throws(() => MMChess4.parseFEN("4k3/9/9/9/9/9/9/9/9/4K4 w"));
  assert.throws(() => MMChess4.parseFEN("4k5/9/9/9/9/9/9/9/9/4K4 w"));
  assert.throws(() => MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/9/4K4 x"));
});

test("3. Powered King becomes King + Rook (Dragon King), no diagonal slides > 1, no duplicates", () => {
  // White K at c4 (2K6, powered), Q at d0 (3Q5, back rank), Black k at a9 (k8)
  const pos = MMChess4.parseFEN("k8/9/9/9/9/2K6/9/9/9/3Q5 w - - 0 1");
  assert.equal(MMChess4.isRoyalPowered(pos.board, sq("c4")), true);
  assert.equal(MMChess4.isRoyalPowered(pos.board, sq("d0")), false);

  const kMoves = [...MMChess4.legalActions(pos, { from: sq("c4") })];
  const dests = kMoves.map(m => MMChess4.squareName(m.to));
  assert.equal(new Set(dests).size, dests.length);
  // Orthogonal slides in all 4 directions
  assert.ok(dests.includes("c9"));
  assert.ok(dests.includes("c0"));
  assert.ok(dests.includes("a4"));
  assert.ok(dests.includes("i4"));
  // Diagonal 1-step only, not 2-step diagonal
  assert.ok(dests.includes("b5"));
  assert.ok(dests.includes("d3"));
  assert.ok(!dests.includes("a6"));
  assert.ok(!dests.includes("e2"));
  // 4 diagonals + 9 vertical + 8 horizontal = 21
  assert.equal(kMoves.length, 21);

  // Powered King delivers orthogonal check backward
  const posCheck = MMChess4.parseFEN("9/9/9/9/9/2K6/9/9/2k6/3Q5 b - - 0 1");
  assert.equal(MMChess4.inCheck(posCheck, "b"), true);

  // King on own back rank is NOT powered
  const posBack = MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/9/3QK4 w - - 0 1");
  assert.equal(MMChess4.isRoyalPowered(posBack.board, sq("e0")), false);
  assert.equal([...MMChess4.legalActions(posBack, { from: sq("e0") })].length, 4); // d1, e1, f1, f0

  // Queen off back rank -> King loses Rook slides and reverts to 1-step King
  const posNoPower = MMChess4.parseFEN("k8/9/9/9/9/2K6/9/9/3Q5/9 w - - 0 1");
  assert.equal(MMChess4.isRoyalPowered(posNoPower.board, sq("c4")), false);
  assert.equal([...MMChess4.legalActions(posNoPower, { from: sq("c4") })].length, 8);
});

test("4. Powered Queen becomes King + Bishop (Dragon Horse), no orthogonal slides > 1, no duplicates", () => {
  // White Q at d4 (3Q5, powered), K at e0 (4K4, back rank), Black k at a9 (k8)
  const pos = MMChess4.parseFEN("k8/9/9/9/9/3Q5/9/9/9/4K4 w - - 0 1");
  assert.equal(MMChess4.isRoyalPowered(pos.board, sq("d4")), true);
  assert.equal(MMChess4.isRoyalPowered(pos.board, sq("e0")), false);

  const qMoves = [...MMChess4.legalActions(pos, { from: sq("d4") })];
  const dests = qMoves.map(m => MMChess4.squareName(m.to));
  assert.equal(new Set(dests).size, dests.length);
  // Diagonal slides in all 4 directions
  assert.ok(dests.includes("i9")); // NE
  assert.ok(dests.includes("a7")); // NW
  assert.ok(dests.includes("h0")); // SE
  assert.ok(dests.includes("a1")); // SW
  // Orthogonal 1-step only, not 2-step orthogonal
  assert.ok(dests.includes("d5"));
  assert.ok(dests.includes("d3"));
  assert.ok(dests.includes("c4"));
  assert.ok(dests.includes("e4"));
  assert.ok(!dests.includes("d6"));
  assert.ok(!dests.includes("d2"));
  assert.ok(!dests.includes("b4"));
  assert.ok(!dests.includes("f4"));
  // 4 orthogonals + (5 NE + 3 NW + 4 SE + 3 SW = 15) diagonals = 19
  assert.equal(qMoves.length, 19);

  // Powered Queen delivers diagonal check
  const posCheck = MMChess4.parseFEN("9/9/9/9/9/3Q5/9/1k7/9/4K4 b - - 0 1");
  assert.equal(MMChess4.inCheck(posCheck, "b"), true);

  // When King leaves back rank, Queen reverts to 1-step movement
  const posUnpowered = MMChess4.parseFEN("k8/9/9/9/9/3Q5/9/9/4K4/9 w - - 0 1");
  assert.equal(MMChess4.isRoyalPowered(posUnpowered.board, sq("d4")), false);
  assert.equal([...MMChess4.legalActions(posUnpowered, { from: sq("d4") })].length, 8);
});

test("5. Marquis: Wazir (1-step orthogonal) + Knight (2x1 leap), attacks, check & SAN", () => {
  // White M at d4 (3M5), Black k at a9 (k8), White K at e0 (4K4)
  const pos = MMChess4.parseFEN("k8/9/9/9/9/3M5/9/9/9/4K4 w - - 0 1");
  const mMoves = [...MMChess4.legalActions(pos, { from: sq("d4") })];
  const dests = mMoves.map(m => MMChess4.squareName(m.to));
  assert.equal(new Set(dests).size, 12);
  for (const ortho of ["d5", "d3", "c4", "e4"]) assert.ok(dests.includes(ortho));
  for (const leap of ["e6", "f5", "f3", "e2", "c2", "b3", "b5", "c6"]) assert.ok(dests.includes(leap));
  assert.ok(!dests.includes("c5"));
  assert.ok(!dests.includes("e5"));

  // Friendly wall blocks 1-step orthogonal moves, while Knight jumps still work
  const posWalled = MMChess4.parseFEN("k8/9/9/9/3P5/2PMP4/3P5/9/9/4K4 w - - 0 1");
  const walledDests = [...MMChess4.legalActions(posWalled, { from: sq("d4") })].map(m => MMChess4.squareName(m.to));
  assert.equal(walledDests.length, 8);

  // Marquis gives check orthogonally and by Knight jump, and emits SAN 'M'
  let g = MMChess4.startGame(pos);
  g = MMChess4.play(g, { from: sq("d4"), to: sq("b5"), capture: null, lunge: false, promote: null });
  assert.equal(g.at(-1).notation, "Mb5");

  const posKnightCheck = MMChess4.parseFEN("k8/9/1M7/9/9/9/9/9/9/4K4 b - - 0 1");
  assert.equal(MMChess4.inCheck(posKnightCheck, "b"), true);
  const posOrthoCheck = MMChess4.parseFEN("kM7/9/9/9/9/9/9/9/9/4K4 b - - 0 1");
  assert.equal(MMChess4.inCheck(posOrthoCheck, "b"), true);
});

test("6. Spearman: 1-step, 2-step quiet, 1-step capture, NO 2-step landing capture, lunge & disambiguation", () => {
  // White S at c4 (2S1p4 -> c4 is index 2, e4 is index 4), Black p at c6 (2p6) and e4
  const pos = MMChess4.parseFEN("4k4/9/9/2p6/9/2S1p4/9/9/9/4K4 w - - 0 1");
  const moves = [...MMChess4.legalActions(pos, { from: sq("c4") })];

  // Quiet 1-step to c5 AND lunge capture to c5 removing c6 must both exist
  const quietC5 = moves.find(m => m.to === sq("c5") && !m.lunge);
  const lungeC5 = moves.find(m => m.to === sq("c5") && m.lunge && m.capture === sq("c6"));
  assert.ok(quietC5);
  assert.ok(lungeC5);
  assert.equal(moves.some(m => m.to === sq("c6") || m.to === sq("e4")), false);

  let g = MMChess4.startGame(pos);
  g = MMChess4.play(g, lungeC5);
  assert.equal(g.at(-1).notation, "Sc5*");
  assert.equal(g.at(-1).position.board[sq("c6")], null);
  assert.deepEqual(g.at(-1).position.board[sq("c5")], { side: "w", type: "S" });
  assert.equal(g.at(-1).position.board[sq("c4")], null);

  // Blocked intermediate square prevents 2-step move, lunge, and 2-away attack
  const posBlocked = MMChess4.parseFEN("4k4/9/9/9/9/2p6/2P6/2S6/9/4K4 w - - 0 1");
  const blockedMoves = [...MMChess4.legalActions(posBlocked, { from: sq("c2") })];
  assert.equal(blockedMoves.some(m => m.to === sq("c4") || m.capture === sq("c4")), false);

  // Disambiguation when two Spearmen lunge onto the same intermediate square d3
  const posExact = MMChess4.parseFEN("4k4/9/9/9/9/2p1p4/9/2S1S4/9/4K4 w - - 0 1");
  let g2 = MMChess4.startGame(posExact);
  g2 = MMChess4.play(g2, { from: sq("c2"), to: sq("d3"), capture: sq("e4"), lunge: true, promote: null });
  assert.equal(g2.at(-1).notation, "Scd3*");
});

test("7. Catapult: orthogonal quiet slides, screen capture, blocked by 2nd screen", () => {
  // White C at c2, friendly P at c4 (screen), enemy p at c7, enemy r at c8, enemy p at e2 (no screen)
  const pos = MMChess4.parseFEN("4k4/2r6/2p6/9/9/2P6/9/2C1p4/9/4K4 w - - 0 1");
  const cMoves = [...MMChess4.legalActions(pos, { from: sq("c2") })];
  const dests = cMoves.map(m => MMChess4.squareName(m.to));
  assert.ok(dests.includes("c3"));
  assert.ok(!dests.includes("c4"));
  assert.ok(!dests.includes("c5"));
  assert.ok(dests.includes("c7"));
  assert.ok(!dests.includes("c8"));
  assert.ok(dests.includes("d2"));
  assert.ok(!dests.includes("e2"));
});

test("8. Pawn: forward 1/2, no backward move, diagonal capture, territory & attack block on double step", () => {
  // White P at c4, Black r at a5 (r8) attacking rank 5 (c5)
  const posAttackedMid = MMChess4.parseFEN("4k4/9/9/9/r8/2P6/9/9/9/4K4 w - - 0 1");
  const pC4 = [...MMChess4.legalActions(posAttackedMid, { from: sq("c4") })].map(m => MMChess4.squareName(m.to));
  assert.ok(pC4.includes("c5"));
  assert.ok(!pC4.includes("c3"));
  assert.ok(!pC4.includes("c6"));

  // Discovered attack on intermediate square c5 when P lifts from c4 exposing Black r at c2
  const posDiscovered = MMChess4.parseFEN("4k4/9/9/9/9/2P6/9/2r6/9/4K4 w - - 0 1");
  const pDisc = [...MMChess4.legalActions(posDiscovered, { from: sq("c4") })].map(m => MMChess4.squareName(m.to));
  assert.ok(pDisc.includes("c5"));
  assert.ok(!pDisc.includes("c6"));

  // Territory block on intermediate square e7 for e6 -> e8 double step
  const posTerr = MMChess4.parseFEN("4k4/9/9/4P4/9/9/9/9/9/4K4 w - - 0 1");
  const pE6 = [...MMChess4.legalActions(posTerr, { from: sq("e6") })].map(m => MMChess4.squareName(m.to));
  assert.ok(pE6.includes("e7"));
  assert.ok(!pE6.includes("e5"));
  assert.ok(!pE6.includes("e8"));
});

test("9. Pawn promotion: ranks 7-8 (B,N,C,none), final rank 9 (R,S,M,B,N,C,none), no backward move", () => {
  // White P at b8 (1P7)
  const pos = MMChess4.parseFEN("4k4/1P7/9/9/9/9/9/9/9/4K4 w - - 0 1");
  const movesFromB8 = [...MMChess4.legalActions(pos, { from: sq("b8") })];
  const toB9 = movesFromB8.filter(m => m.to === sq("b9")).map(m => m.promote);
  assert.deepEqual(toB9, [null, "R", "S", "M", "B", "N", "C"]);
  assert.equal(movesFromB8.filter(m => m.to === sq("b7")).length, 0);

  // Enemy territory rank 7->8 (B, N, C, none)
  const posMid = MMChess4.parseFEN("4k4/9/1P7/9/9/9/9/9/9/4K4 w - - 0 1");
  const toB8 = [...MMChess4.legalActions(posMid, { from: sq("b7") })].filter(m => m.to === sq("b8")).map(m => m.promote);
  assert.deepEqual(toB8, [null, "B", "N", "C"]);

  // Black Pawn at b1 reaching rank 0 gets R, S, M, B, N, C, null
  const posBlack = MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/1p7/4K4 b - - 0 1");
  const bToB0 = [...MMChess4.legalActions(posBlack, { from: sq("b1") })].filter(m => m.to === sq("b0")).map(m => m.promote);
  assert.deepEqual(bToB0, [null, "R", "S", "M", "B", "N", "C"]);

  // Both non-promoting and promoting pawn moves reset halfmove to 0 (including :M)
  const posHalf = MMChess4.parseFEN("4k4/1P7/9/9/9/9/9/9/9/4K4 w - - 50 30");
  let gKeep = MMChess4.startGame(posHalf);
  gKeep = MMChess4.play(gKeep, { from: sq("b8"), to: sq("b9"), capture: null, lunge: false, promote: null });
  assert.equal(gKeep.at(-1).position.halfmove, 0);
  assert.equal(gKeep.at(-1).notation, "b9");

  let gPromo = MMChess4.startGame(posHalf);
  gPromo = MMChess4.play(gPromo, { from: sq("b8"), to: sq("b9"), capture: null, lunge: false, promote: "M" });
  assert.equal(gPromo.at(-1).position.halfmove, 0);
  assert.equal(gPromo.at(-1).notation, "b9:M");
});

test("10. Dual royals and check rules", () => {
  // Black has both q (c9) and k (d9); White R on c0 captures q -> sole k at d9 in check (+)
  const posBoth = MMChess4.parseFEN("2qk5/9/9/9/9/9/9/9/9/2RK5 w - - 0 1");
  assert.equal(MMChess4.inCheck(posBoth, "b"), false);
  let g = MMChess4.startGame(posBoth);
  g = MMChess4.play(g, { from: sq("c0"), to: sq("c9"), capture: sq("c9"), lunge: false, promote: null });
  assert.equal(g.at(-1).notation, "Rxc9+");
  assert.equal(g.at(-1).status.check, true);
  const kMoves = [...MMChess4.legalActions(g.at(-1).position)].map(m => MMChess4.squareName(m.to));
  assert.ok(!kMoves.includes("e9"));
  assert.ok(kMoves.includes("d8"));
  assert.ok(kMoves.includes("e8"));
});

test("11. Checkmate (#) wins, Stalemate (=) wins, precedence over 150-ply", () => {
  // Checkmate: Black sole k at a9 (k8), White K at b7 (1K7), White R at h8 (7R1) -> plays Rh9#
  const matePos = MMChess4.parseFEN("k8/7R1/1K7/9/9/9/9/9/9/9 w - - 149 75");
  let gMate = MMChess4.startGame(matePos);
  gMate = MMChess4.play(gMate, { from: sq("h8"), to: sq("h9"), capture: null, lunge: false, promote: null });
  assert.equal(gMate.at(-1).notation, "Rh9#");
  assert.equal(gMate.at(-1).status.result, "1-0");
  assert.equal(gMate.at(-1).status.reason, "Checkmate");

  // Stalemate: Black sole k at a9 (k8), White K at a7 (K8), White R at c0 (2R6) -> plays Rb0=
  const stalePos = MMChess4.parseFEN("k8/9/K8/9/9/9/9/9/9/2R6 w - - 149 75");
  let gStale = MMChess4.startGame(stalePos);
  gStale = MMChess4.play(gStale, { from: sq("c0"), to: sq("b0"), capture: null, lunge: false, promote: null });
  assert.equal(gStale.at(-1).notation, "Rb0=");
  assert.equal(gStale.at(-1).status.result, "1-0");
  assert.equal(gStale.at(-1).status.reason, "Stalemate");
});

test("12. 150-ply draw: resets on capture, lunge, and pawn move", () => {
  const pos148 = MMChess4.parseFEN("4k4/9/9/9/9/9/9/4P4/9/4K4 w - - 148 75");
  let g = MMChess4.startGame(pos148);
  g = MMChess4.play(g, { from: sq("e0"), to: sq("f0"), capture: null, lunge: false, promote: null });
  assert.equal(g.at(-1).position.halfmove, 149);
  assert.equal(g.at(-1).status.result, "*");
  g = MMChess4.play(g, { from: sq("e9"), to: sq("d9"), capture: null, lunge: false, promote: null });
  assert.equal(g.at(-1).position.halfmove, 150);
  assert.equal(g.at(-1).status.result, "1/2-1/2");
  assert.equal(g.at(-1).status.reason, "150 plies without capture or pawn move");

  const pos149 = MMChess4.parseFEN("4k4/9/9/9/9/9/9/4P4/9/4K4 w - - 149 75");
  let gPawn = MMChess4.startGame(pos149);
  gPawn = MMChess4.play(gPawn, { from: sq("e2"), to: sq("e3"), capture: null, lunge: false, promote: null });
  assert.equal(gPawn.at(-1).position.halfmove, 0);
  assert.equal(gPawn.at(-1).status.result, "*");

  const posLunge = MMChess4.parseFEN("4k4/9/9/9/9/4p4/9/4S4/9/4K4 w - - 149 75");
  let gLunge = MMChess4.startGame(posLunge);
  gLunge = MMChess4.play(gLunge, { from: sq("e2"), to: sq("e3"), capture: sq("e4"), lunge: true, promote: null });
  assert.equal(gLunge.at(-1).position.halfmove, 0);
  assert.equal(gLunge.at(-1).status.result, "*");
});

test("13. Threefold repetition draw (3rd occurrence, including non-consecutive)", () => {
  let g = MMChess4.startGame();
  const cycle = [
    { from: sq("b1"), to: sq("c3"), capture: null, lunge: false, promote: null },
    { from: sq("b8"), to: sq("c6"), capture: null, lunge: false, promote: null },
    { from: sq("c3"), to: sq("b1"), capture: null, lunge: false, promote: null },
    { from: sq("c6"), to: sq("b8"), capture: null, lunge: false, promote: null },
  ];
  for (const m of cycle) g = MMChess4.play(g, m);
  assert.equal(g.at(-1).status.result, "*");
  for (const m of cycle) g = MMChess4.play(g, m);
  assert.equal(g.at(-1).status.result, "1/2-1/2");
  assert.equal(g.at(-1).status.reason, "Threefold repetition");
});

test("14. PGN round-trip, Variant 4.14 tag, annotated state export, and agreeDraw", () => {
  const custom = MMChess4.parseFEN("4k4/1P7/9/9/9/4p4/9/4S4/9/4K4 w - - 0 1");
  let g = MMChess4.startGame(custom);
  g = MMChess4.play(g, { from: sq("e2"), to: sq("e3"), capture: sq("e4"), lunge: true, promote: null }); // Se3*
  g = MMChess4.play(g, { from: sq("e9"), to: sq("f9"), capture: null, lunge: false, promote: null }); // Kf9
  g = MMChess4.play(g, { from: sq("b8"), to: sq("b9"), capture: null, lunge: false, promote: "M" }); // b9:M
  g = MMChess4.play(g, { from: sq("f9"), to: sq("f8"), capture: null, lunge: false, promote: null }); // Kf8
  g = MMChess4.agreeDraw(g);

  const pgnText = MMChess4.pgn(g);
  assert.ok(pgnText.includes('[Variant "MMChess 4.14"]'));
  const parsed = MMChess4.parsePGN(pgnText);
  assert.equal(parsed.length, g.length);
  assert.equal(MMChess4.fen(parsed.at(-1).position), MMChess4.fen(g.at(-1).position));
  assert.equal(parsed.at(-1).status.result, "1/2-1/2");
  assert.equal(parsed.at(-1).status.reason, "Draw by agreement");

  const annotated = MMChess4.pgn(g, { annotateFEN: true, event: "Annotated Test" });
  const commentFens = [...annotated.matchAll(/\{ ([^}]+) \}/g)].map(m => m[1]);
  assert.equal(commentFens.length, g.length - 1);
  for (let i = 1; i < g.length; i++) {
    assert.equal(commentFens[i - 1], MMChess4.fen(g[i].position));
  }
  const reparsed = MMChess4.parsePGN(annotated);
  assert.equal(reparsed.length, g.length);
  assert.equal(MMChess4.fen(reparsed.at(-1).position), MMChess4.fen(g.at(-1).position));
});

test("15. Resign ends game for player at turn and round-trips through PGN", () => {
  // White to move resigns -> Black wins (0-1)
  let gW = MMChess4.startGame();
  gW = MMChess4.resign(gW);
  assert.equal(gW.at(-1).status.result, "0-1");
  assert.equal(gW.at(-1).status.reason, "White resigned");
  assert.throws(() => MMChess4.resign(gW));

  // Black to move resigns -> White wins (1-0)
  let gB = MMChess4.startGame();
  gB = MMChess4.play(gB, { from: sq("e2"), to: sq("e4"), capture: null, lunge: false, promote: null });
  gB = MMChess4.resign(gB);
  assert.equal(gB.at(-1).status.result, "1-0");
  assert.equal(gB.at(-1).status.reason, "Black resigned");

  const pgnText = MMChess4.pgn(gB);
  assert.ok(pgnText.includes('[Termination "Black resigned"]'));
  const parsed = MMChess4.parsePGN(pgnText);
  assert.equal(parsed.at(-1).status.result, "1-0");
  assert.equal(parsed.at(-1).status.reason, "Black resigned");
});

test("16. Insufficient material draw (two bare royals only; K+Q vs k continues)", () => {
  for (const fen of [
    "4k4/9/9/9/9/9/9/9/9/4K4 w - - 0 1",
    "4q4/9/9/9/9/9/9/9/9/4K4 w - - 0 1",
    "4k4/9/9/9/9/9/9/9/9/4Q4 w - - 0 1",
    "4q4/9/9/9/9/9/9/9/9/4Q4 w - - 0 1",
  ]) {
    const g = MMChess4.startGame(MMChess4.parseFEN(fen));
    assert.equal(g.at(-1).status.result, "1/2-1/2");
    assert.equal(g.at(-1).status.reason, "Insufficient material");
  }

  // Capturing the last non-royal piece into K vs k draws immediately
  let gCap = MMChess4.startGame(MMChess4.parseFEN("4k4/9/9/9/4p4/4K4/9/9/9/9 w - - 0 1"));
  const kxp = [...MMChess4.legalActions(gCap.at(-1).position)].find(a => a.capture !== null);
  gCap = MMChess4.play(gCap, kxp);
  assert.equal(gCap.at(-1).status.result, "1/2-1/2");
  assert.equal(gCap.at(-1).status.reason, "Insufficient material");

  // 2 royals vs 1 royal (K+Q vs k) must continue
  const gKQ = MMChess4.startGame(MMChess4.parseFEN("4k4/9/9/9/9/9/9/9/4Q4/4K4 w - - 0 1"));
  assert.equal(gKQ.at(-1).status.result, "*");
  assert.equal(gKQ.at(-1).status.reason, "");
});
