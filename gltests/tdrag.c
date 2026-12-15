/* tdrag X0 Y0 X1 Y1 MS [HZ]: a finger drag on the T4 Multitouch evdev (screen pixels 640x960 -> device 0..5000 x 0..7500),
 * written straight to /dev/input/event0 at HZ reports a second (default 50, like the touch daemon), then lifted */
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int fd;
static void ev(int t, int c, int v) { struct input_event e; memset(&e, 0, sizeof e); e.type = t; e.code = c; e.value = v; write(fd, &e, sizeof e); }
int main(int argc, char **argv) {
	if (argc < 6) { fprintf(stderr, "tdrag X0 Y0 X1 Y1 MS [HZ]\n"); return 1; }
	int x0 = atoi(argv[1]), y0 = atoi(argv[2]), x1 = atoi(argv[3]), y1 = atoi(argv[4]), ms = atoi(argv[5]), hz = argc > 6 ? atoi(argv[6]) : 50;
	fd = open("/dev/input/event0", O_WRONLY);
	if (fd < 0) { perror("event0"); return 1; }
	int n = ms * hz / 1000; if (n < 2) n = 2;
	for (int i = 0; i <= n; i++) {
		int x = x0 + (x1 - x0) * i / n, y = y0 + (y1 - y0) * i / n;
		ev(EV_ABS, ABS_MT_TRACKING_ID, 1);
		ev(EV_ABS, ABS_MT_POSITION_X, x * 5000 / 640);
		ev(EV_ABS, ABS_MT_POSITION_Y, y * 7500 / 960);
		ev(EV_ABS, ABS_MT_TOUCH_MAJOR, 40); ev(EV_ABS, ABS_MT_WIDTH_MAJOR, 40);
		ev(EV_SYN, SYN_MT_REPORT, 0);
		if (i == 0) { ev(EV_KEY, BTN_TOUCH, 1); ev(EV_KEY, BTN_TOOL_FINGER, 1); }
		ev(EV_SYN, SYN_REPORT, 0);
		usleep(1000000 / hz);
	}
	ev(EV_SYN, SYN_MT_REPORT, 0); ev(EV_KEY, BTN_TOUCH, 0); ev(EV_KEY, BTN_TOOL_FINGER, 0); ev(EV_SYN, SYN_REPORT, 0);
	return 0;
}
