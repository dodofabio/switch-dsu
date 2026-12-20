# Genere source/font_data.c (lancer depuis le dossier switch-dsu : python tools/gen_font.py source/font_data.c) : police DejaVu Sans Mono Bold (licence libre Bitstream Vera)
# en niveaux de gris (0-255), une cellule de FONT_W x FONT_H pixels par caractere.
# Caracteres : ASCII 32-126 puis Latin-1 160-255 (accents francais).
import sys
from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
FONT_W, FONT_H, SIZE = 12, 24, 19

font = ImageFont.truetype(FONT_PATH, SIZE)
codes = list(range(32, 127)) + list(range(160, 256))
ascent, descent = font.getmetrics()
y_off = (FONT_H - (ascent + descent)) // 2

out = []
out.append("// Fichier genere par tools/gen_font.py : ne pas modifier a la main.")
out.append("// Police : DejaVu Sans Mono Bold (licence Bitstream Vera, libre).")
out.append('#include "font.h"')
out.append("")
out.append(f"const u8 font_glyphs[FONT_GLYPH_COUNT][FONT_H][FONT_W] = {{")
for c in codes:
	img = Image.new("L", (FONT_W, FONT_H), 0)
	d = ImageDraw.Draw(img)
	bbox = font.getbbox(chr(c))
	w = font.getlength(chr(c))
	x = int(round((FONT_W - w) / 2))
	d.text((x, y_off), chr(c), font=font, fill=255)
	px = img.load()
	rows = []
	for y in range(FONT_H):
		rows.append("{" + ",".join(str(px[x2, y]) for x2 in range(FONT_W)) + "}")
	out.append(f"\t/* U+{c:04X} */ {{" + ",".join(rows) + "},")
out.append("};")
open(sys.argv[1], "w").write("\n".join(out) + "\n")
print(len(codes), "glyphes")
