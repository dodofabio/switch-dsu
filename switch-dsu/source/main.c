// Switch GamePad v2 : transforme la Switch en GamePad Wii U pour Cemu.
// - Manette (boutons, sticks, gyroscope) : protocole DSU en UDP, port 26760.
// - Image (H.264 ou JPEG), son et vibrations : recus du programme compagnon du PC (TCP, port 26761).
// - Tactile : renvoye au PC, qui le transforme en clics dans la fenetre du GamePad.
// - La Switch s'annonce sur le reseau (UDP, port 26762) : le PC la trouve tout seul.
//
// Commandes :
// - L3 + R3 : bascule entre l'ecran du GamePad et l'ecran TV de Cemu.
// - 2 doigts sur l'ecran : gyroscope fige tant qu'ils restent poses (pour se recaler).
// - 3 doigts sur l'ecran : menu des reglages.
// - + et - en meme temps : quitter.

#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <arpa/inet.h>
#include "protocol.h"
#include "settings.h"
#include "ui.h"
#include "dsu.h"
#include "stream.h"
#include "audio.h"
#include "rumble.h"
#include "video.h"

#define APP_VERSION_TEXT	"2.0.0"
#define TOAST_NS		1500000000ULL	// duree d'affichage d'un message temporaire
#define OVERLAY_REDRAW_NS	100000000ULL	// rafraichissement du menu et des performances
#define HOME_REDRAW_NS		500000000ULL	// rafraichissement de l'ecran d'accueil

// --- Couleurs ---
#define C_BG		COLOR(18, 20, 28, 255)
#define C_PANEL		COLOR(0, 0, 0, 170)
#define C_TEXT		COLOR(235, 235, 240, 255)
#define C_DIM		COLOR(150, 155, 170, 255)
#define C_ACCENT	COLOR(0, 190, 255, 255)
#define C_OK		COLOR(90, 220, 120, 255)
#define C_WARN		COLOR(255, 190, 60, 255)
#define C_SELECT	COLOR(0, 120, 200, 200)

// --- Menu des reglages ---
typedef enum {
	ITEM_CODEC,
	ITEM_QUALITY,
	ITEM_FPS,
	ITEM_AUDIO,
	ITEM_VOLUME,
	ITEM_RUMBLE,
	ITEM_DEADZONE,
	ITEM_GYRO_SENS,
	ITEM_GYRO_INV_V,
	ITEM_GYRO_INV_H,
	ITEM_STATS,
	ITEM_CLOSE,
	ITEM_COUNT
} MenuItem;

static const char *MENU_LABELS[ITEM_COUNT] = {
	"Vidéo",
	"Qualité de l'image",
	"Images par seconde",
	"Son du GamePad",
	"Volume",
	"Vibrations",
	"Zone morte des sticks",
	"Sensibilité du gyroscope",
	"Gyroscope : inverser haut/bas",
	"Gyroscope : inverser gauche/droite",
	"Afficher les performances",
	"Fermer le menu",
};

static const char *QUALITY_NAMES[QUALITY_COUNT] = { "Basse", "Moyenne", "Haute", "Maximale" };

static int clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

// Change la valeur d'un reglage (dir = -1 ou +1). Renvoie true si le PC doit etre prevenu.
static bool menu_change(Settings *s, int item, int dir)
{
	switch (item) {
	case ITEM_CODEC:	s->codec = s->codec == CODEC_H264 ? CODEC_JPEG : CODEC_H264; return true;
	case ITEM_QUALITY:	s->quality = (u8)clamp_int(s->quality + dir, 0, QUALITY_COUNT - 1); return true;
	case ITEM_FPS:		s->fps = s->fps == 30 ? 60 : 30; return true;
	case ITEM_AUDIO:	s->audio_on = !s->audio_on; return true;
	case ITEM_VOLUME:	s->volume = (u8)clamp_int(s->volume + dir * 10, 0, 100); return false;
	case ITEM_RUMBLE:	s->rumble_on = !s->rumble_on; return true;
	case ITEM_DEADZONE:	s->deadzone = (u8)clamp_int(s->deadzone + dir * 5, 0, 50); return false;
	case ITEM_GYRO_SENS:	s->gyro_sens = (u8)clamp_int(s->gyro_sens + dir * 10, 50, 200); return false;
	case ITEM_GYRO_INV_V:	s->gyro_invert_v = !s->gyro_invert_v; return false;
	case ITEM_GYRO_INV_H:	s->gyro_invert_h = !s->gyro_invert_h; return false;
	case ITEM_STATS:	s->show_stats = !s->show_stats; return false;
	default:		return false;
	}
}

