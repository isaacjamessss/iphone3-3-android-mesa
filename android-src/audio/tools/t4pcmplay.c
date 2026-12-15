/* t4pcmplay: play raw S16LE stereo 44.1 kHz through ALSA (card "t4audio") with the phone's own
 * /system/lib/libtinyalsa.so (dlopen; KitKat has no tinyplay). Tests the ALSA path of snd-t4audio.ko.
 * usage: t4pcmplay FILE.raw [card] [period_frames] [periods]      ("-" = 440 Hz tone, 5 s)
 * Build: build.sh (NDK r23c, API 19, PIE). */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct pcm;
struct pcm_config { unsigned int channels, rate, period_size, period_count; int format;
                    unsigned int start_threshold, stop_threshold, silence_threshold; int avail_min; };
int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s FILE.raw|- [card] [period] [periods]\n", argv[0]); return 2; }
    void *h = dlopen("libtinyalsa.so", RTLD_NOW);
    if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
    struct pcm *(*p_open)(unsigned, unsigned, unsigned, struct pcm_config *) = dlsym(h, "pcm_open");
    int (*p_ready)(struct pcm *) = dlsym(h, "pcm_is_ready");
    const char *(*p_err)(struct pcm *) = dlsym(h, "pcm_get_error");
    int (*p_write)(struct pcm *, const void *, unsigned) = dlsym(h, "pcm_write");
    int (*p_close)(struct pcm *) = dlsym(h, "pcm_close");
    if (!p_open || !p_ready || !p_err || !p_write || !p_close) { fprintf(stderr, "tinyalsa symbols missing\n"); return 1; }
    struct pcm_config c; memset(&c, 0, sizeof c);
    c.channels = 2; c.rate = 44100; c.format = 0;
    c.period_size = argc > 3 ? atoi(argv[3]) : 1024; c.period_count = argc > 4 ? atoi(argv[4]) : 4;
    unsigned card = argc > 2 ? atoi(argv[2]) : 0;
    struct pcm *p = p_open(card, 0, 0, &c);
    if (!p || !p_ready(p)) { fprintf(stderr, "pcm_open card %u: %s\n", card, p ? p_err(p) : "NULL"); return 1; }
    static int16_t buf[4096 * 2];
    long frames = 0; int errs = 0;
    if (!strcmp(argv[1], "-")) {
        double ph = 0, st = 2 * M_PI * 440 / 44100;
        for (int k = 0; k < 44100 * 5 / 4096; k++) {
            for (int i = 0; i < 4096; i++) { int16_t v = (int16_t)(sin(ph) * 10000); ph += st; buf[2 * i] = buf[2 * i + 1] = v; }
            if (p_write(p, buf, sizeof buf)) { errs++; fprintf(stderr, "pcm_write: %s\n", p_err(p)); }
            frames += 4096;
        }
    } else {
        FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) >= 4) {
            n &= ~3u;
            if (p_write(p, buf, n)) { errs++; fprintf(stderr, "pcm_write: %s\n", p_err(p)); }
            frames += n / 4;
        }
        fclose(f);
    }
    printf("t4pcmplay: %ld frames, %d write errors\n", frames, errs);
    p_close(p);
    return errs ? 1 : 0;
}
