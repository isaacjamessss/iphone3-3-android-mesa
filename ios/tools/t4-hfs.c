// SPDX-License-Identifier: GPL-2.0-only
/*
 * t4-hfs: shrink the iPhone 4's encrypted Data volume from the running iOS 6,
 * so that an unencrypted "Linux" LwVM partition can take the freed chunks.
 * iPhone 4 port of the 4S/iPad mini cascadia-hfs (SlateOS
 * devices/a5/tools/nand-volume/ios/hfs-resize.c).  Differences:
 *  - reads use the device's own sector size (8 KiB here; the 4S tool's 4 KiB
 *    reads fail with EINVAL);
 *  - sizes come from the volume's block size (8 KiB here), never a constant:
 *    cascadia-hfs `resize N` meant N x 4096 bytes, which here would be HALF;
 *  - the target is given in MiB, rounded down to whole 8 MiB LwVM chunks, and
 *    must leave the used space plus a margin.
 *
 *   t4-hfs info                 Data's HFS header + statfs, key=value
 *   t4-hfs plan MIB             what `resize MIB` would do; nothing written
 *   t4-hfs resize MIB --yes     HFSIOC_RESIZE_VOLUME on /private/var (stays mounted)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <time.h>
#include <unistd.h>

int fsctl(const char *path, unsigned long request, void *data, unsigned int options);

#define HFSIOC_RESIZE_VOLUME	0x80086802UL	/* _IOW('h', 2, u_int64_t) */
#define DKIOCGETBLOCKSIZE	0x40046418UL	/* _IOR('d', 24, uint32_t) */
static const char *DATA_DEV = "/dev/rdisk0s1s2";
static const char *DATA_MNT = "/private/var";
#define CHUNK			(8ull << 20)	/* LwVM chunk on the 8 GB iPhone 4 */
static uint64_t MIN_BYTES = 2ull << 30;	/* Data keeps at least 2 GiB */
static uint64_t MARGIN = 512ull << 20;		/* and 512 MiB more than it uses */

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

struct vol {
	uint32_t sector, bs, total, freeb, sig;
	uint64_t bytes, used;
};

static uint8_t buf[65536];

static const uint8_t *header_at(int fd, uint32_t sector, uint64_t off)
{
	uint64_t base = off / sector * sector;

	if (sector > sizeof(buf) || pread(fd, buf, sector, (off_t)base) != (ssize_t)sector)
		return NULL;
	return buf + (off - base);
}

static int read_vol(struct vol *v, int print)
{
	const uint8_t *h;
	int fd = open(DATA_DEV, O_RDONLY);

	memset(v, 0, sizeof(*v));
	if (fd < 0) {
		printf("error=open %s: %d\n", DATA_DEV, errno);
		return -1;
	}
	if (ioctl(fd, DKIOCGETBLOCKSIZE, &v->sector) || !v->sector)
		v->sector = 8192;
	h = header_at(fd, v->sector, 1024);
	if (!h) {
		printf("error=read: %d\n", errno);
		close(fd);
		return -1;
	}
	v->sig = be16(h);
	v->bs = be32(h + 40);
	v->total = be32(h + 44);
	v->freeb = be32(h + 48);
	v->bytes = (uint64_t)v->total * v->bs;
	v->used = (uint64_t)(v->total - v->freeb) * v->bs;
	if (print) {
		printf("device_sector=%u\nsignature=%c%c\nversion=%u\nblocksize=%u\ntotal=%u\nfree=%u\n"
		       "size_mib=%llu\nused_mib=%llu\n", v->sector, v->sig >> 8, v->sig & 0xff,
		       be16(h + 2), v->bs, v->total, v->freeb, (unsigned long long)(v->bytes >> 20),
		       (unsigned long long)(v->used >> 20));
		if (v->bs && v->total) {
			h = header_at(fd, v->sector, v->bytes - 1024);
			if (h)
				printf("alt_signature=%c%c\nalt_total=%u\n", be16(h) >> 8, be16(h) & 0xff,
				       be32(h + 44));
		}
	}
	close(fd);
	if ((v->sig != 0x482b && v->sig != 0x4858) || v->bs < 512 || !v->total) {
		printf("error=no HFS header on %s\n", DATA_DEV);
		return -1;
	}
	return 0;
}

static int info(void)
{
	struct statfs s;
	struct vol v;

	if (read_vol(&v, 1))
		return 1;
	if (!statfs(DATA_MNT, &s))
		printf("statfs_bsize=%u\nstatfs_blocks=%llu\nstatfs_free=%llu\n", (unsigned)s.f_bsize,
		       (unsigned long long)s.f_blocks, (unsigned long long)s.f_bfree);
	return 0;
}

/* target bytes for MIB, or 0 (refused, reason printed) */
static uint64_t plan(uint64_t mib, struct vol *v)
{
	uint64_t want = (mib << 20) / CHUNK * CHUNK;

	if (read_vol(v, 0))
		return 0;
	want = want / v->bs * v->bs;
	printf("current_mib=%llu\nused_mib=%llu\ntarget_mib=%llu\nfreed_mib=%llu\nfreed_chunks=%llu\n",
	       (unsigned long long)(v->bytes >> 20), (unsigned long long)(v->used >> 20),
	       (unsigned long long)(want >> 20),
	       (unsigned long long)(want < v->bytes ? (v->bytes - want) >> 20 : 0),
	       (unsigned long long)(want < v->bytes ? (v->bytes - want) / CHUNK : 0));
	if (want >= v->bytes) {
		printf("error=target is not smaller than the volume\n");
		return 0;
	}
	if (want < MIN_BYTES) {
		printf("error=target under %llu MiB\n", (unsigned long long)(MIN_BYTES >> 20));
		return 0;
	}
	if (want < v->used + MARGIN) {
		printf("error=target leaves under %llu MiB free (used %llu MiB)\n",
		       (unsigned long long)(MARGIN >> 20), (unsigned long long)(v->used >> 20));
		return 0;
	}
	return want;
}

int main(int argc, char **argv)
{
	struct vol v;
	uint64_t bytes;
	time_t t0;
	int r, e;

	if (argc > 1 && !strcmp(argv[1], "-s")) {	/* the System volume, mounted at / */
		DATA_DEV = "/dev/rdisk0s1s1";
		DATA_MNT = "/";
		MIN_BYTES = 512ull << 20;
		MARGIN = 64ull << 20;
		argc--;
		argv++;
	}
	if (argc == 2 && !strcmp(argv[1], "info"))
		return info();
	if (argc == 3 && !strcmp(argv[1], "plan"))
		return plan(strtoull(argv[2], NULL, 10), &v) ? 0 : 1;
	if (argc != 4 || strcmp(argv[1], "resize") || strcmp(argv[3], "--yes")) {
		printf("usage: t4-hfs [-s] info | plan MIB | resize MIB --yes   (-s: System at /)\n");
		return 2;
	}
	bytes = plan(strtoull(argv[2], NULL, 10), &v);
	if (!bytes)
		return 1;
	t0 = time(NULL);
	r = fsctl(DATA_MNT, HFSIOC_RESIZE_VOLUME, &bytes, 0);
	e = r ? errno : 0;
	printf("fsctl=%d\nerrno=%d\nseconds=%ld\n", r, e, (long)(time(NULL) - t0));
	info();
	return r ? 1 : 0;
}
