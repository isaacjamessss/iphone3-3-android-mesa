/* t4-nlscan - minimal nl80211 scanner without libnl (iPhone 4 brcmfmac bring-up test).
 *
 *   t4-nlscan [ifname]        (default wlan0; interface must be up: ifconfig wlan0 up)
 *
 * Triggers an active scan (wildcard SSID), waits for NEW_SCAN_RESULTS / SCAN_ABORTED on the
 * nl80211 "scan" multicast group (timeout 20 s), then dumps the BSS list:
 *   bssid  freq  signal(dBm)  ssid
 * Exit 0 = scan completed (even with 0 BSSes), 1 = error, 2 = scan aborted, 3 = timeout.
 *
 * Build: zig cc -target arm-linux-musleabi -mcpu=cortex_a8 -O2 -static -s -o t4-nlscan t4-nlscan.c
 */
#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>

#define BUFSZ 65536
static unsigned char buf[BUFSZ];
static int fam_id, scan_grp = -1;
static uint32_t seq = 1;

static struct nlattr *put_attr(struct nlmsghdr *n, int type, const void *data, int len)
{
	struct nlattr *a = (struct nlattr *)((char *)n + NLMSG_ALIGN(n->nlmsg_len));

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	if (len)
		memcpy((char *)a + NLA_HDRLEN, data, len);
	n->nlmsg_len = NLMSG_ALIGN(n->nlmsg_len) + NLA_ALIGN(a->nla_len);
	return a;
}

static struct nlmsghdr *new_msg(void *p, int type, int flags, int cmd)
{
	struct nlmsghdr *n = p;
	struct genlmsghdr *g;

	memset(p, 0, 4096);
	n->nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
	n->nlmsg_type = type;
	n->nlmsg_flags = NLM_F_REQUEST | flags;
	n->nlmsg_seq = seq++;
	g = NLMSG_DATA(n);
	g->cmd = cmd;
	g->version = 1;
	return n;
}

#define for_attrs(a, start, len) \
	for (a = (struct nlattr *)(start); (char *)a + NLA_HDRLEN <= (char *)(start) + (len) && \
	     a->nla_len >= NLA_HDRLEN && (char *)a + a->nla_len <= (char *)(start) + (len); \
	     a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len)))
#define ADATA(a) ((void *)((char *)(a) + NLA_HDRLEN))
#define ALEN(a) ((a)->nla_len - NLA_HDRLEN)

static int send_msg(int fd, struct nlmsghdr *n)
{
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };

	return sendto(fd, n, n->nlmsg_len, 0, (struct sockaddr *)&sa, sizeof(sa)) < 0 ? -1 : 0;
}

/* resolve nl80211 family id + "scan" multicast group */
static int resolve(int fd)
{
	unsigned char m[4096];
	struct nlmsghdr *n = new_msg(m, GENL_ID_CTRL, 0, CTRL_CMD_GETFAMILY), *r;
	struct nlattr *a, *g, *ga;
	int len;

	put_attr(n, CTRL_ATTR_FAMILY_NAME, "nl80211", 8);
	if (send_msg(fd, n))
		return -1;
	len = recv(fd, buf, BUFSZ, 0);
	if (len <= 0)
		return -1;
	r = (struct nlmsghdr *)buf;
	if (r->nlmsg_type == NLMSG_ERROR)
		return -1;
	for_attrs(a, (char *)NLMSG_DATA(r) + GENL_HDRLEN, r->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN)) {
		if (a->nla_type == CTRL_ATTR_FAMILY_ID)
			fam_id = *(uint16_t *)ADATA(a);
		if ((a->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_MCAST_GROUPS) {
			for_attrs(g, ADATA(a), ALEN(a)) {
				int id = -1;
				const char *name = NULL;

				for_attrs(ga, ADATA(g), ALEN(g)) {
					if (ga->nla_type == CTRL_ATTR_MCAST_GRP_ID)
						id = *(uint32_t *)ADATA(ga);
					if (ga->nla_type == CTRL_ATTR_MCAST_GRP_NAME)
						name = ADATA(ga);
				}
				if (name && !strcmp(name, "scan"))
					scan_grp = id;
			}
		}
	}
	return fam_id && scan_grp >= 0 ? 0 : -1;
}

static int wait_ack(int fd)
{
	for (;;) {
		int len = recv(fd, buf, BUFSZ, 0);
		struct nlmsghdr *r = (struct nlmsghdr *)buf;

		if (len <= 0)
			return -1;
		for (; NLMSG_OK(r, len); r = NLMSG_NEXT(r, len))
			if (r->nlmsg_type == NLMSG_ERROR)
				return ((struct nlmsgerr *)NLMSG_DATA(r))->error;
	}
}

