# MMChess 4.14

A **9×10** chess variant featuring **Dual Royals** (King & Queen with royal synergy), **Spearman** lunges, **Marquis**, **Catapult** screen captures, two-tier optional Pawn promotion, and **Stalemate = Win** — bundled with a local browser play & analysis board, complete official ruleset, and **2-to-5-piece endgame tablebases**.

---

## Official Ruleset

- **Rulebook PDF:** [`rules/mmchess-4.14.pdf`](rules/mmchess-4.14.pdf)
- **LaTeX Source:** [`rules/MMChess.tex`](rules/MMChess.tex)
- **JavaScript Rules Engine:** [`rules.js`](rules.js)

### Key Mechanics (MMChess 4.14)
- **Board:** 9 files (`a`–`i`) × 10 ranks (`0`–`9`), starting FEN `rcmqksbcr/1n2b2n1/ppppppppp/9/9/9/9/PPPPPPPPP/1N2B2N1/RCMQKSBCR w - - 0 1`.
  - White home territory: ranks `0`–`2` · Neutral zone: `3`–`6` · Black home territory: ranks `7`–`9`.
- **Dual Royals & Royal Synergy (`K`, `Q`):** While both `K` and `Q` remain on the board, that side is never in check and a single royal can be captured freely. Leaving one's own back rank while the partner royal stays on the back rank powers `K → K+R` or `Q → Q+B`.
- **Special Pieces:**
  - **Spearman (`S`):** Slides 1–2 empty squares in 8 directions; captures 1 step away normally, or **lunges** onto the empty intermediate square (`Se3*`) to capture an enemy 2 squares away (cannot capture by landing 2 steps away).
  - **Marquis (`M`):** 1-step orthogonal (Wazir) or `2×1` Knight leap.
  - **Catapult (`C`):** Slides orthogonally without capturing; captures orthogonally by jumping over **exactly one** screen piece of either color.
  - **Pawn (`P`):** Forward 1–2 squares (double step blocked if intermediate square is in enemy territory or attacked), 1-step diagonal-forward capture. **Optional promotion** upon finishing any move in enemy territory (`B`/`N`/`C` in ranks 7–8 / 1–2; adding `R`/`S`/`M` on final rank 9 / 0).
- **Victory & Draw:** Both checkmate (`#`) and **stalemate (`=`)** are wins (`1-0` / `0-1`). Draws (`1/2-1/2`) occur on 150 consecutive half-moves without capture/lunge/pawn move, threefold repetition, insufficient material (two bare royals), or mutual agreement.

---

## Local Play & Analysis Board

Start the included static server (with HTTP `Range` support for streaming tablebase probes in the browser):

```bash
python serve_local.py --port 8080
```

Then open **http://127.0.0.1:8080/** in your browser.

Features:
- **Play & Replay:** Legal move validation, promotion picker (`Keep Pawn` supported), sound effects, keyboard replay (`←` `→` `↑` `↓`), right-click circle/arrow annotations, flip board (`F`), PGN & FEN export.
- **Board Editor:** Drag-and-drop position builder, legal FEN validation, and side-to-move / halfmove controls.
- **Endgame Tablebase Book (`B`):** Real-time WDL / DTM / DTZ move probing over HTTP byte-Range requests (via `serve_local.py`) or by selecting a local `tablebases/` folder directly in the browser.

---

## Online Platform (`site/`)

The live Lichess-style online platform is hosted at **https://mmchess.mmcr.online** and lives under [`site/`](site/):

- **Frontend (`site/public/`):** Lobby & live matchmaking, clocks (30s first-move abort timer, main clocks starting after both sides move), accounts/profiles/paginated game history, material difference & anti-assistance PvP hiding, Play vs Computer (in-browser WebAssembly SIMD128 engine), Analysis board (Lichess-style `?!`/`?`/`??` annotations, manual overrides, branched PGN export with `{ FEN }` comments, 3–4pc HTTP-Range tablebases), Board Editor, smooth piece animations, and dark/light themes.
- **Backend (`site/server/`):** Node.js 20 + `ws` + `better-sqlite3` authoritative game server reusing [`site/public/rules.js`](site/public/rules.js). Run locally with:
  ```bash
  cd site/server
  npm install
  node index.js
  ```
  (Note: binary WASM builds, NNUE weights, tablebases, and SQLite databases are gitignored; the engine training loop under `engine/` is not included in this repository.)

---

## Endgame Tablebases (2–5 Piece)

- **Complete W/D/L & DTZ/DTM Summary:** [`tablebases/5pc_summary.md`](tablebases/5pc_summary.md) (covers 2–4 piece endgames + all **280 / 280** 5-piece **3v2** endgames: **189** pawnless + **91** pawn), along with CSV data in [`tablebases/summary.csv`](tablebases/summary.csv), [`tablebases/dtz_summary.csv`](tablebases/dtz_summary.csv), and [`tablebases/histograms.csv`](tablebases/histograms.csv).
- **Prebuilt Binary Tablebases (GitHub Release):** Because the 431 binary `.mmtb`, `.mmdtz`, and `.mmw5` files total ~9.32 GB (with individual `.mmw5` files up to ~146 MB), they are published as `.zip` archives on the **[`v4.14-tablebases` Release](../../releases/tag/v4.14-tablebases)**:
  1. Download `mmchess-4.14-tb-2-4pc.zip` (all 2–4 piece `.mmtb` WDL/DTM and `.mmdtz` DTZ tables, ~596 MiB) and optionally `mmchess-4.14-tb-5pc-part1.zip`..`part4.zip` (all 189 pawnless 3v2 `.mmw5` tables, ~4.68 GiB) and `mmchess-4.14-tb-5pc-pawn-part1.zip`..`part3.zip` (all 91 pawn 3v2 `.mmw5` tables, ~4.06 GiB).
  2. Extract them into the **repository root** so the files land inside `tablebases/`:
     ```powershell
     # PowerShell example from the repository root
     Get-ChildItem *.zip | ForEach-Object { Expand-Archive $_ -DestinationPath . -Force }
     ```
- **Generators (C++17 + `libzstd`):**
  - 2–4 piece DTM/DTZ generator: [`tablebases/mmtb_gen.cc`](tablebases/mmtb_gen.cc)
  - 5 piece WDL (`3v2` / `4v1`) generator: [`tablebases/mmtb5_gen.cc`](tablebases/mmtb5_gen.cc)
  ```bash
  g++ -O3 -std=c++17 -pthread tablebases/mmtb_gen.cc -lzstd -o tablebases/mmtb_gen
  g++ -O3 -std=c++17 -pthread tablebases/mmtb5_gen.cc -lzstd -o tablebases/mmtb5_gen
  ```

---

## Tests

Requires **Node.js 18+**:

```bash
node tests/rules.test.cjs
node tests/tablebase.test.cjs
```
