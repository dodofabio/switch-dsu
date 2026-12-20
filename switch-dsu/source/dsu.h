// Serveur DSU (protocole cemuhook) : Cemu recoit les boutons, les sticks et le gyroscope de la Switch.
#pragma once
#include <switch.h>

// Etat de la manette a transmettre, deja adapte aux reglages.
typedef struct {
	u64	buttons;		// boutons HidNpadButton_* enfonces
	u8	lx, ly, rx, ry;		// sticks, 0-255 (128 = centre)
	float	accel[3];		// accelerometre (g) : x, y, z au format DSU
	float	gyro[3];		// gyroscope (degres/s) : tangage, lacet, roulis
} DsuInput;

// Compteurs affiches sur l'ecran d'accueil.
typedef struct {
	u32	requests;	// demandes recues de Cemu
	int	clients;	// clients qui recoivent la manette
} DsuStats;

bool	dsu_init(void);
void	dsu_exit(void);
void	dsu_poll(u64 now_ns);				// traite les demandes de Cemu
void	dsu_send(const DsuInput *in, u64 now_ns);	// envoie l'etat de la manette
void	dsu_get_stats(DsuStats *out);
