// Liaison avec le programme compagnon du PC : reception de l'image, du son et des vibrations,
// envoi du tactile, de la vue et des reglages, et annonce de la Switch sur le reseau.
#pragma once
#include <switch.h>
#include "settings.h"

// Etat de la liaison, copie pour l'affichage.
typedef struct {
	bool	connected;		// le compagnon est connecte
	bool	has_video;		// au moins une image recue depuis la connexion
	u32	frames;			// images decodees depuis le lancement (compteur qui ne fait que monter)
	u64	bytes;			// octets recus depuis le lancement (idem)
	u32	decode_us;		// duree du dernier decodage (microsecondes)
	u16	rtt_ms;			// aller-retour reseau mesure par le PC
	u8	codec;			// codec de la derniere image (CODEC_H264 ou CODEC_JPEG)
	u8	audio_state;		// FEATURE_OFF / FEATURE_ON / FEATURE_MISSING, annonce par le PC
	u8	rumble_state;		// idem pour les vibrations
	char	encoder[32];		// encodeur video utilise par le PC
} StreamStats;

bool	stream_init(void);
void	stream_exit(void);

// Copie la derniere image recue dans dst (RGBA 1280x720) si elle est nouvelle.
bool	stream_take_frame(u8 *dst);
void	stream_get_stats(StreamStats *out);
// Vrai une seule fois apres chaque nouvelle connexion du compagnon.
bool	stream_poll_new_connection(void);

void	stream_send_touch(bool down, u16 x, u16 y);
void	stream_send_view(u8 view);
void	stream_send_settings(const Settings *s, u8 view);

// A appeler regulierement : annonce la Switch sur le reseau tant que le PC n'est pas connecte.
void	stream_discovery_tick(u64 now_ns);
