#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include "stream.h"
#include "protocol.h"
#include "video.h"
#include "audio.h"
#include "rumble.h"

#define FRAME_BYTES		(SCREEN_W * SCREEN_H * 4)
#define FFMPEG_PADDING		64			// octets a zero exiges apres les donnees H.264
#define KEYFRAME_COOLDOWN_NS	500000000ULL		// au plus une demande d'image complete par demi-seconde
#define DISCOVERY_PERIOD_NS	1000000000ULL		// une annonce par seconde

// Image partagee entre le fil reseau (qui ecrit) et la boucle principale (qui lit).
static Mutex		g_frame_lock;
static u8		*g_frame = NULL;
static bool		g_frame_ready = false;

// Etat de la liaison, protege par g_stats_lock.
static Mutex		g_stats_lock;
static StreamStats	g_stats;

static Thread		g_thread;
static bool		g_thread_ok = false;
static volatile bool	g_running = true;
static volatile int	g_client = -1;			// connexion TCP avec le compagnon
static volatile bool	g_new_connection = false;
static Mutex		g_send_lock;			// deux fils peuvent envoyer : un seul a la fois

static int		g_discovery_sock = -1;
static u64		g_last_discovery = 0;

static void put_u16(u8 *p, u16 v) { memcpy(p, &v, 2); }
static void put_u32(u8 *p, u32 v) { memcpy(p, &v, 4); }

// Envoie tout le tampon (send peut n'en envoyer qu'une partie).
static bool send_all(int fd, const u8 *data, size_t len)
{
	while (len > 0) {
		ssize_t n = send(fd, data, len, 0);
		if (n <= 0)
			return false;
		data += n;
		len -= (size_t)n;
	}
	return true;
}

static void send_packet(u8 type, const void *payload, u32 len)
{
	u8 header[PACKET_HEADER_SIZE] = { type, 0, 0, 0 };
	put_u32(header + 4, len);
	mutexLock(&g_send_lock);
	int fd = g_client;	// lu sous le verrou : la connexion ne peut pas etre fermee pendant l'envoi
	if (fd >= 0 && send_all(fd, header, sizeof(header)) && len > 0)
		send_all(fd, (const u8 *)payload, len);
	mutexUnlock(&g_send_lock);
}

void stream_send_touch(bool down, u16 x, u16 y)
{
	u8 p[6];
	p[0] = down ? 1 : 0;
	p[1] = 0;
	put_u16(p + 2, x);
	put_u16(p + 4, y);
	send_packet(PKT_TOUCH, p, sizeof(p));
}

void stream_send_view(u8 view)
{
	send_packet(PKT_VIEW, &view, 1);
}

// Reglages utiles au PC (8 octets) : codec, images/s, debit, qualite JPEG, son, vibrations, vue.
void stream_send_settings(const Settings *s, u8 view)
{
	u8 p[8];
	p[0] = s->codec;
	p[1] = s->fps;
	put_u16(p + 2, settings_bitrate_kbps(s));
	p[4] = settings_jpeg_quality(s);
	p[5] = s->audio_on;
	p[6] = s->rumble_on;
	p[7] = view;
	send_packet(PKT_SETTINGS, p, sizeof(p));
}

// Attend que la socket soit lisible, en verifiant regulierement si on doit s'arreter.
static bool wait_readable(int fd)
{
	while (g_running) {
		fd_set set;
		FD_ZERO(&set);
		FD_SET(fd, &set);
		struct timeval tv = { 0, 100000 };	// 100 ms
		int r = select(fd + 1, &set, NULL, NULL, &tv);
		if (r > 0)
			return true;
		if (r < 0)
			return false;
	}
	return false;
}

static bool recv_all(int fd, u8 *buf, size_t len)
{
	size_t done = 0;
	while (done < len) {
		if (!wait_readable(fd))
			return false;
		ssize_t n = recv(fd, buf + done, len - done, 0);
		if (n <= 0)
			return false;
		done += (size_t)n;
	}
	return true;
}

static u64 now_ns(void)
{
	return armTicksToNs(armGetSystemTick());
}

