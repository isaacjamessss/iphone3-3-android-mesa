/*
 * a2dpgain (2026-12-16): audio.a2dp.default.so wrapper for KitKat. Loads the real A2DP HAL
 * (/system/lib/hw/audio.a2dp.nexus7.so, Nexus 7 KOT49H) and boosts its 16-bit output (soft-knee compressor).
 * KitKat has no AVRCP absolute volume, so headphones without their own volume buttons stay at their internal
 * default level; this makes up the difference on the phone. v2: soft-knee compressor (v1 peak limiter did
 * nothing audible on full-scale music).
 *   persist.t4.a2dp.gain = boost in percent (default 250 = +8 dB; 100 = off), read at every stream open and
 *   every ~2 s while playing.
 * Only two function pointers are swapped (KitKat 32-bit layouts, hardware/libhardware kitkat-release):
 *   struct audio_hw_device: open_output_stream at byte 108, close_output_stream at 112
 *   struct audio_stream_out: common.get_format at byte 16, write at byte 64
 */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <android/log.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "a2dpgain", __VA_ARGS__)
#define ORIG "/system/lib/hw/audio.a2dp.nexus7.so"

typedef struct hw_module_t hw_module_t;
typedef struct hw_device_t hw_device_t;
typedef struct { int (*open)(const hw_module_t *, const char *, hw_device_t **); } hw_module_methods_t;
struct hw_module_t {
	uint32_t tag; uint16_t module_api_version, hal_api_version;
	const char *id, *name, *author; hw_module_methods_t *methods; void *dso; uint32_t reserved[25];
};

typedef int (*open_out_fn)(void *dev, int handle, uint32_t devices, int flags, void *config, void **out);
typedef void (*close_out_fn)(void *dev, void *out);
typedef ssize_t (*write_fn)(void *out, const void *buf, size_t bytes);
typedef int (*get_format_fn)(const void *out);
#define DEV_OPEN_OUT	(108 / 4)
#define DEV_CLOSE_OUT	(112 / 4)
#define OUT_GET_FORMAT	(16 / 4)
#define OUT_WRITE	(64 / 4)

static open_out_fn orig_open_out;
static close_out_fn orig_close_out;

#define MAXS 4
static struct st { void *out; write_fn write; int16_t *buf; size_t cap; float target, gain; unsigned n; } sts[MAXS];

static float read_gain(void)
{
	char v[PROP_VALUE_MAX] = "";
	int pct = __system_property_get("persist.t4.a2dp.gain", v) > 0 ? atoi(v) : 250;
	if (pct < 10) pct = 10;
	if (pct > 800) pct = 800;
	return pct / 100.0f;
}

static ssize_t gain_write(void *out, const void *buf, size_t bytes)
{
	struct st *s = NULL;
	for (int i = 0; i < MAXS; i++) if (sts[i].out == out) s = &sts[i];
	if (!s) return -1;
	if ((++s->n & 255) == 0) s->target = read_gain();
	if (s->target == 1.0f && s->gain == 1.0f) return s->write(out, buf, bytes);
	size_t n = bytes / 2;
	if (s->cap < n) {
		int16_t *nb = realloc(s->buf, n * 2);
		if (!nb) return s->write(out, buf, bytes);
		s->buf = nb; s->cap = n;
	}
	const int16_t *in = buf;
	/* boost + soft knee: linear up to KNEE of full scale, above it tanh-rounded into the remaining headroom,
	 * so loud (already full-scale) music gets louder too instead of being turned back down */
	const float KNEE = 0.5f, inv = 1.0f / 32768.0f;
	float g0 = s->gain, g1 = s->target;
	for (size_t i = 0; i < n; i++) {
		float g = g0 + (g1 - g0) * (float)i / (float)n;
		float y = in[i] * inv * g, a = y < 0 ? -y : y;
		if (a > KNEE) a = KNEE + (1.0f - KNEE) * tanhf((a - KNEE) / (1.0f - KNEE));
		int v = (int)((y < 0 ? -a : a) * 32767.0f);
		s->buf[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	}
	s->gain = g1;
	return s->write(out, s->buf, bytes);
}

static int gain_open_out(void *dev, int handle, uint32_t devices, int flags, void *config, void **out)
{
	int r = orig_open_out(dev, handle, devices, flags, config, out);
	if (r || !out || !*out) return r;
	void **fp = *out;
	int fmt = ((get_format_fn)fp[OUT_GET_FORMAT])(*out);
	if (fmt != 1) { LOG("output format 0x%x is not PCM16: no gain", fmt); return r; }
	for (int i = 0; i < MAXS; i++) if (!sts[i].out) {
		sts[i].out = *out; sts[i].write = (write_fn)fp[OUT_WRITE];
		sts[i].target = read_gain(); sts[i].gain = 1.0f; sts[i].n = 0;
		fp[OUT_WRITE] = (void *)gain_write;
		LOG("A2DP output %p: gain %.0f%%", *out, sts[i].target * 100);
		break;
	}
	return r;
}

static void gain_close_out(void *dev, void *out)
{
	for (int i = 0; i < MAXS; i++) if (sts[i].out == out) {
		free(sts[i].buf);
		memset(&sts[i], 0, sizeof sts[i]);
	}
	orig_close_out(dev, out);
}

static int gain_open(const hw_module_t *module, const char *name, hw_device_t **device)
{
	void *h = dlopen(ORIG, RTLD_NOW);
	if (!h) { LOG("dlopen %s: %s", ORIG, dlerror()); return -1; }
	hw_module_t *om = dlsym(h, "HMI");
	if (!om) { LOG("no HMI in %s", ORIG); return -1; }
	om->dso = h;
	int r = om->methods->open(om, name, device);
	if (r || !*device) return r;
	void **fp = (void **)*device;
	orig_open_out = (open_out_fn)fp[DEV_OPEN_OUT];
	orig_close_out = (close_out_fn)fp[DEV_CLOSE_OUT];
	fp[DEV_OPEN_OUT] = (void *)gain_open_out;
	fp[DEV_CLOSE_OUT] = (void *)gain_close_out;
	LOG("wrapping %s (%s)", ORIG, om->name);
	return 0;
}

static hw_module_methods_t methods = { gain_open };

__attribute__((visibility("default"))) hw_module_t HMI = {
	.tag = ('H' << 24) | ('W' << 16) | ('M' << 8) | 'T',
	.module_api_version = 1,	/* AUDIO_MODULE_API_VERSION_0_1 */
	.hal_api_version = 0,
	.id = "audio",
	.name = "A2DP gain wrapper (iPhone 4)",
	.author = "t4",
	.methods = &methods,
};
