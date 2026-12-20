// Police bitmap (niveaux de gris) pour ecrire du texte directement dans l'image.
#pragma once
#include <switch.h>

#define FONT_W			12
#define FONT_H			24
#define FONT_GLYPH_COUNT	191	// ASCII 32-126 (95) + Latin-1 160-255 (96)

extern const u8 font_glyphs[FONT_GLYPH_COUNT][FONT_H][FONT_W];

// Renvoie l'index du glyphe pour un point de code Unicode ('?' s'il n'existe pas).
int font_glyph_index(u32 codepoint);