static void print_bss(struct nlattr *bss, int len)
{
	struct nlattr *a;
	const unsigned char *bssid = NULL, *ies = NULL;
	int ieslen = 0;
	uint32_t freq = 0;
	int32_t sig = 0;
	char ssid[33] = "";

	for_attrs(a, bss, len) {
		switch (a->nla_type) {
		case NL80211_BSS_BSSID: bssid = ADATA(a); break;
		case NL80211_BSS_FREQUENCY: freq = *(uint32_t *)ADATA(a); break;
		case NL80211_BSS_SIGNAL_MBM: sig = *(int32_t *)ADATA(a); break;
		case NL80211_BSS_INFORMATION_ELEMENTS: ies = ADATA(a); ieslen = ALEN(a); break;
		}
	}
	for (int i = 0; ies && i + 2 <= ieslen; i += 2 + ies[i + 1]) {
		if (ies[i] == 0 && i + 2 + ies[i + 1] <= ieslen) {
			int l = ies[i + 1] > 32 ? 32 : ies[i + 1];

			memcpy(ssid, ies + i + 2, l);
			ssid[l] = 0;
			for (int k = 0; k < l; k++)
				if (ssid[k] < 32 || ssid[k] > 126)
					ssid[k] = '?';
			break;
		}
	}
	if (bssid)
		printf("%02x:%02x:%02x:%02x:%02x:%02x  %4u  %4d  %s\n", bssid[0], bssid[1], bssid[2],
		       bssid[3], bssid[4], bssid[5], freq, sig / 100, ssid);
}

int main(int argc, char **argv)
{
	const char *ifn = argc > 1 ? argv[1] : "wlan0";
	unsigned int ifi = if_nametoindex(ifn);
	unsigned char m[4096];
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
	struct nlmsghdr *n;
	int fd, ev, err = -EIO, nbss = 0, done = 0;
	time_t t0;

	if (!ifi) {
		fprintf(stderr, "no interface %s\n", ifn);
		return 1;
	}
	fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	ev = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	if (fd < 0 || ev < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) ||
	    bind(ev, (struct sockaddr *)&sa, sizeof(sa))) {
		perror("netlink");
		return 1;
	}
	if (resolve(fd)) {
		fprintf(stderr, "nl80211 not found (cfg80211 loaded?)\n");
		return 1;
	}
	if (setsockopt(ev, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &scan_grp, sizeof(scan_grp))) {
		perror("join scan group");
		return 1;
	}

	n = new_msg(m, fam_id, NLM_F_ACK, NL80211_CMD_TRIGGER_SCAN);
	put_attr(n, NL80211_ATTR_IFINDEX, &ifi, 4);
	{	/* nested SCAN_SSIDS { 1: "" } = active wildcard scan */
		struct nlattr *nest = put_attr(n, NL80211_ATTR_SCAN_SSIDS | NLA_F_NESTED, NULL, 0);

		put_attr(n, 1, NULL, 0);
		nest->nla_len = (char *)n + n->nlmsg_len - (char *)nest;
	}
	if (send_msg(fd, n) || (err = wait_ack(fd))) {
		fprintf(stderr, "TRIGGER_SCAN failed: %s\n", strerror(-err));
		return 1;
	}
	fprintf(stderr, "scan triggered on %s, waiting...\n", ifn);

	for (t0 = time(NULL); !done && time(NULL) - t0 < 20;) {
		struct pollfd p = { .fd = ev, .events = POLLIN };
		int len;
		struct nlmsghdr *r;

		if (poll(&p, 1, 1000) <= 0)
			continue;
		len = recv(ev, buf, BUFSZ, 0);
		for (r = (struct nlmsghdr *)buf; len > 0 && NLMSG_OK(r, len); r = NLMSG_NEXT(r, len)) {
			struct genlmsghdr *g = NLMSG_DATA(r);

			if (g->cmd == NL80211_CMD_NEW_SCAN_RESULTS)
				done = 1;
			else if (g->cmd == NL80211_CMD_SCAN_ABORTED)
				done = 2;
		}
	}
	if (!done) {
		fprintf(stderr, "timeout: no scan result event in 20 s\n");
		return 3;
	}
	if (done == 2)
		fprintf(stderr, "scan ABORTED (dumping cached results anyway)\n");

	n = new_msg(m, fam_id, NLM_F_DUMP, NL80211_CMD_GET_SCAN);
	put_attr(n, NL80211_ATTR_IFINDEX, &ifi, 4);
	if (send_msg(fd, n))
		return 1;
	for (int fin = 0; !fin;) {
		int len = recv(fd, buf, BUFSZ, 0);
		struct nlmsghdr *r;

		if (len <= 0)
			break;
		for (r = (struct nlmsghdr *)buf; NLMSG_OK(r, len); r = NLMSG_NEXT(r, len)) {
			struct nlattr *a;

			if (r->nlmsg_type == NLMSG_DONE || r->nlmsg_type == NLMSG_ERROR) {
				fin = 1;
				break;
			}
			for_attrs(a, (char *)NLMSG_DATA(r) + GENL_HDRLEN,
				  r->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN))
				if (a->nla_type == NL80211_ATTR_BSS) {
					print_bss(ADATA(a), ALEN(a));
					nbss++;
				}
		}
	}
	fprintf(stderr, "%d BSS\n", nbss);
	return done == 2 ? 2 : 0;
}
