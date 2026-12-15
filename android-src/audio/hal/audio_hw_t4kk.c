/* audio.primary.samsungs5l8930.so - Android 4.4 KitKat audio HAL (audio_hw_device API 2.0) for the
 * iPhone 4 (n92) on the mainline 7.3 kernel.
 *
 * Output only: 44.1 kHz, S16LE, stereo. Two back ends (property persist.t4.audio.backend):
 *   "dev"  (default) write() to /dev/t4audio (snd-t4audio.ko misc device; same path as the ICS HAL
 *          that plays music on the iDroid kernel),
 *   "alsa" tinyalsa (the phone's own /system/lib/libtinyalsa.so, dlopen'ed) on ALSA card "t4audio".
 * Volume: AudioFlinger software mixer. Routing: speaker/headphones are switched by the root helper
 * t4-audio-ctl (FIFO /dev/t4-audio-ctl, "spk"/"hp"); with persist.t4.audio.autoroute=1 this HAL
 * forwards AudioFlinger "routing=" changes there (off by default: there is no jack detection yet,
 * so Android would always say "speaker" and undo a manual headphone choice).
 *
 * ABI: struct layouts = AOSP android-4.4 hardware/libhardware/include/hardware/audio.h, checked
 * against the phone's KitKat libaudioflinger.so (device version must be exactly 0x0200; dev+68
 * init_check, +76/+80 set/get_master_volume, +128/+132 set/get_master_mute). Optional KK stream ops
 * (set_callback/pause/resume/drain/flush/get_presentation_position) are left NULL.
 * Build: build.sh (NDK r23c, API 19).
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <android/log.h>
#include <hardware/hardware.h>

#define TAG "t4audio_hal"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)

/* ---- AOSP 4.4 audio.h subset (C layout) ---- */
typedef uint32_t audio_devices_t;
typedef uint32_t audio_channel_mask_t;
typedef int audio_format_t;          /* enum */
typedef int audio_io_handle_t;
typedef int audio_mode_t;            /* enum */
typedef int audio_output_flags_t;    /* enum */
typedef void *effect_handle_t;

struct audio_config {
    uint32_t sample_rate;
    audio_channel_mask_t channel_mask;
    audio_format_t format;
    /* KK: audio_offload_info_t offload_info follows; never touched here */
};

struct audio_stream {
    uint32_t (*get_sample_rate)(const struct audio_stream *);
    int (*set_sample_rate)(struct audio_stream *, uint32_t);
    size_t (*get_buffer_size)(const struct audio_stream *);
    audio_channel_mask_t (*get_channels)(const struct audio_stream *);
    audio_format_t (*get_format)(const struct audio_stream *);
    int (*set_format)(struct audio_stream *, audio_format_t);
    int (*standby)(struct audio_stream *);
    int (*dump)(const struct audio_stream *, int);
    audio_devices_t (*get_device)(const struct audio_stream *);
    int (*set_device)(struct audio_stream *, audio_devices_t);
    int (*set_parameters)(struct audio_stream *, const char *);
    char *(*get_parameters)(const struct audio_stream *, const char *);
    int (*add_audio_effect)(const struct audio_stream *, effect_handle_t);
    int (*remove_audio_effect)(const struct audio_stream *, effect_handle_t);
};

struct audio_stream_out {
    struct audio_stream common;
    uint32_t (*get_latency)(const struct audio_stream_out *);
    int (*set_volume)(struct audio_stream_out *, float, float);
    ssize_t (*write)(struct audio_stream_out *, const void *, size_t);
    int (*get_render_position)(const struct audio_stream_out *, uint32_t *);
    int (*get_next_write_timestamp)(const struct audio_stream_out *, int64_t *);
    void *set_callback, *pause, *resume, *drain, *flush;   /* KK offload ops: NULL */
    int (*get_presentation_position)(const struct audio_stream_out *, uint64_t *, struct timespec *);
};

struct audio_stream_in;

