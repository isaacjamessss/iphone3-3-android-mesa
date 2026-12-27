#define _GNU_SOURCE
// libt4wpa.so (LD_PRELOAD for zygote): the SDK image's libhardware_legacy has stubbed wpa_ctrl_* (no Wi-Fi on the emulator).
// The wpa_supplicant control client: a datagram unix socket, commands answered on it, events arriving on an ATTACHed one.
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/system_properties.h>
#define DIR_ "/data/misc/wifi/sockets"
#define API __attribute__((visibility("default")))
struct wpa_ctrl { int s; struct sockaddr_un local; };
API struct wpa_ctrl *wpa_ctrl_open(const char *path)
{
	static int counter;
	struct sockaddr_un d = { .sun_family = AF_UNIX };
	struct wpa_ctrl *c = calloc(1, sizeof *c);
	if (!c) return NULL;
	c->s = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (c->s < 0) { free(c); return NULL; }
	c->local.sun_family = AF_UNIX;
	snprintf(c->local.sun_path, sizeof c->local.sun_path, DIR_ "/wpa_ctrl_%d-%d", (int)getpid(), __sync_add_and_fetch(&counter, 1));
	unlink(c->local.sun_path);
	if (bind(c->s, (struct sockaddr *)&c->local, sizeof c->local) < 0) goto fail;
	chmod(c->local.sun_path, 0660);
	chown(c->local.sun_path, -1, 1010 /* AID_WIFI: the supplicant must be able to answer */);
	if (!strncmp(path, "@android:", 9)) snprintf(d.sun_path, sizeof d.sun_path, "/dev/socket/%s", path + 9);
	else snprintf(d.sun_path, sizeof d.sun_path, "%s", path);
	if (connect(c->s, (struct sockaddr *)&d, sizeof d) < 0) goto fail;
	return c;
fail:;
	int e = errno;
	unlink(c->local.sun_path); close(c->s); free(c); errno = e;
	return NULL;
}
API void wpa_ctrl_close(struct wpa_ctrl *c)
{
	if (!c) return;
	unlink(c->local.sun_path); close(c->s); free(c);
}
API int wpa_ctrl_request(struct wpa_ctrl *c, const char *cmd, size_t n, char *reply, size_t *len, void (*cb)(char *, size_t))
{
	struct timespec t0, t;
	ssize_t r;
	// Android 5 scans with TYPE=ONLY and joins by itself; that auto-join never fires here. A plain SCAN lets the supplicant
	// join saved networks on its own, as on KitKat.
	char plain[256]; static const char only[] = " TYPE=ONLY";
	const char *o = n < sizeof plain && memmem(cmd, n, "SCAN", 4) ? memmem(cmd, n, only, sizeof only - 1) : NULL;
	if (o) {
		size_t h = o - cmd, k = sizeof only - 1;
		memcpy(plain, cmd, h); memcpy(plain + h, o + k, n - h - k); cmd = plain; n -= k;
	}
	for (int i = 0; send(c->s, cmd, n, MSG_DONTWAIT) < 0; i++) {
		if ((errno != EAGAIN && errno != EBUSY && errno != ENOBUFS) || i >= 50) return -1;
		usleep(100000);
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		struct pollfd p = { c->s, POLLIN, 0 };
		clock_gettime(CLOCK_MONOTONIC, &t);
		long left = 10000 - ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
		if (left <= 0) return -2;
		int k = poll(&p, 1, left);
		if (k < 0) { if (errno == EINTR) continue; return -1; }
		if (!k) return -2;
		r = recv(c->s, reply, *len, 0);
		if (r < 0) { if (errno == EINTR) continue; return -1; }
		// an event, not the answer
		if ((r > 0 && reply[0] == '<') || (r > 6 && !strncmp(reply, "IFNAME=", 7))) {
			if (cb) { if ((size_t)r == *len) r = *len - 1; reply[r] = 0; cb(reply, r); }
			continue;
		}
		*len = r;
		return 0;
	}
}
static int simple(struct wpa_ctrl *c, const char *cmd)
{
	char b[16]; size_t n = sizeof b;
	int r = wpa_ctrl_request(c, cmd, strlen(cmd), b, &n, NULL);
	return r < 0 ? r : (n == 3 && !memcmp(b, "OK\n", 3)) ? 0 : -1;
}
API int wpa_ctrl_attach(struct wpa_ctrl *c) { return simple(c, "ATTACH"); }
API int wpa_ctrl_detach(struct wpa_ctrl *c) { return simple(c, "DETACH"); }
API int wpa_ctrl_recv(struct wpa_ctrl *c, char *reply, size_t *len)
{
	ssize_t r = recv(c->s, reply, *len, 0);
	if (r < 0) return -1;
	*len = r;
	return 0;
}
API int wpa_ctrl_pending(struct wpa_ctrl *c) { struct pollfd p = { c->s, POLLIN, 0 }; int r = poll(&p, 1, 0); return r < 0 ? -1 : r > 0; }
API int wpa_ctrl_get_fd(struct wpa_ctrl *c) { return c->s; }
API void wpa_ctrl_cleanup(void)
{
	DIR *d = opendir(DIR_); struct dirent *e; char p[300];
	if (!d) return;
	while ((e = readdir(d))) if (!strncmp(e->d_name, "wpa_ctrl_", 9)) { snprintf(p, sizeof p, DIR_ "/%s", e->d_name); unlink(p); }
	closedir(d);
}

// ro.config.low_ram=true keeps system_server's memory policy, but isHighEndGfx() then takes the lock screen wallpaper, the coloured
// status bars and SystemUI's GPU rendering away. Only SystemUI (lock screen) reads it as false; apps stay on the cheap look. (persist.t4.lowgfx: 1 = off, 2 = SystemUI on the GPU too)
API int property_get(const char *key, char *value, const char *def)
{
	if (!strcmp(key, "ro.config.low_ram")) {
		char c[32] = "", o[PROP_VALUE_MAX] = "";
		int f = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
		if (f >= 0) { ssize_t r = read(f, c, sizeof c - 1); if (r < 0) c[0] = 0; close(f); }
		__system_property_get("persist.t4.lowgfx", o);
		static int calls;	// SystemUI's first read is ActivityThread choosing GPU or software drawing: leave that one cheap
		if (!strcmp(c, "com.android.systemui") && o[0] != '1' && (calls++ > 0 || o[0] == '2')) { strcpy(value, "false"); return 5; }
	}
	int n = __system_property_get(key, value);
	if (n > 0) return n;
	if (def) { n = strlen(def); if (n >= PROP_VALUE_MAX) n = PROP_VALUE_MAX - 1; memcpy(value, def, n); value[n] = 0; }
	return n;
}
