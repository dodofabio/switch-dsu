#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "settings.h"
#include "protocol.h"

#define SETTINGS_DIR	"/config/switch-gamepad"
#define SETTINGS_FILE	SETTINGS_DIR "/settings.ini"

// Tables indexees par le niveau de qualite (0 a 3).
static const u16 BITRATES_KBPS[QUALITY_COUNT] = { 3000, 6000, 10000, 15000 };
static const u8 JPEG_QUALITIES[QUALITY_COUNT] = { 50, 70, 85, 95 };

void settings_defaults(Settings *s)
{
	s->codec = CODEC_H264;
	s->quality = 1;
	s->fps = 30;
	s->audio_on = 1;
	s->volume = 100;
	s->rumble_on = 1;
	s->deadzone = 30;
	s->gyro_sens = 100;
	s->gyro_invert_v = 0;
	s->gyro_invert_h = 0;
	s->show_stats = 0;
}

static int clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

// Remet chaque reglage dans ses bornes (fichier modifie a la main, ancienne version...).
static void settings_fix(Settings *s)
{
	s->codec = s->codec == CODEC_JPEG ? CODEC_JPEG : CODEC_H264;
	s->quality = (u8)clamp_int(s->quality, 0, QUALITY_COUNT - 1);
	s->fps = s->fps == 60 ? 60 : 30;
	s->audio_on = s->audio_on ? 1 : 0;
	s->volume = (u8)clamp_int(s->volume, 0, 100);
	s->rumble_on = s->rumble_on ? 1 : 0;
	s->deadzone = (u8)clamp_int(s->deadzone, 0, 50);
	s->gyro_sens = (u8)clamp_int(s->gyro_sens, 50, 200);
	s->gyro_invert_v = s->gyro_invert_v ? 1 : 0;
	s->gyro_invert_h = s->gyro_invert_h ? 1 : 0;
	s->show_stats = s->show_stats ? 1 : 0;
}

// Association nom dans le fichier <-> champ de la structure.
typedef struct {
	const char	*name;
	size_t		offset;
} SettingField;

static const SettingField FIELDS[] = {
	{ "codec",		offsetof(Settings, codec) },
	{ "qualite",		offsetof(Settings, quality) },
	{ "fps",		offsetof(Settings, fps) },
	{ "son",		offsetof(Settings, audio_on) },
	{ "volume",		offsetof(Settings, volume) },
	{ "vibrations",		offsetof(Settings, rumble_on) },
	{ "zone_morte",		offsetof(Settings, deadzone) },
	{ "gyro_sensibilite",	offsetof(Settings, gyro_sens) },
	{ "gyro_inverser_v",	offsetof(Settings, gyro_invert_v) },
	{ "gyro_inverser_h",	offsetof(Settings, gyro_invert_h) },
	{ "afficher_perfs",	offsetof(Settings, show_stats) },
};
#define FIELD_COUNT	(sizeof(FIELDS) / sizeof(FIELDS[0]))

void settings_load(Settings *s)
{
	settings_defaults(s);
	FILE *f = fopen(SETTINGS_FILE, "r");
	if (!f)
		return;
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = '\0';
		int value = atoi(eq + 1);
		for (size_t i = 0; i < FIELD_COUNT; i++) {
			if (strcmp(line, FIELDS[i].name) == 0) {
				*((u8 *)s + FIELDS[i].offset) = (u8)clamp_int(value, 0, 255);
				break;
			}
		}
	}
	fclose(f);
	settings_fix(s);
}

bool settings_save(const Settings *s)
{
	mkdir("/config", 0777);
	mkdir(SETTINGS_DIR, 0777);
	FILE *f = fopen(SETTINGS_FILE, "w");
	if (!f)
		return false;
	fprintf(f, "# Reglages de Switch GamePad (modifiables aussi depuis le menu : 3 doigts sur l'ecran)\n");
	for (size_t i = 0; i < FIELD_COUNT; i++)
		fprintf(f, "%s=%d\n", FIELDS[i].name, *((const u8 *)s + FIELDS[i].offset));
	fclose(f);
	return true;
}

u16 settings_bitrate_kbps(const Settings *s)
{
	return BITRATES_KBPS[s->quality < QUALITY_COUNT ? s->quality : 1];
}

u8 settings_jpeg_quality(const Settings *s)
{
	return JPEG_QUALITIES[s->quality < QUALITY_COUNT ? s->quality : 1];
}
