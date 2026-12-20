#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "dsu.h"
#include "protocol.h"

#define DSU_VERSION		1001
#define MAX_CLIENTS		4
#define CLIENT_TIMEOUT_NS	5000000000ULL	// un client qui ne redemande rien pendant 5 s est oublie

#define MSG_VERSION	0x100000
#define MSG_PORTS	0x100001
#define MSG_DATA	0x100002

// Un client DSU (Cemu) qui a demande a recevoir les donnees.
typedef struct {
	bool			used;
	struct sockaddr_in	addr;
	u64			last_request;
} Client;

static int	g_sock = -1;
static Client	g_clients[MAX_CLIENTS];
static u32	g_server_id = 0;
static u32	g_packet_number = 0;
static u32	g_requests = 0;
static u32	g_crc_table[256];

static void crc_init(void)
{
	for (u32 i = 0; i < 256; i++) {
		u32 c = i;
		for (int k = 0; k < 8; k++)
			c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		g_crc_table[i] = c;
	}
}

static u32 crc32_calc(const u8 *data, size_t len)
{
	u32 c = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; i++)
		c = g_crc_table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

static void put_u16(u8 *p, u16 v) { memcpy(p, &v, 2); }
static void put_u32(u8 *p, u32 v) { memcpy(p, &v, 4); }
static void put_u64(u8 *p, u64 v) { memcpy(p, &v, 8); }
static void put_f32(u8 *p, float v) { memcpy(p, &v, 4); }

static void write_header(u8 *pkt, size_t total_len)
{
	memcpy(pkt, "DSUS", 4);
	put_u16(pkt + 4, DSU_VERSION);
	put_u16(pkt + 6, (u16)(total_len - 16));
	put_u32(pkt + 8, 0);
	put_u32(pkt + 12, g_server_id);
}

static void finish_packet(u8 *pkt, size_t total_len)
{
	put_u32(pkt + 8, 0);
	put_u32(pkt + 8, crc32_calc(pkt, total_len));
}

// Debut commun des reponses "ports" et "donnees" (12 octets) : decrit la manette d'un slot.
static void write_slot_info(u8 *p, u8 slot, bool connected)
{
	p[0] = slot;
	p[1] = connected ? 2 : 0;	// 2 = connectee
	p[2] = connected ? 2 : 0;	// 2 = gyroscope complet
	p[3] = connected ? 2 : 0;	// 2 = sans fil
	memset(p + 4, 0, 6);		// adresse MAC
	if (connected)
		p[9] = 0xAA;		// fausse MAC non nulle
	p[10] = connected ? 0x05 : 0;	// batterie : pleine
	p[11] = connected ? 1 : 0;	// manette active
}

bool dsu_init(void)
{
	crc_init();
	memset(g_clients, 0, sizeof(g_clients));
	g_server_id = (u32)armGetSystemTick() ^ 0x5D5A1234u;
	g_sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (g_sock < 0)
		return false;
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = htons(DSU_PORT);
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(g_sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
		close(g_sock);
		g_sock = -1;
		return false;
	}
	fcntl(g_sock, F_SETFL, fcntl(g_sock, F_GETFL, 0) | O_NONBLOCK);
	return true;
}

void dsu_exit(void)
{
	if (g_sock >= 0)
		close(g_sock);
	g_sock = -1;
}

void dsu_poll(u64 now)
{
	if (g_sock < 0)
		return;
	u8 rx[128], tx[128];
	for (;;) {
		struct sockaddr_in from;
		socklen_t fromlen = sizeof(from);
		ssize_t n = recvfrom(g_sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &fromlen);
		if (n < 20 || memcmp(rx, "DSUC", 4) != 0)
			break;
		g_requests++;
		u32 type;
		memcpy(&type, rx + 16, 4);

		if (type == MSG_VERSION) {
			size_t len = 24;
			memset(tx, 0, sizeof(tx));
			write_header(tx, len);
			put_u32(tx + 16, MSG_VERSION);
			put_u16(tx + 20, DSU_VERSION);
			finish_packet(tx, len);
			sendto(g_sock, tx, len, 0, (struct sockaddr *)&from, fromlen);
		} else if (type == MSG_PORTS && n >= 24) {
			s32 count;
			memcpy(&count, rx + 20, 4);
			if (count < 0) count = 0;
			if (count > 4) count = 4;
			for (s32 i = 0; i < count && 24 + i < n; i++) {
				u8 slot = rx[24 + i];
				size_t len = 32;
				memset(tx, 0, sizeof(tx));
				write_header(tx, len);
				put_u32(tx + 16, MSG_PORTS);
				write_slot_info(tx + 20, slot, slot == 0);
				finish_packet(tx, len);
				sendto(g_sock, tx, len, 0, (struct sockaddr *)&from, fromlen);
			}
		} else if (type == MSG_DATA) {
			int free_idx = -1, found = -1;
			for (int i = 0; i < MAX_CLIENTS; i++) {
				if (g_clients[i].used && g_clients[i].addr.sin_addr.s_addr == from.sin_addr.s_addr
					&& g_clients[i].addr.sin_port == from.sin_port)
					found = i;
				else if (!g_clients[i].used && free_idx < 0)
					free_idx = i;
			}
			int idx = found >= 0 ? found : free_idx;
			if (idx >= 0) {
				g_clients[idx].used = true;
				g_clients[idx].addr = from;
				g_clients[idx].last_request = now;
			}
		}
	}
}

