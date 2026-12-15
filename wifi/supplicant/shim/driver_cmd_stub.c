/* Replacement for BOARD_WPA_SUPPLICANT_PRIVATE_LIB (lib_driver_cmd_*): mainline brcmfmac has
 * no Android private ioctl (SIOCDEVPRIVATE+1), so "DRIVER <cmd>" from the KitKat framework is
 * answered here without touching the driver:
 *   MACADDR -> "Macaddr = xx:xx:xx:xx:xx:xx" (what WifiNative.getMacAddress() parses)
 *   anything else (SETSUSPENDMODE, RXFILTER-*, BTCOEX*, COUNTRY, SETBAND, ...) -> "OK"
 * Never reports errors, so the supplicant never emits CTRL-EVENT-DRIVER-STATE HANGED. */
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* leading fields of struct i802_bss in src/drivers/driver_nl80211.c (KK) */
struct i802_bss_prefix {
	void *drv;
	void *next;
	int ifindex;
};

int wpa_driver_nl80211_driver_cmd(void *priv, char *cmd, char *buf, size_t buf_len)
{
	struct i802_bss_prefix *bss = priv;

	if (strcasecmp(cmd, "MACADDR") == 0) {
		struct ifreq ifr;
		unsigned char *a;
		int s, ret;

		memset(&ifr, 0, sizeof(ifr));
		if (!if_indextoname(bss->ifindex, ifr.ifr_name))
			return -1;
		s = socket(AF_INET, SOCK_DGRAM, 0);
		if (s < 0)
			return -1;
		ret = ioctl(s, SIOCGIFHWADDR, &ifr);
		close(s);
		if (ret < 0)
			return -1;
		a = (unsigned char *) ifr.ifr_hwaddr.sa_data;
		ret = snprintf(buf, buf_len, "Macaddr = %02x:%02x:%02x:%02x:%02x:%02x\n",
			       a[0], a[1], a[2], a[3], a[4], a[5]);
		return (ret < 0 || (size_t) ret >= buf_len) ? -1 : ret;
	}
	return 0; /* -> "OK" */
}

/* ctrl_iface.c's Android "DRIVER COUNTRY" path calls p2p_set_country() unconditionally
 * (AOSP always builds with CONFIG_P2P). This build has no P2P, so global->p2p is always
 * NULL and this is never reached; the stub only satisfies the linker. */
void p2p_set_country(void *p2p, const char *country)
{
	(void) p2p;
	(void) country;
}