static void menu_value_text(const Settings *s, int item, char *buf, size_t n)
{
	switch (item) {
	case ITEM_CODEC:	snprintf(buf, n, "%s", s->codec == CODEC_H264 ? "H.264" : "JPEG"); break;
	case ITEM_QUALITY:	snprintf(buf, n, "%s", QUALITY_NAMES[s->quality]); break;
	case ITEM_FPS:		snprintf(buf, n, "%d", s->fps); break;
	case ITEM_AUDIO:	snprintf(buf, n, "%s", s->audio_on ? "Activé" : "Coupé"); break;
	case ITEM_VOLUME:	snprintf(buf, n, "%d %%", s->volume); break;
	case ITEM_RUMBLE:	snprintf(buf, n, "%s", s->rumble_on ? "Activées" : "Coupées"); break;
	case ITEM_DEADZONE:	snprintf(buf, n, "%d %%", s->deadzone); break;
	case ITEM_GYRO_SENS:	snprintf(buf, n, "%d %%", s->gyro_sens); break;
	case ITEM_GYRO_INV_V:	snprintf(buf, n, "%s", s->gyro_invert_v ? "Oui" : "Non"); break;
	case ITEM_GYRO_INV_H:	snprintf(buf, n, "%s", s->gyro_invert_h ? "Oui" : "Non"); break;
	case ITEM_STATS:	snprintf(buf, n, "%s", s->show_stats ? "Oui" : "Non"); break;
	default:		buf[0] = '\0'; break;
	}
}

// Convertit un stick (-32767..32767) en octet DSU (0..255, 128 = centre), avec zone morte.
static void stick_to_dsu(const HidAnalogStickState *st, float deadzone, u8 *out_x, u8 *out_y)
{
	float x = st->x / 32767.0f;
	float y = st->y / 32767.0f;
	float mag = sqrtf(x * x + y * y);
	if (mag <= deadzone || mag == 0.0f) {
		x = 0.0f;
		y = 0.0f;
	} else {
		// on redistribue la course restante pour garder toute la precision
		float scale = (mag - deadzone) / (1.0f - deadzone) / mag;
		x *= scale;
		y *= scale;
	}
	x = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
	y = y > 1.0f ? 1.0f : (y < -1.0f ? -1.0f : y);
	*out_x = (u8)(128.0f + x * 127.0f);
	*out_y = (u8)(128.0f + y * 127.0f);
}

static u64 now_ns(void)
{
	return armTicksToNs(armGetSystemTick());
}

// Valeurs affichees dans les performances, recalculees chaque seconde.
typedef struct {
	u32	fps;		// images affichees par seconde
	float	mbps;		// debit recu
	u32	wifi;		// force du Wi-Fi, 0 a 3
	u32	battery;	// pourcentage
} LiveStats;

// --- Ecrans ---

