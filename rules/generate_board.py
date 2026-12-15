"""Generate a crisp 9x10 starting-position diagram (board.png) for MMChess 4.14."""

import base64
from pathlib import Path
from playwright.sync_api import sync_playwright

RULES_DIR = Path(__file__).resolve().parent
IMAGES_DIR = RULES_DIR.parent / "images"
OUTPUT_PATH = RULES_DIR / "board.png"

FILES = "abcdefghi"
PLACEMENT = "rcmqksbcr/1n2b2n1/ppppppppp/9/9/9/9/PPPPPPPPP/1N2B2N1/RCMQKSBCR"
PIECE_ASSETS = {
    "K": "king",
    "Q": "queen",
    "S": "spearman",
    "R": "rook",
    "M": "marquis",
    "B": "bishop",
    "N": "knight",
    "C": "catapult",
    "P": "pawn",
}


def load_svg_data_uri(piece_char: str) -> str:
    ptype = PIECE_ASSETS[piece_char.upper()]
    shade = "light" if piece_char.isupper() else "dark"
    svg_bytes = (IMAGES_DIR / f"{ptype}_{shade}.svg").read_bytes()
    b64 = base64.b64encode(svg_bytes).decode("ascii")
    return f"data:image/svg+xml;base64,{b64}"


def parse_rows():
    board = [[None for _ in range(9)] for _ in range(10)]
    for idx, row_str in enumerate(PLACEMENT.split("/")):
        rank = 9 - idx
        file_idx = 0
        for ch in row_str:
            if ch.isdigit():
                file_idx += int(ch)
            else:
                board[rank][file_idx] = ch
                file_idx += 1
    return board


def build_html() -> str:
    board = parse_rows()
    squares_html = []
    for display_row in range(10):
        rank = 9 - display_row
        for file_idx in range(9):
            is_dark = (file_idx + rank) % 2 == 0
            classes = ["sq"]
            if is_dark:
                classes.append("dark")
            if rank <= 2:
                classes.append("wt")
            elif rank >= 7:
                classes.append("bt")
            if rank == 2:
                classes.append("edge-top")
            elif rank == 7:
                classes.append("edge-bottom")

            piece = board[rank][file_idx]
            img_tag = f'<img src="{load_svg_data_uri(piece)}" alt="">' if piece else ""
            squares_html.append(f'<div class="{" ".join(classes)}">{img_tag}</div>')

    rank_labels = "".join(f"<div>{9 - r}</div>" for r in range(10))
    file_labels = "".join(f"<div>{f}</div>" for f in FILES)

    return f"""<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * {{ box-sizing: border-box; margin: 0; padding: 0; }}
  body {{
    background: #ffffff;
    font-family: "CMU Serif", Georgia, "Times New Roman", serif;
    display: inline-block;
    padding: 10px 14px 10px 8px;
  }}
  .wrap {{
    display: grid;
    grid-template-columns: 24px 468px;
    grid-template-rows: 520px 26px;
    gap: 6px;
    align-items: center;
  }}
  .ranks {{
    grid-column: 1;
    grid-row: 1;
    height: 520px;
    display: grid;
    grid-template-rows: repeat(10, 1fr);
    align-items: center;
    justify-items: center;
    font-size: 16px;
    color: #2f2924;
  }}
  .files {{
    grid-column: 2;
    grid-row: 2;
    width: 468px;
    display: grid;
    grid-template-columns: repeat(9, 1fr);
    align-items: center;
    justify-items: center;
    font-size: 16px;
    color: #2f2924;
  }}
  .board {{
    grid-column: 2;
    grid-row: 1;
    width: 468px;
    height: 520px;
    display: grid;
    grid-template-columns: repeat(9, 1fr);
    grid-template-rows: repeat(10, 1fr);
    border: 1px solid #8a735c;
  }}
  .sq {{
    display: grid;
    place-items: center;
    background: #f0d9b5;
  }}
  .sq.dark {{ background: #b58863; }}
  .sq.wt {{ background: #f5e5cb; }}
  .sq.wt.dark {{ background: #c39972; }}
  .sq.bt {{ background: #e2cab0; }}
  .sq.bt.dark {{ background: #a17857; }}
  .sq.edge-top {{ box-shadow: inset 0 2px 0 rgba(91, 65, 44, 0.45); }}
  .sq.edge-bottom {{ box-shadow: inset 0 -2px 0 rgba(91, 65, 44, 0.45); }}
  .sq img {{ width: 94%; height: 94%; display: block; }}
</style>
</head>
<body>
  <div class="wrap">
    <div class="ranks">{rank_labels}</div>
    <div class="board">{"".join(squares_html)}</div>
    <div class="files">{file_labels}</div>
  </div>
</body>
</html>"""


def main():
    html = build_html()
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="chrome")
        page = browser.new_page(viewport={"width": 700, "height": 700}, device_scale_factor=2)
        page.set_content(html)
        page.locator(".wrap").screenshot(path=str(OUTPUT_PATH))
        browser.close()
    print(f"Generated {OUTPUT_PATH}")


if __name__ == "__main__":
    main()
