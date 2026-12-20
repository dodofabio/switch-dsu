// Dessin dans l'image affichee : rectangles, texte, ecran d'accueil, menu, performances.
#pragma once
#include <switch.h>

// Couleur RGBA, dans l'ordre des octets du framebuffer.
typedef struct {
	u8 r, g, b, a;
} Color;

// Surface de dessin : une image RGBA en memoire, avec le nombre d'octets par ligne.
typedef struct {
	u8	*pixels;
	u32	stride;
	int	width;
	int	height;
} Canvas;

#define COLOR(r, g, b, a)	((Color){ (r), (g), (b), (a) })

void	ui_fill(Canvas *c, Color color);
void	ui_rect(Canvas *c, int x, int y, int w, int h, Color color);
// Ecrit du texte UTF-8 ; scale 1 = 12x24 pixels par caractere, 2 = double taille.
// Renvoie la largeur dessinee en pixels.
int	ui_text(Canvas *c, int x, int y, const char *utf8, Color color, int scale);
int	ui_text_width(const char *utf8, int scale);
