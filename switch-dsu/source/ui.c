#include <string.h>
#include "ui.h"
#include "font.h"

int font_glyph_index(u32 cp)
{
	if (cp >= 32 && cp <= 126)
		return (int)(cp - 32);
	if (cp >= 160 && cp <= 255)
		return (int)(95 + cp - 160);
	return '?' - 32;
}

// Lit un caractere UTF-8 et avance le pointeur. Les sequences invalides donnent '?'.
static u32 utf8_next(const char **p)
{
	const u8 *s = (const u8 *)*p;
	u32 cp;
	int extra;
	if (s[0] < 0x80) {
		cp = s[0];
		extra = 0;
	} else if ((s[0] & 0xE0) == 0xC0) {
		cp = s[0] & 0x1F;
		extra = 1;
	} else if ((s[0] & 0xF0) == 0xE0) {
		cp = s[0] & 0x0F;
		extra = 2;
	} else if ((s[0] & 0xF8) == 0xF0) {
		cp = s[0] & 0x07;
		extra = 3;
	} else {
		*p += 1;
		return '?';
	}
	for (int i = 1; i <= extra; i++) {
		if ((s[i] & 0xC0) != 0x80) {
			*p += i;
			return '?';
		}
		cp = (cp << 6) | (s[i] & 0x3F);
	}
	*p += 1 + extra;
	return cp;
}

// Melange une couleur sur un pixel avec une opacite (0-255).
static inline void blend(u8 *px, Color c, u32 alpha)
{
	if (alpha >= 255) {
		px[0] = c.r;
		px[1] = c.g;
		px[2] = c.b;
		px[3] = 255;
		return;
	}
	u32 inv = 255 - alpha;
	px[0] = (u8)((c.r * alpha + px[0] * inv) / 255);
	px[1] = (u8)((c.g * alpha + px[1] * inv) / 255);
	px[2] = (u8)((c.b * alpha + px[2] * inv) / 255);
	px[3] = 255;
}

void ui_fill(Canvas *c, Color color)
{
	for (int y = 0; y < c->height; y++) {
		u8 *row = c->pixels + (size_t)y * c->stride;
		for (int x = 0; x < c->width; x++) {
			row[x * 4 + 0] = color.r;
			row[x * 4 + 1] = color.g;
			row[x * 4 + 2] = color.b;
			row[x * 4 + 3] = 255;
		}
	}
}

void ui_rect(Canvas *c, int x, int y, int w, int h, Color color)
{
	int x0 = x < 0 ? 0 : x;
	int y0 = y < 0 ? 0 : y;
	int x1 = x + w > c->width ? c->width : x + w;
	int y1 = y + h > c->height ? c->height : y + h;
	for (int py = y0; py < y1; py++) {
		u8 *row = c->pixels + (size_t)py * c->stride;
		for (int px = x0; px < x1; px++)
			blend(row + px * 4, color, color.a);
	}
}

int ui_text_width(const char *utf8, int scale)
{
	int n = 0;
	while (*utf8) {
		utf8_next(&utf8);
		n++;
	}
	return n * FONT_W * scale;
}

int ui_text(Canvas *c, int x, int y, const char *utf8, Color color, int scale)
{
	int start_x = x;
	if (scale < 1)
		scale = 1;
	while (*utf8) {
		u32 cp = utf8_next(&utf8);
		const u8 (*glyph)[FONT_W] = font_glyphs[font_glyph_index(cp)];
		for (int gy = 0; gy < FONT_H * scale; gy++) {
			int py = y + gy;
			if (py < 0 || py >= c->height)
				continue;
			u8 *row = c->pixels + (size_t)py * c->stride;
			const u8 *src = glyph[gy / scale];
			for (int gx = 0; gx < FONT_W * scale; gx++) {
				int px = x + gx;
				if (px < 0 || px >= c->width)
					continue;
				u32 a = src[gx / scale];
				if (a)
					blend(row + px * 4, color, a * color.a / 255);
			}
		}
		x += FONT_W * scale;
	}
	return x - start_x;
}