static void draw_home(Canvas *c, const char *ip, const StreamStats *st, const DsuStats *dsu, bool net_ok)
{
	ui_fill(c, C_BG);
	int x = 80, y = 60;
	ui_text(c, x, y, "Switch GamePad", C_ACCENT, 2);
	ui_text(c, x + ui_text_width("Switch GamePad", 2) + 20, y + 20, "v" APP_VERSION_TEXT, C_DIM, 1);
	y += 90;

	char line[160];
	if (!net_ok) {
		ui_text(c, x, y, "Pas de réseau : connecte la Switch au Wi-Fi puis relance.", C_WARN, 1);
		return;
	}
	snprintf(line, sizeof(line), "Adresse IP de la Switch : %s", ip);
	ui_text(c, x, y, line, C_TEXT, 1);
	y += 50;

	ui_text(c, x, y, "PC (compagnon) :", C_DIM, 1);
	if (st->connected)
		snprintf(line, sizeof(line), "connecté - en attente de la première image");
	else
		snprintf(line, sizeof(line), "en attente... lance Switch GamePad sur le PC");
	ui_text(c, x + 220, y, line, st->connected ? C_OK : C_WARN, 1);
	y += 36;

	ui_text(c, x, y, "Cemu (manette) :", C_DIM, 1);
	if (dsu->clients > 0)
		snprintf(line, sizeof(line), "connecté");
	else
		snprintf(line, sizeof(line), "en attente - API DSUController, IP ci-dessus, port %d", DSU_PORT);
	ui_text(c, x + 220, y, line, dsu->clients > 0 ? C_OK : C_WARN, 1);
	y += 70;

	ui_text(c, x, y, "Commandes", C_ACCENT, 1);
	y += 40;
	ui_text(c, x, y, "L3 + R3                 écran TV / écran du GamePad", C_TEXT, 1);
	y += 34;
	ui_text(c, x, y, "2 doigts sur l'écran    figer le gyroscope (pour se recaler)", C_TEXT, 1);
	y += 34;
	ui_text(c, x, y, "3 doigts sur l'écran    menu des réglages", C_TEXT, 1);
	y += 34;
	ui_text(c, x, y, "+ et - ensemble         quitter", C_TEXT, 1);

	snprintf(line, sizeof(line), "Décodeur H.264 : %s", video_h264_backend());
	ui_text(c, x, SCREEN_H - 60, line, C_DIM, 1);
}

static const char *feature_text(u8 state)
{
	switch (state) {
	case FEATURE_ON:	return "actif";
	case FEATURE_MISSING:	return "absent sur le PC";
	default:		return "coupé";
	}
}

static void draw_stats(Canvas *c, const StreamStats *st, const LiveStats *live)
{
	char l1[96], l2[96], l3[96];
	snprintf(l1, sizeof(l1), "%s %s  %u i/s  %.1f Mb/s",
		st->codec == CODEC_H264 ? "H.264" : "JPEG",
		st->codec == CODEC_H264 ? video_h264_backend() : "",
		(unsigned)live->fps, live->mbps);
	snprintf(l2, sizeof(l2), "Réseau %u ms  Décodage %u ms  Son %u ms",
		(unsigned)st->rtt_ms, (unsigned)(st->decode_us / 1000), (unsigned)audio_buffered_ms());
	snprintf(l3, sizeof(l3), "Wi-Fi %u/3  Batterie %u %%  Son %s  Vibr. %s",
		(unsigned)live->wifi, (unsigned)live->battery,
		feature_text(st->audio_state), feature_text(st->rumble_state));
	int w = ui_text_width(l3, 1);
	int w1 = ui_text_width(l1, 1), w2 = ui_text_width(l2, 1);
	if (w1 > w) w = w1;
	if (w2 > w) w = w2;
	ui_rect(c, 10, 10, w + 20, 3 * 28 + 14, C_PANEL);
	ui_text(c, 20, 16, l1, C_TEXT, 1);
	ui_text(c, 20, 44, l2, C_TEXT, 1);
	ui_text(c, 20, 72, l3, C_TEXT, 1);
}

static void draw_menu(Canvas *c, const Settings *s, int selected)
{
	const int row_h = 40, w = 820;
	int h = 70 + ITEM_COUNT * row_h + 60;
	int x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
	ui_rect(c, 0, 0, SCREEN_W, SCREEN_H, COLOR(0, 0, 0, 120));
	ui_rect(c, x, y, w, h, COLOR(20, 24, 34, 240));
	ui_text(c, x + 30, y + 20, "Réglages", C_ACCENT, 1);
	int ry = y + 70;
	char value[48];
	for (int i = 0; i < ITEM_COUNT; i++) {
		if (i == selected)
			ui_rect(c, x + 10, ry - 6, w - 20, row_h - 4, C_SELECT);
		ui_text(c, x + 30, ry, MENU_LABELS[i], C_TEXT, 1);
		menu_value_text(s, i, value, sizeof(value));
		if (value[0]) {
			char shown[64];
			snprintf(shown, sizeof(shown), "< %s >", value);
			ui_text(c, x + w - 30 - ui_text_width(shown, 1), ry, shown, i == selected ? C_TEXT : C_DIM, 1);
		}
		ry += row_h;
	}
	ui_text(c, x + 30, y + h - 44, "Haut/Bas : choisir   Gauche/Droite ou A : changer   B : fermer", C_DIM, 1);
}