void dsu_send(const DsuInput *in, u64 now)
{
	if (g_sock < 0)
		return;
	u8 tx[128];
	size_t len = 100;
	memset(tx, 0, sizeof(tx));
	write_header(tx, len);
	put_u32(tx + 16, MSG_DATA);
	write_slot_info(tx + 20, 0, true);
	u8 *d = tx + 31;
	d[0] = 1;			// manette active
	put_u32(d + 1, g_packet_number++);

	u64 held = in->buttons;
	u8 b1 = 0, b2 = 0;
	if (held & HidNpadButton_Left)		b1 |= 0x80;
	if (held & HidNpadButton_Down)		b1 |= 0x40;
	if (held & HidNpadButton_Right)		b1 |= 0x20;
	if (held & HidNpadButton_Up)		b1 |= 0x10;
	if (held & HidNpadButton_Plus)		b1 |= 0x08;
	if (held & HidNpadButton_StickR)	b1 |= 0x04;
	if (held & HidNpadButton_StickL)	b1 |= 0x02;
	if (held & HidNpadButton_Minus)		b1 |= 0x01;
	if (held & HidNpadButton_Y)		b2 |= 0x80;	// gauche
	if (held & HidNpadButton_B)		b2 |= 0x40;	// bas
	if (held & HidNpadButton_A)		b2 |= 0x20;	// droite
	if (held & HidNpadButton_X)		b2 |= 0x10;	// haut
	if (held & HidNpadButton_R)		b2 |= 0x08;
	if (held & HidNpadButton_L)		b2 |= 0x04;
	if (held & HidNpadButton_ZR)		b2 |= 0x02;
	if (held & HidNpadButton_ZL)		b2 |= 0x01;
	d[5] = b1;
	d[6] = b2;
	d[7] = 0;				// bouton HOME (non lisible)
	d[8] = 0;				// le tactile passe par le PC, pas par DSU
	d[9] = in->lx;
	d[10] = in->ly;
	d[11] = in->rx;
	d[12] = in->ry;
	d[13] = (b1 & 0x80) ? 255 : 0;
	d[14] = (b1 & 0x40) ? 255 : 0;
	d[15] = (b1 & 0x20) ? 255 : 0;
	d[16] = (b1 & 0x10) ? 255 : 0;
	d[17] = (b2 & 0x80) ? 255 : 0;
	d[18] = (b2 & 0x40) ? 255 : 0;
	d[19] = (b2 & 0x20) ? 255 : 0;
	d[20] = (b2 & 0x10) ? 255 : 0;
	d[21] = (b2 & 0x08) ? 255 : 0;
	d[22] = (b2 & 0x04) ? 255 : 0;
	d[23] = (b2 & 0x02) ? 255 : 0;
	d[24] = (b2 & 0x01) ? 255 : 0;
	put_u64(d + 37, now / 1000);	// horodatage en microsecondes
	put_f32(d + 45, in->accel[0]);
	put_f32(d + 49, in->accel[1]);
	put_f32(d + 53, in->accel[2]);
	put_f32(d + 57, in->gyro[0]);
	put_f32(d + 61, in->gyro[1]);
	put_f32(d + 65, in->gyro[2]);
	finish_packet(tx, len);

	for (int i = 0; i < MAX_CLIENTS; i++) {
		if (!g_clients[i].used)
			continue;
		if (now - g_clients[i].last_request > CLIENT_TIMEOUT_NS) {
			g_clients[i].used = false;
			continue;
		}
		sendto(g_sock, tx, len, 0, (struct sockaddr *)&g_clients[i].addr, sizeof(g_clients[i].addr));
	}
}

void dsu_get_stats(DsuStats *out)
{
	out->requests = g_requests;
	out->clients = 0;
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (g_clients[i].used)
			out->clients++;
}