// Une image vient d'etre decodee dans `decoded` : on la publie pour l'affichage.
static void publish_frame(const u8 *decoded, u8 codec, u64 decode_ns)
{
	mutexLock(&g_frame_lock);
	memcpy(g_frame, decoded, FRAME_BYTES);
	g_frame_ready = true;
	mutexUnlock(&g_frame_lock);

	mutexLock(&g_stats_lock);
	g_stats.frames++;
	g_stats.has_video = true;
	g_stats.codec = codec;
	g_stats.decode_us = (u32)(decode_ns / 1000);
	mutexUnlock(&g_stats_lock);
}

// Traite une connexion du compagnon jusqu'a sa fermeture.
static void handle_client(int fd, u8 *rx, u8 *decoded)
{
	u64 last_keyframe_request = 0;
	u32 version = PROTOCOL_VERSION;
	send_packet(PKT_HELLO, &version, 4);

	for (;;) {
		u8 header[PACKET_HEADER_SIZE];
		if (!recv_all(fd, header, sizeof(header)))
			break;
		u8 type = header[0];
		u32 len;
		memcpy(&len, header + 4, 4);
		if (len > MAX_PACKET_SIZE)
			break;
		if (len > 0 && !recv_all(fd, rx, len))
			break;
		memset(rx + len, 0, FFMPEG_PADDING);

		mutexLock(&g_stats_lock);
		g_stats.bytes += len + sizeof(header);
		mutexUnlock(&g_stats_lock);

		switch (type) {
		case PKT_VIDEO_JPEG: {
			u64 t0 = now_ns();
			if (video_decode_jpeg(rx, len, decoded))
				publish_frame(decoded, CODEC_JPEG, now_ns() - t0);
			break;
		}
		case PKT_VIDEO_H264: {
			u64 t0 = now_ns();
			int r = video_decode_h264(rx, len, decoded);
			if (r > 0) {
				publish_frame(decoded, CODEC_H264, now_ns() - t0);
			} else if (r < 0 && now_ns() - last_keyframe_request > KEYFRAME_COOLDOWN_NS) {
				last_keyframe_request = now_ns();
				send_packet(PKT_KEYFRAME, NULL, 0);
			}
			break;
		}
		case PKT_AUDIO_PCM:
			audio_push((const s16 *)rx, len / 4);
			break;
		case PKT_RUMBLE:
			if (len >= 2)
				rumble_set(rx[0], rx[1]);
			break;
		case PKT_PING:
			if (len >= 10) {
				send_packet(PKT_PONG, rx, 8);
				u16 rtt;
				memcpy(&rtt, rx + 8, 2);
				mutexLock(&g_stats_lock);
				g_stats.rtt_ms = rtt;
				mutexUnlock(&g_stats_lock);
			}
			break;
		case PKT_STATUS:
			if (len >= 4) {
				mutexLock(&g_stats_lock);
				g_stats.audio_state = rx[1];
				g_stats.rumble_state = rx[2];
				memset(g_stats.encoder, 0, sizeof(g_stats.encoder));
				if (len > 4) {
					u32 n = len - 4;
					if (n > sizeof(g_stats.encoder) - 1)
						n = sizeof(g_stats.encoder) - 1;
					memcpy(g_stats.encoder, rx + 4, n);
				}
				mutexUnlock(&g_stats_lock);
			}
			break;
		default:
			break;	// message inconnu (version plus recente du compagnon) : ignore
		}
	}
}

static void stream_thread(void *arg)
{
	(void)arg;
	video_init();
	u8 *rx = malloc(MAX_PACKET_SIZE + FFMPEG_PADDING);
	u8 *decoded = malloc(FRAME_BYTES);
	int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (!rx || !decoded || listen_fd < 0)
		goto out;

	int yes = 1;
	setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = htons(STREAM_PORT);
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(listen_fd, (struct sockaddr *)&local, sizeof(local)) < 0 || listen(listen_fd, 1) < 0)
		goto out;

	while (g_running) {
		if (!wait_readable(listen_fd))
			break;
		int fd = accept(listen_fd, NULL, NULL);
		if (fd < 0)
			continue;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

		video_reset_h264();
		mutexLock(&g_stats_lock);
		g_stats.connected = true;
		g_stats.has_video = false;
		g_stats.rtt_ms = 0;
		g_stats.audio_state = FEATURE_OFF;
		g_stats.rumble_state = FEATURE_OFF;
		g_stats.encoder[0] = '\0';
		mutexUnlock(&g_stats_lock);
		g_client = fd;
		g_new_connection = true;

		handle_client(fd, rx, decoded);

		mutexLock(&g_send_lock);	// attend qu'un envoi en cours se termine avant de fermer
		g_client = -1;
		close(fd);
		mutexUnlock(&g_send_lock);
		rumble_set(0, 0);
		audio_flush();
		mutexLock(&g_stats_lock);
		g_stats.connected = false;
		g_stats.has_video = false;
		mutexUnlock(&g_stats_lock);
	}