struct audio_hw_device {
    struct hw_device_t common;
    uint32_t (*get_supported_devices)(const struct audio_hw_device *);
    int (*init_check)(const struct audio_hw_device *);
    int (*set_voice_volume)(struct audio_hw_device *, float);
    int (*set_master_volume)(struct audio_hw_device *, float);
    int (*get_master_volume)(struct audio_hw_device *, float *);
    int (*set_mode)(struct audio_hw_device *, audio_mode_t);
    int (*set_mic_mute)(struct audio_hw_device *, bool);
    int (*get_mic_mute)(const struct audio_hw_device *, bool *);
    int (*set_parameters)(struct audio_hw_device *, const char *);
    char *(*get_parameters)(const struct audio_hw_device *, const char *);
    size_t (*get_input_buffer_size)(const struct audio_hw_device *, const struct audio_config *);
    int (*open_output_stream)(struct audio_hw_device *, audio_io_handle_t, audio_devices_t,
                              audio_output_flags_t, struct audio_config *, struct audio_stream_out **);
    void (*close_output_stream)(struct audio_hw_device *, struct audio_stream_out *);
    int (*open_input_stream)(struct audio_hw_device *, audio_io_handle_t, audio_devices_t,
                             struct audio_config *, struct audio_stream_in **);
    void (*close_input_stream)(struct audio_hw_device *, struct audio_stream_in *);
    int (*dump)(const struct audio_hw_device *, int);
    int (*set_master_mute)(struct audio_hw_device *, bool);
    int (*get_master_mute)(struct audio_hw_device *, bool *);
};

#include <stddef.h>
/* offsets verified in the phone's KK libaudioflinger.so (loadHwModule_l) */
_Static_assert(offsetof(struct audio_hw_device, init_check) == 68, "init_check");
_Static_assert(offsetof(struct audio_hw_device, set_master_volume) == 76, "set_master_volume");
_Static_assert(offsetof(struct audio_hw_device, get_master_volume) == 80, "get_master_volume");
_Static_assert(offsetof(struct audio_hw_device, set_master_mute) == 128, "set_master_mute");
_Static_assert(offsetof(struct audio_hw_device, get_master_mute) == 132, "get_master_mute");
_Static_assert(offsetof(struct audio_stream_out, write) == 64, "write");

#define AUDIO_DEVICE_API_VERSION_2_0  HARDWARE_DEVICE_API_VERSION(2, 0)   /* 0x0200 */
#define AUDIO_MODULE_API_VERSION_0_1  HARDWARE_MODULE_API_VERSION(0, 1)
#define AUDIO_FORMAT_PCM_16_BIT       0x1
#define AUDIO_CHANNEL_OUT_STEREO      0x3
#define AUDIO_DEVICE_OUT_SPEAKER      0x2
#define AUDIO_DEVICE_OUT_WIRED_HEADSET   0x4
#define AUDIO_DEVICE_OUT_WIRED_HEADPHONE 0x8
#define AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD 0x10

#define RATE        44100
#define FRAME_BYTES 4
#define BUF_FRAMES  1024            /* 23 ms per AudioFlinger write (same as the ICS HAL) */

/* ---- tinyalsa (KK libtinyalsa.so), resolved at run time ---- */
struct pcm;
struct pcm_config {
    unsigned int channels, rate, period_size, period_count;
    int format;                     /* PCM_FORMAT_S16_LE = 0 */
    unsigned int start_threshold, stop_threshold, silence_threshold;
    int avail_min;
};
static struct {
    void *h;
    struct pcm *(*open)(unsigned int, unsigned int, unsigned int, struct pcm_config *);
    int (*is_ready)(struct pcm *);
    const char *(*get_error)(struct pcm *);
    int (*write)(struct pcm *, const void *, unsigned int);
    int (*close)(struct pcm *);
} ta;

static int tinyalsa_load(void)
{
    if (ta.h)
        return 0;
    ta.h = dlopen("libtinyalsa.so", RTLD_NOW);
    if (!ta.h) {
        LOGW("dlopen libtinyalsa.so: %s", dlerror());
        return -1;
    }
    ta.open = dlsym(ta.h, "pcm_open");
    ta.is_ready = dlsym(ta.h, "pcm_is_ready");
    ta.get_error = dlsym(ta.h, "pcm_get_error");
    ta.write = dlsym(ta.h, "pcm_write");
    ta.close = dlsym(ta.h, "pcm_close");
    if (!ta.open || !ta.is_ready || !ta.get_error || !ta.write || !ta.close) {
        LOGW("libtinyalsa.so: missing symbols");
        dlclose(ta.h);
        memset(&ta, 0, sizeof(ta));
        return -1;
    }
    return 0;
}

