// Protocole entre la Switch et le programme compagnon du PC (version 2).
// Les memes valeurs sont recopiees dans pc/switch_gamepad.py : les modifier des deux cotes.
#pragma once

#define PROTOCOL_VERSION	2

#define DSU_PORT		26760	// UDP : manette pour Cemu (protocole DSU / cemuhook)
#define STREAM_PORT		26761	// TCP : image, son, vibrations, tactile, reglages
#define DISCOVERY_PORT		26762	// UDP : la Switch s'annonce sur le reseau pour que le PC la trouve

#define DISCOVERY_MAGIC		"SWGP"

// Chaque message TCP commence par un en-tete de 8 octets :
//   u8 type, 3 octets de remplissage, u32 longueur du contenu (petit-boutiste).
#define PACKET_HEADER_SIZE	8
#define MAX_PACKET_SIZE		(2 * 1024 * 1024)

// Messages du PC vers la Switch.
#define PKT_HELLO		0x01	// u32 version du protocole
#define PKT_VIDEO_JPEG		0x10	// une image JPEG
#define PKT_VIDEO_H264		0x11	// une image H.264 (format Annex B)
#define PKT_AUDIO_PCM		0x20	// son : 16 bits signes, stereo, 48 kHz
#define PKT_RUMBLE		0x30	// u8 gros moteur, u8 petit moteur (0-255)
#define PKT_PING		0x40	// u64 heure du PC (renvoyee telle quelle), u16 dernier aller-retour en ms
#define PKT_STATUS		0x41	// u8 codec, u8 son, u8 vibrations, u8 libre, char encodeur[28]

// Messages de la Switch vers le PC.
#define PKT_TOUCH		0x50	// u8 appuye, u8 libre, u16 x, u16 y (ecran 1280x720)
#define PKT_VIEW		0x51	// u8 vue (VIEW_GAMEPAD ou VIEW_TV)
#define PKT_SETTINGS		0x52	// reglages utiles au PC (voir stream_send_settings)
#define PKT_KEYFRAME		0x53	// demande une image complete (apres une erreur de decodage)
#define PKT_PONG		0x54	// u64 recopie du PING

// Codecs video.
#define CODEC_H264		0
#define CODEC_JPEG		1

// Etat du son et des vibrations annonce par le PC.
#define FEATURE_OFF		0	// coupe dans les reglages
#define FEATURE_ON		1	// fonctionne
#define FEATURE_MISSING		2	// impossible sur le PC (peripherique ou pilote manquant)

// Vues affichees sur la Switch.
#define VIEW_GAMEPAD		0
#define VIEW_TV			1

#define SCREEN_W		1280
#define SCREEN_H		720
