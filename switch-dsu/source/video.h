// Decodage des images recues du PC : JPEG (libjpeg-turbo) ou H.264 (FFmpeg, decodeur materiel si possible).
// Toutes les fonctions sont appelees depuis le fil reseau.
#pragma once
#include <switch.h>

bool	video_init(void);
void	video_exit(void);

// Decode une image JPEG dans out (RGBA 1280x720). Renvoie true si l'image est prete.
bool	video_decode_jpeg(const u8 *data, u32 size, u8 *out);

// Decode une image H.264 dans out. data doit etre suivi de 64 octets a zero (exigence de FFmpeg).
// Renvoie 1 si une image est prete, 0 si le decodeur attend la suite, -1 en cas d'erreur.
int	video_decode_h264(u8 *data, u32 size, u8 *out);

// Oublie l'etat du decodeur H.264 (nouvelle connexion).
void	video_reset_h264(void);

// Nom du decodeur H.264 utilise ("materiel (NVDEC)" ou "logiciel").
const char *video_h264_backend(void);
