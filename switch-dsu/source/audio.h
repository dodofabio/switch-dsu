// Son du GamePad : le PC envoie du PCM 16 bits stereo 48 kHz, joue par la sortie audio de la Switch.
#pragma once
#include <switch.h>

bool	audio_init(void);		// demarre le fil audio
void	audio_exit(void);

// Ajoute des echantillons (paires gauche/droite) a jouer. Appele depuis le fil reseau.
void	audio_push(const s16 *samples, u32 frames);
// Vide la file d'attente (deconnexion, son coupe).
void	audio_flush(void);
void	audio_set_volume(u8 percent);
// Millisecondes de son en attente (pour l'affichage des performances).
u32	audio_buffered_ms(void);