static void draw_toast(Canvas *c, const char *text)
{
	int w = ui_text_width(text, 1) + 40;
	int x = (SCREEN_W - w) / 2, y = SCREEN_H - 90;
	ui_rect(c, x, y, w, 44, C_PANEL);
	ui_text(c, x + 20, y + 10, text, C_TEXT, 1);
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

	Settings settings;
	settings_load(&settings);

	// Affichage : un framebuffer lineaire RGBA dans lequel on dessine tout nous-memes.
	Framebuffer fb;
	framebufferCreate(&fb, nwindowGetDefault(), SCREEN_W, SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2);
	framebufferMakeLinear(&fb);
	u8 *frame = calloc(SCREEN_W * SCREEN_H, 4);	// derniere image recue, gardee pour redessiner par-dessus

	padConfigureInput(1, HidNpadStyleSet_NpadStandard);
	PadState pad;
	padInitializeDefault(&pad);
	hidInitializeTouchScreen();

	// Capteurs de mouvement : mode portable, manette Pro, Joy-Con en paire.
	HidSixAxisSensorHandle h_handheld, h_fullkey, h_dual[2];
	hidGetSixAxisSensorHandles(&h_handheld, 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
	hidGetSixAxisSensorHandles(&h_fullkey, 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
	hidGetSixAxisSensorHandles(h_dual, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
	hidStartSixAxisSensor(h_handheld);
	hidStartSixAxisSensor(h_fullkey);
	hidStartSixAxisSensor(h_dual[0]);
	hidStartSixAxisSensor(h_dual[1]);
	rumble_init();

	// Empeche la mise en veille automatique pendant qu'on joue sur le PC.
	appletSetAutoSleepDisabled(true);
	appletSetMediaPlaybackState(true);

	bool nifm_ok = R_SUCCEEDED(nifmInitialize(NifmServiceType_User));
	bool psm_ok = R_SUCCEEDED(psmInitialize());

	// Reseau : tampons de reception TCP plus grands pour la video.
	SocketInitConfig sock_cfg = *socketGetDefaultInitConfig();
	sock_cfg.tcp_rx_buf_size = 0x40000;
	sock_cfg.tcp_rx_buf_max_size = 0x100000;
	sock_cfg.tcp_tx_buf_size = 0x8000;
	sock_cfg.sb_efficiency = 8;
	bool net_ok = R_SUCCEEDED(socketInitialize(&sock_cfg));
	bool dsu_ok = net_ok && dsu_init();
	bool stream_ok = net_ok && stream_init();
	net_ok = dsu_ok && stream_ok;
	audio_init();
	audio_set_volume(settings.volume);

	char ip[32] = "?";
	if (net_ok) {
		struct in_addr addr;
		addr.s_addr = (in_addr_t)gethostid();
		snprintf(ip, sizeof(ip), "%s", inet_ntoa(addr));
	}

	u8 view = VIEW_GAMEPAD;
	bool view_combo_was_down = false;

	// Tactile au tour precedent, pour n'envoyer que les changements.
	bool touch_was_down = false;
	u32 touch_last_x = 0, touch_last_y = 0;
	// Vrai apres un geste a plusieurs doigts, jusqu'a ce que tous les doigts soient leves.
	bool multi_touch_lock = false;
	bool three_fingers_was_down = false;
	// Derniere acceleration mesuree avant de figer le gyroscope.
	HidVector frozen_accel = { 0.0f, 0.0f, 0.0f };

	bool menu_open = false;
	int menu_selected = 0;
	bool settings_dirty = false;	// a enregistrer sur la carte SD a la fermeture du menu

	char toast[64] = "";
	u64 toast_until = 0;

	LiveStats live = { 0, 0.0f, 0, 0 };
	u64 last_bytes = 0, last_live = 0, last_draw = 0;
	u32 shown_frames = 0;
	bool has_frame = false;		// `frame` contient une image valide

	while (appletMainLoop()) {
		u64 t = now_ns();
		padUpdate(&pad);
		u64 held = padGetButtons(&pad);
		u64 down = padGetButtonsDown(&pad);
		if ((held & HidNpadButton_Plus) && (held & HidNpadButton_Minus))
			break;

		// Nouveau compagnon : il commence sur l'ecran du GamePad et recoit nos reglages.
		if (stream_poll_new_connection()) {
			view = VIEW_GAMEPAD;
			has_frame = false;
			stream_send_settings(&settings, view);
		}
		StreamStats st;
		stream_get_stats(&st);
		if (!st.has_video)
			has_frame = false;

		// --- Tactile et gestes ---
		HidTouchScreenState touch;
		memset(&touch, 0, sizeof(touch));
		hidGetTouchScreenStates(&touch, 1);
		bool three_fingers = touch.count >= 3;
		if (three_fingers && !three_fingers_was_down) {
			menu_open = !menu_open;
			menu_selected = 0;
			if (!menu_open && settings_dirty) {
				settings_save(&settings);
				settings_dirty = false;
			}
		}
		three_fingers_was_down = three_fingers;
		if (touch.count >= 2)
			multi_touch_lock = true;
		else if (touch.count == 0)
			multi_touch_lock = false;
		bool gyro_paused = touch.count >= 2;

		// --- Menu des reglages ---
		if (menu_open) {
			int change = 0;
			if (down & HidNpadButton_AnyUp)
				menu_selected = (menu_selected + ITEM_COUNT - 1) % ITEM_COUNT;
			if (down & HidNpadButton_AnyDown)
				menu_selected = (menu_selected + 1) % ITEM_COUNT;
			if (down & HidNpadButton_AnyLeft)
				change = -1;
			if (down & (HidNpadButton_AnyRight | HidNpadButton_A))
				change = 1;
			bool close = (down & HidNpadButton_B) || ((down & HidNpadButton_A) && menu_selected == ITEM_CLOSE);
			if (change && menu_selected != ITEM_CLOSE) {
				if (menu_change(&settings, menu_selected, change))
					stream_send_settings(&settings, view);
				audio_set_volume(settings.volume);
				settings_dirty = true;
			}
			if (close) {
				menu_open = false;
				if (settings_dirty) {
					settings_save(&settings);
					settings_dirty = false;
				}
			}
		} else {
			// L3 + R3 : bascule de vue. Ces deux boutons ne sont pas transmis a Cemu pendant le raccourci.
			bool view_combo = (held & HidNpadButton_StickL) && (held & HidNpadButton_StickR);
			if (view_combo && !view_combo_was_down) {
				view = view == VIEW_GAMEPAD ? VIEW_TV : VIEW_GAMEPAD;
				stream_send_view(view);
				snprintf(toast, sizeof(toast), "%s", view == VIEW_TV ? "Écran TV" : "Écran du GamePad");
				toast_until = t + TOAST_NS;
			}
			view_combo_was_down = view_combo;
			if (view_combo)
				held &= ~(u64)(HidNpadButton_StickL | HidNpadButton_StickR);
		}

		// --- Manette vers Cemu ---
		DsuInput in;
		memset(&in, 0, sizeof(in));
		in.lx = in.ly = in.rx = in.ry = 128;
		HidSixAxisSensorState six;
		memset(&six, 0, sizeof(six));
		u32 style = padGetStyleSet(&pad);
		if (style & HidNpadStyleTag_NpadHandheld)
			hidGetSixAxisSensorStates(h_handheld, &six, 1);
		else if (style & HidNpadStyleTag_NpadFullKey)
			hidGetSixAxisSensorStates(h_fullkey, &six, 1);
		else if (style & HidNpadStyleTag_NpadJoyDual)
			hidGetSixAxisSensorStates(h_dual[1], &six, 1);	// Joy-Con droit

		if (gyro_paused || menu_open)
			six.acceleration = frozen_accel;
		else
			frozen_accel = six.acceleration;

		// Menu ouvert : la manette est neutre pour Cemu (sticks au centre, rien d'appuye, pas de rotation).
		if (!menu_open) {
			HidAnalogStickState ls = padGetStickPos(&pad, 0);
			HidAnalogStickState rs = padGetStickPos(&pad, 1);
			float dz = settings.deadzone / 100.0f;
			in.buttons = held;
			stick_to_dsu(&ls, dz, &in.lx, &in.ly);
			stick_to_dsu(&rs, dz, &in.rx, &in.ry);
		}
		in.accel[0] = six.acceleration.x;
		in.accel[1] = six.acceleration.z;
		in.accel[2] = -six.acceleration.y;
		if (!gyro_paused && !menu_open) {
			// La Switch donne des tours par seconde ; le protocole attend des degres par seconde.
			float k = 360.0f * settings.gyro_sens / 100.0f;
			in.gyro[0] = six.angular_velocity.x * k * (settings.gyro_invert_v ? -1.0f : 1.0f);
			in.gyro[1] = six.angular_velocity.z * k * (settings.gyro_invert_h ? -1.0f : 1.0f);
			in.gyro[2] = -six.angular_velocity.y * k;
		}
		if (net_ok) {
			dsu_poll(t);
			dsu_send(&in, t);
		}

		// --- Tactile vers le PC : un seul doigt, ecran du GamePad, menu ferme ---
		bool touch_down = touch.count == 1 && !multi_touch_lock && !menu_open && view == VIEW_GAMEPAD;
		u32 tx = touch_down ? touch.touches[0].x : touch_last_x;
		u32 ty = touch_down ? touch.touches[0].y : touch_last_y;
		if (touch_down != touch_was_down || (touch_down && (tx != touch_last_x || ty != touch_last_y)))
			stream_send_touch(touch_down, (u16)tx, (u16)ty);
		touch_was_down = touch_down;
		touch_last_x = tx;
		touch_last_y = ty;

		// --- Vibrations, reseau ---
		rumble_update(style, settings.rumble_on && !menu_open, t);
		if (net_ok)
			stream_discovery_tick(t);

		// --- Performances (chaque seconde) ---
		if (t - last_live >= 1000000000ULL) {
			float secs = last_live ? (t - last_live) / 1e9f : 1.0f;
			live.fps = (u32)(shown_frames / secs + 0.5f);
			live.mbps = (st.bytes - last_bytes) * 8.0f / 1e6f / secs;
			shown_frames = 0;
			last_bytes = st.bytes;
			last_live = t;
			if (nifm_ok) {
				NifmInternetConnectionType ctype;
				NifmInternetConnectionStatus cstatus;
				u32 strength = 0;
				if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&ctype, &strength, &cstatus)))
					live.wifi = strength;
			}
			if (psm_ok)
				psmGetBatteryChargePercentage(&live.battery);
		}

		// --- Affichage ---
		bool new_frame = stream_take_frame(frame);
		if (new_frame) {
			has_frame = true;
			shown_frames++;
		}
		bool overlay = menu_open || settings.show_stats || t < toast_until;
		bool redraw = new_frame
			|| (!has_frame && t - last_draw > HOME_REDRAW_NS)
			|| (overlay && t - last_draw > OVERLAY_REDRAW_NS)
			|| (toast_until && t >= toast_until);	// effacer le message une fois expire
		if (toast_until && t >= toast_until)
			toast_until = 0;
		if (redraw) {
			u32 stride;
			Canvas c;
			c.pixels = (u8 *)framebufferBegin(&fb, &stride);
			c.stride = stride;
			c.width = SCREEN_W;
			c.height = SCREEN_H;
			if (has_frame) {
				for (int y = 0; y < SCREEN_H; y++)
					memcpy(c.pixels + (size_t)y * stride, frame + (size_t)y * SCREEN_W * 4, SCREEN_W * 4);
				if (settings.show_stats)
					draw_stats(&c, &st, &live);
			} else {
				DsuStats ds;
				dsu_get_stats(&ds);
				draw_home(&c, ip, &st, &ds, net_ok);
			}
			if (t < toast_until)
				draw_toast(&c, toast);
			if (menu_open)
				draw_menu(&c, &settings, menu_selected);
			framebufferEnd(&fb);
			last_draw = t;
		}

		svcSleepThread(4000000);	// environ 250 tours par seconde
	}

	if (settings_dirty)
		settings_save(&settings);
	rumble_stop();
	if (stream_ok)
		stream_exit();
	if (dsu_ok)
		dsu_exit();
	audio_exit();
	socketExit();
	if (nifm_ok)
		nifmExit();
	if (psm_ok)
		psmExit();
	hidStopSixAxisSensor(h_handheld);
	hidStopSixAxisSensor(h_fullkey);
	hidStopSixAxisSensor(h_dual[0]);
	hidStopSixAxisSensor(h_dual[1]);
	appletSetAutoSleepDisabled(false);
	appletSetMediaPlaybackState(false);
	framebufferClose(&fb);
	free(frame);
	return 0;
}
