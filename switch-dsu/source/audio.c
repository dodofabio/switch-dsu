#include <string.h>
#include <malloc.h>
#include "audio.h"

#define SAMPLE_RATE		48000
#define CHANNELS		2
#define BUF_FRAMES		512				// ~10,7 ms par tampon de sortie
#define BUF_BYTES		(BUF_FRAMES * CHANNELS * sizeof(s16))
#define BUF_ALLOC		((BUF_BYTES + 0xFFF) & ~0xFFF)	// audout exige des tampons alignes sur 0x1000
#define NUM_BUFS		4

// File d'attente circulaire entre le fil reseau (qui ecrit) et le fil audio (qui lit).
#define RING_FRAMES		(SAMPLE_RATE / 2)		// 0,5 s au maximum
#define PREBUFFER_FRAMES	(SAMPLE_RATE * 40 / 1000)	// 40 ms en reserve avant de commencer a jouer
#define MAX_LATENCY_FRAMES	(SAMPLE_RATE * 120 / 1000)	// au-dela de 120 ms d'avance...
#define TARGET_FRAMES		(SAMPLE_RATE * 50 / 1000)	// ...on jette le surplus pour revenir a 50 ms

static s16		g_ring[RING_FRAMES * CHANNELS];
static u32		g_ring_read = 0;	// position de lecture (en paires d'echantillons)
static u32		g_ring_count = 0;	// paires d'echantillons en attente
static Mutex		g_lock;
static bool		g_playing = false;	// false tant que la reserve n'est pas remplie
static volatile u32	g_volume = 100;

static AudioOutBuffer	g_bufs[NUM_BUFS];
static void		*g_buf_data[NUM_BUFS];
static Thread		g_thread;
static volatile bool	g_running = false;
static bool		g_ready = false;

void audio_push(const s16 *samples, u32 frames)
{
	mutexLock(&g_lock);
	for (u32 i = 0; i < frames; i++) {
		if (g_ring_count == RING_FRAMES) {
			// File pleine : on ecrase le plus ancien.
			g_ring_read = (g_ring_read + 1) % RING_FRAMES;
			g_ring_count--;
		}
		u32 w = (g_ring_read + g_ring_count) % RING_FRAMES;
		g_ring[w * 2] = samples[i * 2];
		g_ring[w * 2 + 1] = samples[i * 2 + 1];
		g_ring_count++;
	}
	mutexUnlock(&g_lock);
}

void audio_flush(void)
{
	mutexLock(&g_lock);
	g_ring_read = 0;
	g_ring_count = 0;
	g_playing = false;
	mutexUnlock(&g_lock);
}

void audio_set_volume(u8 percent)
{
	g_volume = percent > 100 ? 100 : percent;
}

u32 audio_buffered_ms(void)
{
	return g_ring_count * 1000 / SAMPLE_RATE;
}

// Remplit un tampon de sortie avec le son en attente (ou du silence).
static void fill_buffer(s16 *out)
{
	memset(out, 0, BUF_BYTES);
	mutexLock(&g_lock);
	if (g_ring_count > MAX_LATENCY_FRAMES) {
		u32 drop = g_ring_count - TARGET_FRAMES;
		g_ring_read = (g_ring_read + drop) % RING_FRAMES;
		g_ring_count -= drop;
	}
	if (!g_playing && g_ring_count >= PREBUFFER_FRAMES)
		g_playing = true;
	if (g_playing) {
		u32 n = g_ring_count < BUF_FRAMES ? g_ring_count : BUF_FRAMES;
		u32 vol = g_volume;
		for (u32 i = 0; i < n; i++) {
			u32 r = (g_ring_read + i) % RING_FRAMES;
			out[i * 2] = (s16)((s32)g_ring[r * 2] * (s32)vol / 100);
			out[i * 2 + 1] = (s16)((s32)g_ring[r * 2 + 1] * (s32)vol / 100);
		}
		g_ring_read = (g_ring_read + n) % RING_FRAMES;
		g_ring_count -= n;
		if (n < BUF_FRAMES)
			g_playing = false;	// plus rien : on se remet en attente de la reserve
	}
	mutexUnlock(&g_lock);
	armDCacheFlush(out, BUF_BYTES);
}

static void audio_thread(void *arg)
{
	(void)arg;
	for (int i = 0; i < NUM_BUFS; i++) {
		fill_buffer((s16 *)g_buf_data[i]);
		audoutAppendAudioOutBuffer(&g_bufs[i]);
	}
	while (g_running) {
		AudioOutBuffer *released = NULL;
		u32 count = 0;
		Result rc = audoutWaitPlayFinish(&released, &count, 100000000ULL);	// 100 ms au plus
		if (R_FAILED(rc) || !released || count == 0)
			continue;
		fill_buffer((s16 *)released->buffer);
		audoutAppendAudioOutBuffer(released);
	}
}

bool audio_init(void)
{
	mutexInit(&g_lock);
	if (R_FAILED(audoutInitialize()))
		return false;
	if (R_FAILED(audoutStartAudioOut())) {
		audoutExit();
		return false;
	}
	for (int i = 0; i < NUM_BUFS; i++) {
		g_buf_data[i] = memalign(0x1000, BUF_ALLOC);
		if (!g_buf_data[i])
			return false;
		memset(&g_bufs[i], 0, sizeof(g_bufs[i]));
		g_bufs[i].buffer = g_buf_data[i];
		g_bufs[i].buffer_size = BUF_ALLOC;
		g_bufs[i].data_size = BUF_BYTES;
		g_bufs[i].data_offset = 0;
	}
	g_running = true;
	if (R_FAILED(threadCreate(&g_thread, audio_thread, NULL, NULL, 0x8000, 0x2B, -2)))
		return false;
	if (R_FAILED(threadStart(&g_thread))) {
		threadClose(&g_thread);
		return false;
	}
	g_ready = true;
	return true;
}

void audio_exit(void)
{
	if (g_ready) {
		g_running = false;
		threadWaitForExit(&g_thread);
		threadClose(&g_thread);
		audoutStopAudioOut();
		audoutExit();
		g_ready = false;
	}
	for (int i = 0; i < NUM_BUFS; i++) {
		free(g_buf_data[i]);
		g_buf_data[i] = NULL;
	}
}