out:
	if (listen_fd >= 0)
		close(listen_fd);
	free(decoded);
	free(rx);
	video_exit();
}

bool stream_init(void)
{
	mutexInit(&g_frame_lock);
	mutexInit(&g_stats_lock);
	mutexInit(&g_send_lock);
	memset(&g_stats, 0, sizeof(g_stats));
	g_frame = calloc(FRAME_BYTES, 1);
	if (!g_frame)
		return false;

	// Socket d'annonce : diffusion (broadcast) sur tout le reseau local.
	g_discovery_sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (g_discovery_sock >= 0) {
		int yes = 1;
		setsockopt(g_discovery_sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
		fcntl(g_discovery_sock, F_SETFL, fcntl(g_discovery_sock, F_GETFL, 0) | O_NONBLOCK);
	}

	// Pile de 0x80000 : FFmpeg en demande beaucoup pendant le decodage.
	if (R_SUCCEEDED(threadCreate(&g_thread, stream_thread, NULL, NULL, 0x80000, 0x2C, -2)))
		g_thread_ok = R_SUCCEEDED(threadStart(&g_thread));
	return g_thread_ok;
}

void stream_exit(void)
{
	g_running = false;
	int fd = g_client;
	if (fd >= 0)
		shutdown(fd, SHUT_RDWR);
	if (g_thread_ok) {
		threadWaitForExit(&g_thread);
		threadClose(&g_thread);
		g_thread_ok = false;
	}
	if (g_discovery_sock >= 0)
		close(g_discovery_sock);
	g_discovery_sock = -1;
	free(g_frame);
	g_frame = NULL;
}

bool stream_take_frame(u8 *dst)
{
	bool got = false;
	if (!g_frame_ready)
		return false;
	mutexLock(&g_frame_lock);
	if (g_frame_ready) {
		memcpy(dst, g_frame, FRAME_BYTES);
		g_frame_ready = false;
		got = true;
	}
	mutexUnlock(&g_frame_lock);
	return got;
}

void stream_get_stats(StreamStats *out)
{
	mutexLock(&g_stats_lock);
	*out = g_stats;
	mutexUnlock(&g_stats_lock);
}

bool stream_poll_new_connection(void)
{
	if (!g_new_connection)
		return false;
	g_new_connection = false;
	return true;
}

// Annonce : "SWGP", u16 version du protocole, u16 port TCP. Le PC ecoute sur DISCOVERY_PORT.
void stream_discovery_tick(u64 now)
{
	if (g_discovery_sock < 0 || g_client >= 0 || now - g_last_discovery < DISCOVERY_PERIOD_NS)
		return;
	g_last_discovery = now;

	u8 msg[8];
	memcpy(msg, DISCOVERY_MAGIC, 4);
	put_u16(msg + 4, PROTOCOL_VERSION);
	put_u16(msg + 6, STREAM_PORT);

	struct sockaddr_in dst;
	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = htons(DISCOVERY_PORT);

	// Diffusion generale, puis diffusion sur le sous-reseau (a.b.c.255) au cas ou la box filtre la premiere.
	dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	sendto(g_discovery_sock, msg, sizeof(msg), 0, (struct sockaddr *)&dst, sizeof(dst));
	u32 ip = (u32)gethostid();	// ordre reseau : a.b.c.d
	if (ip != 0) {
		dst.sin_addr.s_addr = htonl((ntohl(ip) & 0xFFFFFF00u) | 0xFFu);
		sendto(g_discovery_sock, msg, sizeof(msg), 0, (struct sockaddr *)&dst, sizeof(dst));
	}
}