/* card number of ALSA id "t4audio" from /proc/asound/cards (" 0 [t4audio        ]: ..."), else 0 */
static int find_card(void)
{
    char line[160], prop[PROP_VALUE_MAX] = "";
    FILE *f;
    int card = -1;

    if (__system_property_get("persist.t4.audio.card", prop) > 0)
        return atoi(prop);
    f = fopen("/proc/asound/cards", "r");
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        int n;
        char id[32];
        if (sscanf(line, " %d [%31[^] ]", &n, id) == 2 && !strcmp(id, "t4audio")) {
            card = n;
            break;
        }
    }
    fclose(f);
    return card < 0 ? 0 : card;
}

static int prop_int(const char *name, int def)
{
    char v[PROP_VALUE_MAX] = "";
    return __system_property_get(name, v) > 0 ? atoi(v) : def;
}

/* ---- output stream ---- */
struct t4_out {
    struct audio_stream_out s;
    pthread_mutex_t lock;
    int alsa;                       /* back end chosen at open */
    int fd;                         /* dev back end */
    struct pcm *pcm;                /* alsa back end */
    int period_size, period_count;
    audio_devices_t device;
    uint64_t frames;
    int errors;
};

static void route_notify(audio_devices_t d)
{
    const char *r = (d & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) ? "hp\n" : "spk\n";
    int fd;

    if (!prop_int("persist.t4.audio.autoroute", 0))
        return;
    fd = open("/dev/t4-audio-ctl", O_WRONLY | O_NONBLOCK);   /* FIFO read by root t4-audio-ctl.sh */
    if (fd < 0) {
        LOGW("route %s: /dev/t4-audio-ctl: %s", r, strerror(errno));
        return;
    }
    if (write(fd, r, strlen(r)) < 0)
        LOGW("route write: %s", strerror(errno));
    close(fd);
    LOGI("route -> %s", r);
}

static int out_start(struct t4_out *o)
{
    if (!o->alsa) {
        if (o->fd < 0) {
            o->fd = open("/dev/t4audio", O_WRONLY);
            if (o->fd < 0 && o->errors++ < 5)
                LOGW("open /dev/t4audio: %s", strerror(errno));
        }
        return o->fd < 0 ? -1 : 0;
    }
    if (!o->pcm) {
        struct pcm_config c;
        int card = find_card();

        memset(&c, 0, sizeof(c));
        c.channels = 2;
        c.rate = RATE;
        c.period_size = o->period_size;
        c.period_count = o->period_count;
        c.format = 0;               /* PCM_FORMAT_S16_LE */
        o->pcm = ta.open(card, 0, 0 /* PCM_OUT */, &c);
        if (!o->pcm || !ta.is_ready(o->pcm)) {
            if (o->errors++ < 5)
                LOGW("pcm_open card %d: %s", card, o->pcm ? ta.get_error(o->pcm) : "NULL");
            if (o->pcm)
                ta.close(o->pcm);
            o->pcm = NULL;
            return -1;
        }
        LOGI("pcm_open card %d: %d x %d frames", card, o->period_count, o->period_size);
    }
    return 0;
}

static void out_stop(struct t4_out *o)
{
    if (o->fd >= 0) {
        close(o->fd);               /* kernel plays the queued tail, then idles */
        o->fd = -1;
    }
    if (o->pcm) {
        ta.close(o->pcm);
        o->pcm = NULL;
    }
}

