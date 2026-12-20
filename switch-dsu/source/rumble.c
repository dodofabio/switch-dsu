#include <string.h>
#include "rumble.h"

// Deux moteurs par configuration : gauche et droite (Joy-Con ou manette Pro).
static HidVibrationDeviceHandle	g_handheld[2], g_fullkey[2], g_dual[2];
static bool			g_ok_handheld, g_ok_fullkey, g_ok_dual;

static volatile u8	g_large = 0, g_small = 0;	// derniere demande du PC
static u8		g_sent_large = 0, g_sent_small = 0;
static u32		g_sent_style = 0;
static u64		g_last_send = 0;

#define RESEND_NS	100000000ULL	// on renvoie la vibration toutes les 100 ms tant qu'elle dure

void rumble_init(void)
{
	g_ok_handheld = R_SUCCEEDED(hidInitializeVibrationDevices(g_handheld, 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld));
	g_ok_fullkey = R_SUCCEEDED(hidInitializeVibrationDevices(g_fullkey, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey));
	g_ok_dual = R_SUCCEEDED(hidInitializeVibrationDevices(g_dual, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual));
}

void rumble_set(u8 large, u8 small)
{
	g_large = large;
	g_small = small;
}

// Choisit les moteurs de la manette en cours d'utilisation.
static const HidVibrationDeviceHandle *handles_for(u32 style)
{
	if ((style & HidNpadStyleTag_NpadHandheld) && g_ok_handheld)
		return g_handheld;
	if ((style & HidNpadStyleTag_NpadFullKey) && g_ok_fullkey)
		return g_fullkey;
	if ((style & HidNpadStyleTag_NpadJoyDual) && g_ok_dual)
		return g_dual;
	return NULL;
}

// Gros moteur Xbox -> basses frequences ; petit moteur -> hautes frequences (vibration HD).
static void send_values(const HidVibrationDeviceHandle *h, u8 large, u8 small)
{
	HidVibrationValue v[2];
	for (int i = 0; i < 2; i++) {
		v[i].amp_low = large / 255.0f * 0.8f;
		v[i].freq_low = 160.0f;
		v[i].amp_high = small / 255.0f * 0.8f;
		v[i].freq_high = 320.0f;
	}
	hidSendVibrationValues(h, v, 2);
}

void rumble_update(u32 style, bool enabled, u64 now)
{
	u8 large = enabled ? g_large : 0;
	u8 small = enabled ? g_small : 0;
	bool changed = large != g_sent_large || small != g_sent_small || style != g_sent_style;
	bool active = large || small;
	if (!changed && !(active && now - g_last_send > RESEND_NS))
		return;
	const HidVibrationDeviceHandle *h = handles_for(style);
	if (h)
		send_values(h, large, small);
	// Si on a change de manette, on arrete l'ancienne.
	if (style != g_sent_style) {
		const HidVibrationDeviceHandle *old = handles_for(g_sent_style);
		if (old && old != h)
			send_values(old, 0, 0);
	}
	g_sent_large = large;
	g_sent_small = small;
	g_sent_style = style;
	g_last_send = now;
}

void rumble_stop(void)
{
	g_large = 0;
	g_small = 0;
	if (g_ok_handheld)
		send_values(g_handheld, 0, 0);
	if (g_ok_fullkey)
		send_values(g_fullkey, 0, 0);
	if (g_ok_dual)
		send_values(g_dual, 0, 0);
}
