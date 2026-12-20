// Reglages de Switch GamePad, modifiables dans le menu et enregistres sur la carte SD.
#pragma once
#include <switch.h>

// Un octet par reglage : chaque valeur tient dans 0-255 et la structure reste simple a copier.
typedef struct {
	u8	codec;		// CODEC_H264 ou CODEC_JPEG
	u8	quality;	// 0 basse, 1 moyenne, 2 haute, 3 maximale
	u8	fps;		// 30 ou 60 images par seconde
	u8	audio_on;	// son du GamePad
	u8	volume;		// 0 a 100 (%)
	u8	rumble_on;	// vibrations
	u8	deadzone;	// zone morte des sticks, 0 a 50 (%)
	u8	gyro_sens;	// sensibilite du gyroscope, 50 a 200 (%)
	u8	gyro_invert_v;	// inverser le gyroscope haut/bas
	u8	gyro_invert_h;	// inverser le gyroscope gauche/droite
	u8	show_stats;	// afficher les performances
} Settings;

#define QUALITY_COUNT	4

void	settings_defaults(Settings *s);
void	settings_load(Settings *s);
bool	settings_save(const Settings *s);

// Debit video (kbit/s) et qualite JPEG correspondant au niveau de qualite.
u16	settings_bitrate_kbps(const Settings *s);
u8	settings_jpeg_quality(const Settings *s);