static uint32_t s_rate(const struct audio_stream *s) { return RATE; }
static int s_set_rate(struct audio_stream *s, uint32_t r) { return r == RATE ? 0 : -EINVAL; }
static size_t s_bufsize(const struct audio_stream *s) { return BUF_FRAMES * FRAME_BYTES; }
static audio_channel_mask_t s_channels(const struct audio_stream *s) { return AUDIO_CHANNEL_OUT_STEREO; }
static audio_format_t s_format(const struct audio_stream *s) { return AUDIO_FORMAT_PCM_16_BIT; }
static int s_set_format(struct audio_stream *s, audio_format_t f) { return f == AUDIO_FORMAT_PCM_16_BIT ? 0 : -EINVAL; }
static int s_standby(struct audio_stream *s)
{
    struct t4_out *o = (struct t4_out *)s;
    pthread_mutex_lock(&o->lock);
    out_stop(o);
    pthread_mutex_unlock(&o->lock);
    return 0;
}
static int s_dump(const struct audio_stream *s, int fd) { return 0; }
static audio_devices_t s_device(const struct audio_stream *s) { return ((const struct t4_out *)s)->device; }
static int s_set_device(struct audio_stream *s, audio_devices_t d) { ((struct t4_out *)s)->device = d; return 0; }
static int s_set_params(struct audio_stream *s, const char *kv)
{
    struct t4_out *o = (struct t4_out *)s;
    const char *p = kv ? strstr(kv, "routing=") : NULL;

    if (p) {
        audio_devices_t d = (audio_devices_t)strtoul(p + 8, NULL, 10);
        if (d && d != o->device) {
            o->device = d;
            route_notify(d);
        }
    }
    return 0;
}
static char *s_get_params(const struct audio_stream *s, const char *k) { return strdup(""); }
static int s_effect(const struct audio_stream *s, effect_handle_t e) { return 0; }

static uint32_t o_latency(const struct audio_stream_out *s)
{
    const struct t4_out *o = (const struct t4_out *)s;
    if (o->alsa)
        return (uint32_t)((uint64_t)o->period_size * o->period_count * 1000 / RATE);
    return 50;                      /* dev: reported low like the ICS HAL (AudioTrack min-buffer sizing) */
}
static int o_set_volume(struct audio_stream_out *s, float l, float r) { return -ENOSYS; }   /* SW volume */

static void sleep_bytes(size_t bytes)
{
    usleep((useconds_t)((uint64_t)bytes / FRAME_BYTES * 1000000 / RATE));
}

static ssize_t o_write(struct audio_stream_out *s, const void *buf, size_t bytes)
{
    struct t4_out *o = (struct t4_out *)s;
    size_t done = 0;

    pthread_mutex_lock(&o->lock);
    if (out_start(o) < 0) {
        pthread_mutex_unlock(&o->lock);
        sleep_bytes(bytes);         /* keep AudioFlinger's clock running */
        return bytes;
    }
    if (o->alsa) {
        if (ta.write(o->pcm, buf, bytes) != 0) {
            if (o->errors++ < 20)
                LOGW("pcm_write: %s", ta.get_error(o->pcm));
            out_stop(o);            /* reopen on the next write */
            pthread_mutex_unlock(&o->lock);
            sleep_bytes(bytes);
            return bytes;
        }
    } else {
        while (done < bytes) {
            ssize_t n = write(o->fd, (const char *)buf + done, bytes - done);
            if (n <= 0) {
                if (o->errors++ < 20)
                    LOGW("write /dev/t4audio: %s", n < 0 ? strerror(errno) : "0");
                out_stop(o);
                pthread_mutex_unlock(&o->lock);
                sleep_bytes(bytes - done);
                return bytes;
            }
            done += n;
        }
    }
    o->frames += bytes / FRAME_BYTES;
    pthread_mutex_unlock(&o->lock);
    return bytes;
}
static int o_render_pos(const struct audio_stream_out *s, uint32_t *f) { return -EINVAL; }

/* ---- device ---- */
static uint32_t d_devices(const struct audio_hw_device *d)
{
    return AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE;
}
static int d_init_check(const struct audio_hw_device *d) { return 0; }
static int d_voice_vol(struct audio_hw_device *d, float v) { return 0; }
static int d_set_master_vol(struct audio_hw_device *d, float v) { return -ENOSYS; }
static int d_get_master_vol(struct audio_hw_device *d, float *v) { return -ENOSYS; }
static int d_set_mode(struct audio_hw_device *d, audio_mode_t m) { return 0; }
static int d_set_mic_mute(struct audio_hw_device *d, bool m) { return 0; }
static int d_get_mic_mute(const struct audio_hw_device *d, bool *m) { *m = false; return 0; }
static int d_set_params(struct audio_hw_device *d, const char *kv) { return 0; }
static char *d_get_params(const struct audio_hw_device *d, const char *k) { return strdup(""); }
static size_t d_in_bufsize(const struct audio_hw_device *d, const struct audio_config *c) { return 0; }

static int d_open_out(struct audio_hw_device *d, audio_io_handle_t h, audio_devices_t devices,
                      audio_output_flags_t flags, struct audio_config *config, struct audio_stream_out **out)
{
    struct t4_out *o;
    char be[PROP_VALUE_MAX] = "dev";

    if (flags & AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD)
        return -EINVAL;
    o = calloc(1, sizeof(*o));
    if (!o)
        return -ENOMEM;
    pthread_mutex_init(&o->lock, NULL);
    o->s.common.get_sample_rate = s_rate;   o->s.common.set_sample_rate = s_set_rate;
    o->s.common.get_buffer_size = s_bufsize; o->s.common.get_channels = s_channels;
    o->s.common.get_format = s_format;      o->s.common.set_format = s_set_format;
    o->s.common.standby = s_standby;        o->s.common.dump = s_dump;
    o->s.common.get_device = s_device;      o->s.common.set_device = s_set_device;
    o->s.common.set_parameters = s_set_params; o->s.common.get_parameters = s_get_params;
    o->s.common.add_audio_effect = s_effect; o->s.common.remove_audio_effect = s_effect;
    o->s.get_latency = o_latency;           o->s.set_volume = o_set_volume;
    o->s.write = o_write;                   o->s.get_render_position = o_render_pos;
    o->fd = -1;
    o->device = devices;
    __system_property_get("persist.t4.audio.backend", be);
    o->alsa = !strcmp(be, "alsa") && tinyalsa_load() == 0;
    o->period_size = prop_int("persist.t4.audio.period", 1024);
    o->period_count = prop_int("persist.t4.audio.periods", 4);
    if (o->period_size < 256 || o->period_size > 8192)
        o->period_size = 1024;
    if (o->period_count < 2 || o->period_count > 16)
        o->period_count = 4;
    config->sample_rate = RATE;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;
    *out = &o->s;
    LOGI("output stream opened: devices 0x%x flags 0x%x backend %s", devices, flags, o->alsa ? "alsa" : "/dev/t4audio");
    return 0;
}
static void d_close_out(struct audio_hw_device *d, struct audio_stream_out *s)
{
    struct t4_out *o = (struct t4_out *)s;
    s_standby(&s->common);
    pthread_mutex_destroy(&o->lock);
    free(o);
}
static int d_open_in(struct audio_hw_device *d, audio_io_handle_t h, audio_devices_t dev,
                     struct audio_config *c, struct audio_stream_in **in) { return -ENOSYS; }
static void d_close_in(struct audio_hw_device *d, struct audio_stream_in *in) { }
static int d_dump(const struct audio_hw_device *d, int fd) { return 0; }
static int d_close(struct hw_device_t *d) { free(d); return 0; }

static int hal_open(const struct hw_module_t *m, const char *name, struct hw_device_t **dev)
{
    struct audio_hw_device *d;

    if (strcmp(name, "audio_hw_if"))
        return -EINVAL;
    d = calloc(1, sizeof(*d));
    if (!d)
        return -ENOMEM;
    d->common.tag = HARDWARE_DEVICE_TAG;
    d->common.version = AUDIO_DEVICE_API_VERSION_2_0;
    d->common.module = (struct hw_module_t *)m;
    d->common.close = d_close;
    d->get_supported_devices = d_devices;  d->init_check = d_init_check;
    d->set_voice_volume = d_voice_vol;
    d->set_master_volume = d_set_master_vol; d->get_master_volume = d_get_master_vol;
    d->set_mode = d_set_mode;
    d->set_mic_mute = d_set_mic_mute;      d->get_mic_mute = d_get_mic_mute;
    d->set_parameters = d_set_params;      d->get_parameters = d_get_params;
    d->get_input_buffer_size = d_in_bufsize;
    d->open_output_stream = d_open_out;    d->close_output_stream = d_close_out;
    d->open_input_stream = d_open_in;      d->close_input_stream = d_close_in;
    d->dump = d_dump;
    /* set/get_master_mute left NULL: AudioFlinger then mutes in software */
    *dev = &d->common;
    LOGI("iPhone 4 audio HAL (API 2.0) opened");
    return 0;
}

static struct hw_module_methods_t hal_methods = { .open = hal_open };

struct audio_module { struct hw_module_t common; };

__attribute__((visibility("default")))
struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = "audio",
        .name = "iPhone 4 CS42L61 audio HAL (KitKat)",
        .author = "iphone-4-android",
        .methods = &hal_methods,
    },
};
