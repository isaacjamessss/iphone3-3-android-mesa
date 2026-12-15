// SPDX-License-Identifier: GPL-2.0-only
/*
 * t4ftl -- block devices for the iPhone 4's Linux LwVM partitions (2026-12-06).
 *
 * The flash below is iOS 6's: H2FMI (h2fmi.c) -> VSVFL -> YAFTL -> LwVM.  The
 * VFL/YAFTL layers are the n72-linux clean-room core (t4ftl/, GPL-2.0, from
 * github.com/n72-linux/linux drivers/block/n72-nand) with the iOS 6 / A4
 * changes of nand/t4yaftl (the userspace tool this was proven with first).
 *
 * NAND AES is done here, not in h2fmi (apple_flash_aes = 0): user pages (meta
 * type 0x10) key 1 with IV = LFSR(logical page), every other page key 2 with
 * IV = LFSR(physical page); poly 0x80000061, LE words, one CBC chain per page.
 * Metadata whitening is h2fmi's.
 *
 *   echo attach > /sys/kernel/debug/t4nand/ftl    (after start + rescan)
 * gives /dev/t4sys (LwVM "LinuxSystem", read-only) and /dev/t4data ("Linux",
 * read-write only if t4ftl.writes=1 at attach).  iOS's own partitions are
 * never exposed.  Writes follow n72's crash-recovery rules (no FTL context is
 * ever written: iOS and this driver rebuild the map by scanning).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/blkdev.h>
#include <linux/bio.h>
#include <linux/kthread.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <crypto/aes.h>
#include <crypto/aes-cbc.h>
#include <linux/highmem.h>
#include "apple_flash.h"
#include "n72-yaftl-core.h"

#define PAGE_BYTES	8192
#define LWVM_HDR	4096
#define LWVM_CHUNKS	1024
#define MIN_WRITE_BLOCK	22	/* boot area 0-15, VFL contexts 18-21: never touched */

static bool writes;
module_param(writes, bool, 0644);
MODULE_PARM_DESC(writes, "allow writing /dev/t4data (read at attach)");

extern bool apple_flash_aes;	/* api.c */

/*
 * 2026-12-14 CPU savers (all default off; A/B on the phone):
 * hw_aes=1: the page a yaftl_read() wants (a user page: key 1, IV = LFSR(its
 *   logical page), both known before the read) is decrypted by CDMA AES on
 *   the DMA path instead of in software (~0.25 ms CPU per 8 KiB page).  If the
 *   metadata that comes back is not that user page, it is read again and done
 *   in software.  Reads only: writes always encrypt in software.
 * hw_aes_verify=1: also read it the old way and compare (counts + logs
 *   mismatches, always returns the software result).
 * gc_raw=1: garbage collection moves user pages without decrypting and
 *   re-encrypting them (key 1 + IV from the logical page: the ciphertext does
 *   not depend on where the page lies, so decrypt+encrypt is the identity).
 *   gc_raw=2: verify only: do both, compare, write the software result.
 */
static int hw_aes;
module_param(hw_aes, int, 0644);
MODULE_PARM_DESC(hw_aes, "decrypt user-page reads with CDMA AES (0 = software)");
static bool hw_aes_verify;
module_param(hw_aes_verify, bool, 0644);
MODULE_PARM_DESC(hw_aes_verify, "hw_aes: also decrypt in software and compare");
static int gc_raw;
module_param(gc_raw, int, 0644);
MODULE_PARM_DESC(gc_raw, "GC copies user pages as ciphertext: 0 off, 1 on, 2 verify only");

/*
 * 2026-12-14 writes (default off):
 * write_async=1: user pages (strict type 0x10, incl. GC moves) are programmed
 *   without waiting for tPROG: the next page goes to the other bus (VSVFL puts
 *   consecutive virtual pages on alternate CEs = alternate buses) while the
 *   first one programs.  Everything else (block TOC, index, context pages,
 *   erases) waits for all programs first ("drain"), and so does the end of
 *   every write bio (1) or only flushes/FUA (2, write-cache semantics).
 *   Why a power cut stays safe: see "write_async" in nand/DMA-2026-12-14.md.
 * lazy_rmw=1: a partial write to a page that is not cached does not read the
 *   page first; the missing 512-byte sectors are read in only if they are
 *   still missing when the page has to be written or read.
 */
static int write_async;
module_param(write_async, int, 0644);
MODULE_PARM_DESC(write_async, "pipelined user-page programs: 0 off, 1 drain per bio, 2 drain on flush/FUA");
static int lazy_rmw;
module_param(lazy_rmw, int, 0644);
MODULE_PARM_DESC(lazy_rmw, "partial writes: read the rest of the 8 KiB page only when still needed");

struct acc { unsigned long n; u64 ns; };
static struct {
	struct acc wbio, rbio, flush, rmw, fill, enc, dec, kw, kr, ker, drain, yw, ysync;
	u64 wbytes, sub_ns;	/* sub_ns: NAND time (kw+kr+ker) seen inside yaftl_write/sync */
	unsigned long full, part, w_user, w_gc, w_index, w_btoc, w_cxt, w_async, drain_fail;
} tst;
static int in_ftl;		/* inside yaftl_write/yaftl_sync: NAND time goes to sub_ns too */

static void acc_add(struct acc *a, ktime_t t0)
{
	u64 ns = ktime_to_ns(ktime_sub(ktime_get(), t0));

	a->n++;
	a->ns += ns;
}
static u32 acc_avg(const struct acc *a) { return a->n ? (u32)div64_u64(a->ns, (u64)a->n * 1000) : 0; }
static void acc_nand(struct acc *a, ktime_t t0)
{
	u64 before = a->ns;

	acc_add(a, t0);
	if (in_ftl)
		tst.sub_ns += a->ns - before;
}
static int async_inflight, wfailed;
static int in_knand;		/* inside k_write/k_erase (their time already goes to sub_ns) */

static struct apple_vfl *avfl;
static struct aes_key *tfm1, *tfm2;
static u8 *dbuf, *obuf;		/* kmalloc: DMA bounce buffers */
static struct vfl tvfl;
static struct yaftl ftl;
static DEFINE_MUTEX(ftl_lock);
static int attached, writes_on;
static unsigned long st_reads, st_writes, st_erases, st_err;
static unsigned long st_hw, st_hw_fallback, st_hw_verified, st_hw_mismatch;
static unsigned long st_gc_raw, st_gc_raw_verified, st_gc_raw_mismatch;
static u8 *vbuf;		/* kmalloc: verify copy */
static void *hint_buf;		/* yaftl_read()'s buffer ... */
static u32 hint_lpn = ~0u;	/* ... and the logical page it wants */
static u32 gc_raw_page = ~0u;	/* physical page last read into ftl.gcbuf ... */
static u32 gc_raw_lpn;		/* ... its logical page ... */
static int gc_raw_mode;		/* ... and gc_raw at that read: 1 = gcbuf holds the CIPHERTEXT,
				 * 2 = plaintext, ciphertext in vbuf (the param may change
				 * between the read and the write: this decides, not gc_raw) */

static const u32 key1[4] = { 0x95AE5DF6, 0x426C900E, 0x58CC54B2, 0xCEEE78FC };
static const u32 key2[4] = { 0xAB42A792, 0xBF69C908, 0x12946C00, 0xA579CCD3 };

/* ---- AES --------------------------------------------------------------- */
static void nand_iv(u32 v, u8 iv[16])
{
	u32 w[4];
	int i;

	for (i = 0; i < 4; i++) {
		v = (v & 1) ? (v >> 1) ^ 0x80000061 : v >> 1;
		w[i] = cpu_to_le32(v);
	}
	memcpy(iv, w, 16);
}

static void cbc(const struct aes_key *t, const u8 iv[16], u8 *buf, int enc)
{
	u8 v[16];

	memcpy(v, iv, 16);
	if (enc)
		aes_cbc_encrypt(buf, buf, PAGE_BYTES, v, t);
	else
		aes_cbc_decrypt(buf, buf, PAGE_BYTES, v, t);
}

static bool user_meta(const u8 *meta)
{
	return (meta[9] & (0x10 | 0x80 | 0x20 | 0x08 | 0x04)) == 0x10;
}

static void crypt_page(u32 page, const u8 *meta, u8 *data, int enc)
{
	u8 iv[16];

	if (user_meta(meta)) {
		nand_iv(le32_to_cpup((const __le32 *)meta), iv);
		cbc(tfm1, iv, data, enc);
	} else {
		nand_iv(page, iv);
		cbc(tfm2, iv, data, enc);
	}
}

/* ---- nand_ops for the n72 core ------------------------------------------ */
/* CDMA IV generator: the same LFSR as nand_iv(), from the logical page */
static void lpn_gen_iv(void *param, u32 seg, u32 *iv)
{
	u32 v = *(u32 *)param;
	int i;

	for (i = 0; i < 4; i++) {
		v = (v & 1) ? (v >> 1) ^ 0x80000061 : v >> 1;
		iv[i] = v;
	}
}

/*
 * The user page hint_lpn, decrypted by CDMA AES into dbuf.  1: dbuf/obuf hold
 * it, 0: not that page (or the read failed): the caller reads it again.
 */
static int k_read_hw(uint32_t ce, uint32_t page)
{
	u32 lpn = hint_lpn;
	struct cdma_aes aes = {
		.decrypt = 1, .type = CDMA_AES_128, .key = key1, .data_size = PAGE_BYTES,
		.gen_iv = lpn_gen_iv, .iv_param = &lpn,
	};
	int r = apple_vfl_read_nand_page_aes(avfl, ce, page, dbuf, obuf, &aes);

	if ((r && r != -EUCLEAN) || !user_meta(obuf) || le32_to_cpup((__le32 *)obuf) != lpn) {
		st_hw_fallback++;
		return 0;
	}
	return 1;
}

static int k_read_(void *ctx, uint32_t ce, uint32_t page, void *data, uint8_t meta[NAND_META_BYTES]);
static int k_read(void *ctx, uint32_t ce, uint32_t page, void *data, uint8_t meta[NAND_META_BYTES])
{
	ktime_t t0 = ktime_get();
	int r = k_read_(ctx, ce, page, data, meta);

	acc_nand(&tst.kr, t0);
	return r;
}

static int k_read_(void *ctx, uint32_t ce, uint32_t page, void *data, uint8_t meta[NAND_META_BYTES])
{
	int r, hw = 0;
	ktime_t t0;

	if (data == ftl.gcbuf)
		gc_raw_page = ~0u;	/* set again below once this page has read */
	if (hw_aes && data == hint_buf && hint_lpn != ~0u) {
		hw = k_read_hw(ce, page);
		if (hw && !hw_aes_verify) {
			st_reads++;
			st_hw++;
			memcpy(meta, obuf, NAND_META_BYTES);
			memcpy(data, dbuf, PAGE_BYTES);
			return NAND_OK;
		}
		if (hw)
			memcpy(vbuf, dbuf, PAGE_BYTES);
	}

	r = apple_vfl_read_nand_page(avfl, ce, page, dbuf, obuf);
	st_reads++;
	if (r == -ENOENT) {
		memset(meta, 0xff, NAND_META_BYTES);
		return NAND_BLANK;
	}
	if (r && r != -EUCLEAN) {
		st_err++;
		return NAND_EIO;
	}
	memcpy(meta, obuf, NAND_META_BYTES);
	memcpy(data, dbuf, PAGE_BYTES);
	if (data == ftl.gcbuf && user_meta(meta) && (gc_raw == 1 || gc_raw == 2)) {
		gc_raw_page = page;
		gc_raw_lpn = le32_to_cpup((const __le32 *)meta);
		gc_raw_mode = gc_raw;
		if (gc_raw_mode == 1)
			return NAND_OK;	/* GC: keep the ciphertext, k_write puts it back as it is */
		memcpy(vbuf, dbuf, PAGE_BYTES);	/* gc_raw=2: compared in k_write */
	}
	t0 = ktime_get();
	crypt_page(page, meta, data, 0);
	acc_add(&tst.dec, t0);
	if (hw) {
		st_hw_verified++;
		if (memcmp(vbuf, data, PAGE_BYTES)) {
			u32 i;

			for (i = 0; i < PAGE_BYTES && vbuf[i] == ((u8 *)data)[i]; i++)
				;
			if (st_hw_mismatch++ < 16)
				printk(KERN_ERR "t4ftl: hw_aes MISMATCH CE%u page %u lpn %u at byte %u (hw %02x sw %02x)\n",
				       ce, page, hint_lpn, i, vbuf[i], ((u8 *)data)[i]);
		}
	}
	return NAND_OK;
}

/*
 * Wait for every program still running (write_async).  A failure there is a
 * page the FTL already counts as written: no more writes at all after it.
 */
static int drain(void)
{
	ktime_t t0;
	int r;

	if (!async_inflight)
		return wfailed ? -EIO : 0;
	t0 = ktime_get();
	async_inflight = 0;
	r = apple_vfl_drain(avfl);
	acc_add(&tst.drain, t0);	/* not acc_nand: callers inside k_write/k_erase count it already */
	if (in_ftl && !in_knand)
		tst.sub_ns += ktime_to_ns(ktime_sub(ktime_get(), t0));
	if (r) {
		tst.drain_fail++;
		st_err++;
		wfailed = 1;
		ftl.failed = 1;		/* yaftl_write/sync: EROFS from now on */
		printk(KERN_ERR "t4ftl: an async page program failed (%d): no more writes\n", r);
	}
	return wfailed ? -EIO : 0;
}

static int k_write_(void *ctx, uint32_t ce, uint32_t page, const void *data,
		    const uint8_t meta[NAND_META_BYTES]);
static int k_write(void *ctx, uint32_t ce, uint32_t page, const void *data,
		   const uint8_t meta[NAND_META_BYTES])
{
	ktime_t t0 = ktime_get();
	int r;

	in_knand = 1;
	r = k_write_(ctx, ce, page, data, meta);
	in_knand = 0;

	acc_nand(&tst.kw, t0);
	return r;
}

static int k_write_(void *ctx, uint32_t ce, uint32_t page, const void *data,
		    const uint8_t meta[NAND_META_BYTES])
{
	int r, async;
	ktime_t t0;

	if (!writes_on || page / 128 < MIN_WRITE_BLOCK || wfailed)
		return -1;
	if (data == ftl.gcbuf)
		tst.w_gc++;
	else if (user_meta(meta))
		tst.w_user++;
	else if (meta[9] & 0x08)
		tst.w_btoc++;
	else if (meta[9] & 0x04)
		tst.w_index++;
	else
		tst.w_cxt++;
	/* only plain user pages may still be programming when the next page goes out */
	async = write_async && user_meta(meta);
	if (!async && drain())
		return -1;
	memcpy(dbuf, data, PAGE_BYTES);
	memset(obuf, 0xff, 64);
	memcpy(obuf, meta, NAND_META_BYTES);
	if (data == ftl.gcbuf && gc_raw_page != ~0u && gc_raw_mode == 1) {
		/* gcbuf holds the ciphertext k_read left: it can only go back as it is,
		 * and only as the same logical page */
		if (!user_meta(meta) || le32_to_cpup((const __le32 *)meta) != gc_raw_lpn) {
			printk(KERN_ERR "t4ftl: gc_raw: CE%u page %u is not the page read (lpn %u, read %u): not written\n",
			       ce, page, le32_to_cpup((const __le32 *)meta), gc_raw_lpn);
			gc_raw_page = ~0u;
			st_err++;
			return -1;
		}
		st_gc_raw++;
	} else {
		t0 = ktime_get();
		crypt_page(page, meta, dbuf, 1);
		acc_add(&tst.enc, t0);
		if (data == ftl.gcbuf && gc_raw_page != ~0u && gc_raw_mode == 2 && user_meta(meta)) {
			/* gc_raw=2: what gc_raw=1 would have written is the ciphertext as read */
			st_gc_raw_verified++;
			if ((gc_raw_lpn != le32_to_cpup((const __le32 *)meta) || memcmp(vbuf, dbuf, PAGE_BYTES)) &&
			    st_gc_raw_mismatch++ < 16)
				printk(KERN_ERR "t4ftl: gc_raw verify MISMATCH CE%u page %u lpn %u (read lpn %u)\n",
				       ce, page, le32_to_cpup((const __le32 *)meta), gc_raw_lpn);
		}
	}
	if (data == ftl.gcbuf)
		gc_raw_page = ~0u;
	if (async) {
		r = apple_vfl_write_nand_page_async(avfl, ce, page, dbuf, obuf);
		if (!r) {
			async_inflight = 1;
			tst.w_async++;
		}
	} else {
		r = apple_vfl_write_nand_page(avfl, ce, page, dbuf, obuf);
	}
	st_writes++;
	if (r) {
		st_err++;
		printk(KERN_ERR "t4ftl: write CE%u page %u: %d\n", ce, page, r);
	}
	return r ? -1 : 0;
}

static int k_erase(void *ctx, uint32_t ce, uint32_t block)
{
	ktime_t t0 = ktime_get();
	int r;

	if (!writes_on || block < MIN_WRITE_BLOCK || wfailed)
		return -1;
	/* every page moved out of a block is on the flash before it is erased */
	in_knand = 1;
	r = drain();
	in_knand = 0;
	if (r)
		return -1;
	r = apple_vfl_erase_nand_block(avfl, ce, block * 128);
	acc_nand(&tst.ker, t0);
	st_erases++;
	if (r) {
		st_err++;
		printk(KERN_ERR "t4ftl: erase CE%u block %u: %d\n", ce, block, r);
	}
	return r ? -1 : 0;
}

static void *k_alloc(size_t n) { return vzalloc(n); }
static void k_free(void *p) { vfree(p); }
static void k_log(const char *fmt, ...)
{
	struct va_format vaf;
	va_list ap;

	va_start(ap, fmt);
	vaf.fmt = fmt;
	vaf.va = &ap;
	printk(KERN_INFO "t4ftl: %pV", &vaf);
	va_end(ap);
}

static struct nand_ops kops = {
	.read_page = k_read, .write_page = k_write, .erase_block = k_erase,
	.alloc = k_alloc, .free = k_free, .log = k_log,
};

/* ---- LwVM ---------------------------------------------------------------- */
struct t4part {
	char name[40];
	u64 bytes, chunk;	/* size, chunk size */
	u16 map[LWVM_CHUNKS];	/* index -> physical chunk */
	u32 nchunks;
	int ro;
	struct gendisk *disk;
};

static struct t4part psys, pdata;
static int t4major;
static u8 *pagecache;		/* one logical page cache (vmalloc) */
static u32 cached_lpn = ~0u;

static u16 g16(const u8 *p) { return p[0] | p[1] << 8; }
static u64 g64(const u8 *p) { return le64_to_cpup((const __le64 *)p); }

static int lwvm_find(const u8 *h, const char *want, struct t4part *p)
{
	static const u8 magic[16] = { 0x6a, 0x90, 0x88, 0xcf, 0x8a, 0xfd, 0x63, 0x0a,
				      0xe3, 0x51, 0xe2, 0x48, 0x87, 0xe0, 0xb9, 0x8b };
	u64 media = g64(h + 0x20), chunk;
	u32 n = le32_to_cpup((const __le32 *)(h + 0x28)), i, j, used = 0;

	if (memcmp(h, magic, 16) || n > 8)
		return -EINVAL;
	for (j = 0; j < LWVM_CHUNKS; j++)
		if (g16(h + 0x800 + 2 * j) != 0xf3ff)
			used++;
	for (chunk = 1 << 20; div64_u64(media, chunk * 2) >= used; chunk *= 2)
		;
	for (i = 0; i < n; i++) {
		const u8 *e = h + 0x200 + 128 * i;
		char name[40];
		int k;

		for (k = 0; k < 39 && g16(e + 56 + 2 * k); k++)
			name[k] = (char)g16(e + 56 + 2 * k);
		name[k] = 0;
		if (strcmp(name, want))
			continue;
		if (le64_to_cpup((const __le64 *)(e + 48)) & (1ull << 48))
			return -EPERM;		/* never an encrypted partition */
		memset(p, 0, offsetof(struct t4part, disk));
		strscpy(p->name, name, sizeof(p->name));
		p->bytes = g64(e + 40) - g64(e + 32);
		p->chunk = chunk;
		memset(p->map, 0xff, sizeof(p->map));
		for (j = 0; j < LWVM_CHUNKS; j++) {
			u16 v = g16(h + 0x800 + 2 * j);

			if (v < 0xf000 && (v >> 12) == i) {
				p->map[v & 0xfff] = j;
				if ((v & 0xfff) + 1u > p->nchunks)
					p->nchunks = (v & 0xfff) + 1;
			}
		}
		if (p->nchunks != div64_u64(p->bytes + chunk - 1, chunk))
			return -EINVAL;
		for (j = 0; j < p->nchunks; j++)
			if (p->map[j] == 0xffff)
				return -EINVAL;
		return 0;
	}
	return -ENOENT;
}

static u32 part_lpn(const struct t4part *p, u64 off)
{
	u64 idx = div64_u64(off, p->chunk);
	u64 in = off - idx * p->chunk;

	return (u32)div64_u64((u64)p->map[idx] * p->chunk + in, PAGE_BYTES);
}

/* ---- I/O (ftl_lock held) ------------------------------------------------
 * One logical page (8 KiB) is cached.  Writes only dirty it; it is programmed
 * when another page is needed, at the end of each write bio, or on flush.
 * (Before 2026-12-12 every 4 KiB bvec programmed the whole 8 KiB page: two
 * programs + one read per page.) */
static int cache_dirty;
#define ALL_VALID 0xffff	/* 16 x 512-byte sectors */
static u16 cache_valid;		/* sectors of pagecache that hold the page's data */
static u8 *rmwbuf;		/* vmalloc: lazy_rmw fill */

static int ftl_read(u32 lpn, void *buf)
{
	int r;

	hint_buf = buf;
	hint_lpn = lpn;
	r = yaftl_read(&ftl, lpn, buf);
	hint_lpn = ~0u;
	hint_buf = NULL;
	return r;
}

/* lazy_rmw: read the page and fill in the sectors no write has given */
static int page_fill(void)
{
	ktime_t t0 = ktime_get();
	int i;

	if (cache_valid == ALL_VALID)
		return 0;
	if (ftl_read(cached_lpn, rmwbuf) < 0)
		return -EIO;
	for (i = 0; i < 16; i++)
		if (!(cache_valid & (1 << i)))
			memcpy(pagecache + 512 * i, rmwbuf + 512 * i, 512);
	cache_valid = ALL_VALID;
	acc_add(&tst.fill, t0);
	return 0;
}

static int page_flush(void)
{
	ktime_t t0;
	u64 sub0;
	int r;

	if (!cache_dirty)
		return 0;
	cache_dirty = 0;
	if (page_fill()) {
		printk(KERN_ERR "t4ftl: lpn %u: the rest of a partly written page does not read: write lost\n",
		       cached_lpn);
		cached_lpn = ~0u;
		return -EIO;
	}
	t0 = ktime_get();
	sub0 = tst.sub_ns;
	in_ftl = 1;
	r = yaftl_write(&ftl, cached_lpn, pagecache);
	in_ftl = 0;
	acc_add(&tst.yw, t0);
	tst.yw.ns -= tst.sub_ns - sub0;		/* yw = FTL bookkeeping only (NAND time excluded) */
	if (r) {
		cached_lpn = ~0u;
		return -EIO;
	}
	return 0;
}

static int page_get(u32 lpn)
{
	int r;

	if (lpn == cached_lpn)
		return page_fill() ? -EIO : 0;
	if (page_flush())
		return -EIO;
	cached_lpn = ~0u;
	r = ftl_read(lpn, pagecache);
	if (r < 0)
		return -EIO;
	cached_lpn = lpn;	/* NAND_BLANK: zeroed by yaftl_read */
	cache_valid = ALL_VALID;
	return 0;
}

static int do_rw(struct t4part *p, u64 off, u8 *buf, u32 len, int wr)
{
	while (len) {
		u32 in = (u32)(off % PAGE_BYTES), n = min_t(u32, PAGE_BYTES - in, len);
		u32 lpn;

		if (off + n > p->bytes)
			return -EIO;
		lpn = part_lpn(p, off - in);
		if (wr && lpn != cached_lpn &&
		    (n == PAGE_BYTES || (lazy_rmw && !(in % 512) && !(n % 512)))) {
			if (page_flush())
				return -EIO;
			cached_lpn = lpn;	/* whole page, or lazy: no read now */
			cache_valid = 0;
		} else if (wr && lpn != cached_lpn) {
			ktime_t t0 = ktime_get();

			if (page_get(lpn))	/* read-modify-write */
				return -EIO;
			acc_add(&tst.rmw, t0);
		} else if (!wr) {
			if (page_get(lpn))
				return -EIO;
		}
		if (wr) {
			if (n == PAGE_BYTES)
				tst.full++;
			else
				tst.part++;
			/* odd sizes (never seen): have the whole page before writing into it */
			if (((in % 512) || (n % 512)) && page_fill())
				return -EIO;
			memcpy(pagecache + in, buf, n);
			if (!(in % 512) && !(n % 512))
				cache_valid |= (u16)(((1u << (n / 512)) - 1) << (in / 512));
			cache_dirty = 1;
		} else {
			memcpy(buf, pagecache + in, n);
		}
		off += n;
		buf += n;
		len -= n;
	}
	return 0;
}

static struct bio_list bios;
static DEFINE_SPINLOCK(bios_lock);
static DECLARE_WAIT_QUEUE_HEAD(bios_wait);
static struct task_struct *worker;

static void handle_bio(struct bio *bio)
{
	struct t4part *p = bio->bi_bdev->bd_disk->private_data;
	int wr = op_is_write(bio_op(bio)), err = 0;
	u64 off = (u64)bio->bi_iter.bi_sector << 9;
	struct bio_vec bv;
	struct bvec_iter it;
	ktime_t t0;

	mutex_lock(&ftl_lock);
	t0 = ktime_get();
	if (wr)
		tst.wbytes += bio->bi_iter.bi_size;
	if (wr && (p->ro || !writes_on))
		err = -EROFS;
	if (!err && bio_op(bio) != REQ_OP_READ && bio_op(bio) != REQ_OP_WRITE &&
	    bio_op(bio) != REQ_OP_FLUSH)
		err = -EOPNOTSUPP;
	if (!err && (bio_op(bio) == REQ_OP_READ || bio_op(bio) == REQ_OP_WRITE))
		bio_for_each_segment(bv, bio, it) {
			u8 *a = bvec_kmap_local(&bv);

			err = do_rw(p, off, a, bv.bv_len, wr);
			kunmap_local(a);
			if (!wr)
				flush_dcache_page(bv.bv_page);
			if (err)
				break;
			off += bv.bv_len;
		}
	/* the dirty page waits for the next page or a flush (BLK_FEAT_WRITE_CACHE:
	 * ext4 flushes on every commit); FUA/flush write it out now */
	if (!err && ((wr && (bio->bi_opf & (REQ_PREFLUSH | REQ_FUA))) || bio_op(bio) == REQ_OP_FLUSH)) {
		ktime_t t1 = ktime_get();

		err = page_flush();
		if (!err) {
			ktime_t t2 = ktime_get();
			u64 sub0 = tst.sub_ns;

			in_ftl = 1;
			err = yaftl_sync(&ftl) ? -EIO : 0;
			in_ftl = 0;
			acc_add(&tst.ysync, t2);
			tst.ysync.ns -= tst.sub_ns - sub0;	/* bookkeeping only, like yw */
		}
		if (!err)
			err = drain();		/* a flush means: on the flash */
		acc_add(&tst.flush, t1);
	}
	/* write_async=1: nothing of a write bio is still programming when it completes */
	if (wr && write_async != 2 && drain() && !err)
		err = -EIO;
	acc_add(wr ? &tst.wbio : &tst.rbio, t0);
	mutex_unlock(&ftl_lock);
	bio->bi_status = errno_to_blk_status(err);
	bio_endio(bio);
}

static int worker_fn(void *unused)
{
	while (!kthread_should_stop()) {
		struct bio *bio;

		wait_event_interruptible(bios_wait, !bio_list_empty(&bios) || kthread_should_stop());
		for (;;) {
			spin_lock_irq(&bios_lock);
			bio = bio_list_pop(&bios);
			spin_unlock_irq(&bios_lock);
			if (!bio)
				break;
			handle_bio(bio);
		}
	}
	return 0;
}

static void t4ftl_submit_bio(struct bio *bio)
{
	spin_lock_irq(&bios_lock);
	bio_list_add(&bios, bio);
	spin_unlock_irq(&bios_lock);
	wake_up(&bios_wait);
}

static const struct block_device_operations t4ftl_fops = {
	.owner = THIS_MODULE,
	.submit_bio = t4ftl_submit_bio,
};

static int add_disk_for(struct t4part *p, const char *dname, int minor, int ro)
{
	struct queue_limits lim = {
		.logical_block_size = 512,
		.physical_block_size = PAGE_BYTES,
		.io_min = PAGE_BYTES,
		.features = BLK_FEAT_WRITE_CACHE,
	};
	int r;

	p->ro = ro;
	p->disk = blk_alloc_disk(&lim, NUMA_NO_NODE);
	if (IS_ERR(p->disk)) {
		r = PTR_ERR(p->disk);
		p->disk = NULL;
		return r;
	}
	p->disk->major = t4major;
	p->disk->first_minor = minor;
	p->disk->minors = 1;
	p->disk->flags |= GENHD_FL_NO_PART;
	p->disk->fops = &t4ftl_fops;
	p->disk->private_data = p;
	strscpy(p->disk->disk_name, dname, sizeof(p->disk->disk_name));
	set_capacity(p->disk, p->bytes >> 9);
	set_disk_ro(p->disk, ro);
	r = add_disk(p->disk);
	if (r)
		return r;
	pr_warn("t4ftl: /dev/%s = LwVM \"%s\", %llu bytes, %u x %llu MiB chunks, %s\n",
	       dname, p->name, p->bytes, p->nchunks, p->chunk >> 20, ro ? "read-only" : "READ-WRITE");
	return 0;
}

/* called from dev-h2fmi.c's debugfs "ftl" */
int t4ftl_attach(struct apple_vfl *v)
{
	struct nand_geom g = { .page_size = PAGE_BYTES, .pages_per_block = 128,
			       .ce_blocks = 4152, .chip_enables = 2 };
	int r;

	mutex_lock(&ftl_lock);
	if (attached) {
		r = -EBUSY;
		goto out;
	}
	avfl = v;
	apple_flash_aes = false;		/* AES is done here */
	writes_on = writes;
	r = -ENOMEM;
	dbuf = kmalloc(PAGE_BYTES, GFP_KERNEL);
	obuf = kmalloc(64, GFP_KERNEL);
	vbuf = kmalloc(PAGE_BYTES, GFP_KERNEL);
	rmwbuf = vmalloc(PAGE_BYTES);
	pagecache = vmalloc(PAGE_BYTES);
	tfm1 = kzalloc(sizeof(*tfm1), GFP_KERNEL);
	tfm2 = kzalloc(sizeof(*tfm2), GFP_KERNEL);
	if (!dbuf || !obuf || !vbuf || !rmwbuf || !pagecache || !tfm1 || !tfm2)
		goto out;
	if (aes_preparekey(tfm1, (const u8 *)key1, 16) || aes_preparekey(tfm2, (const u8 *)key2, 16))
		goto out;
	r = -EIO;
	if (vfl_open(&tvfl, &kops, &g, 16)) {
		printk(KERN_ERR "t4ftl: VFL open failed\n");
		goto out;
	}
	printk(KERN_INFO "t4ftl: VFL ok, scanning the FTL ...\n");
	if (yaftl_open(&ftl, &tvfl, 1)) {
		printk(KERN_ERR "t4ftl: YAFTL open failed\n");
		goto out;
	}
	printk(KERN_INFO "t4ftl: YAFTL ok: %u logical pages, %s (reads %lu)\n", ftl.total_pages,
	       ftl.clean ? "clean context" : "rebuilt by scan", st_reads);
	/* A clean context only loads the read map: the writer needs the block scan (l2v, valid, free
	 * blocks), else every write fails silently with EROFS (2026-12-13: free_blocks 0, ext4 mount
	 * "lost sync page write" after iOS left a clean context). */
	if (ftl.clean && writes_on) {
		printk(KERN_INFO "t4ftl: clean context + writes: scanning the blocks for the writer ...\n");
		if (yaftl_restore(&ftl)) {
			printk(KERN_ERR "t4ftl: YAFTL restore failed: read-only\n");
			writes_on = 0;
		} else
			printk(KERN_INFO "t4ftl: writer ready: %u free blocks (reads %lu)\n", ftl.free_blocks, st_reads);
	}
	if (page_get(0))
		goto out;
	r = lwvm_find(pagecache, "LinuxSystem", &psys);
	if (!r)
		r = lwvm_find(pagecache, "Linux", &pdata);
	if (r) {
		printk(KERN_ERR "t4ftl: LwVM: no usable LinuxSystem/Linux partitions (%d)\n", r);
		goto out;
	}
	t4major = register_blkdev(0, "t4ftl");
	if (t4major < 0) {
		r = t4major;
		goto out;
	}
	bio_list_init(&bios);
	worker = kthread_run(worker_fn, NULL, "t4ftl");
	if (IS_ERR(worker)) {
		r = PTR_ERR(worker);
		goto out;
	}
	attached = 1;
	mutex_unlock(&ftl_lock);
	/* add_disk reads the disk: the worker needs ftl_lock, so never hold it here */
	r = add_disk_for(&psys, "t4sys", 0, 1);
	if (!r)
		r = add_disk_for(&pdata, "t4data", 1, !writes_on);
	return r;
out:
	mutex_unlock(&ftl_lock);
	return r;
}

int t4ftl_stats(char *buf, int len)
{
	unsigned long pages = tst.w_user ? tst.w_user : 1;
	int n;

	n = scnprintf(buf, len, "attached %d writes %d reads %lu writes %lu erases %lu errors %lu "
			"free_blocks %u user_pages %u gc_pages %u\n"
			"t4ftl: hw_aes %d reads %lu fallback %lu verified %lu MISMATCH %lu; "
			"gc_raw %d pages %lu verified %lu MISMATCH %lu\n", attached, writes_on, st_reads,
			st_writes, st_erases, st_err, ftl.free_blocks, ftl.st_user, ftl.st_gc_pages,
			hw_aes, st_hw, st_hw_fallback, st_hw_verified, st_hw_mismatch,
			gc_raw, st_gc_raw, st_gc_raw_verified, st_gc_raw_mismatch);
	/* per user page written (x1000 = per mille), times in us */
	n += scnprintf(buf + n, len - n,
		"t4ftl-w: write_async %d lazy_rmw %d | wbios %lu avg_kb %llu avg_us %u | rbios %lu avg_us %u | "
		"flushes %lu avg_us %u (ftl sync %u) drains %lu avg_us %u fail %lu\n"
		"t4ftl-w: programs user %lu gc %lu index %lu btoc %lu cxt %lu async %lu erases %lu | "
		"per 1000 user pages: gc %lu meta %lu erases %lu flushes %lu rmw %lu fills %lu\n"
		"t4ftl-w: avg_us k_write %u (encrypt %u) k_read %u (decrypt %u) erase %u rmw %u fill %u "
		"ftl_bookkeeping/page %u | writes full %lu partial %lu (%lu%% partial)\n",
		write_async, lazy_rmw, tst.wbio.n,
		tst.wbio.n ? div64_u64(tst.wbytes, (u64)tst.wbio.n * 1024) : 0, acc_avg(&tst.wbio),
		tst.rbio.n, acc_avg(&tst.rbio), tst.flush.n, acc_avg(&tst.flush), acc_avg(&tst.ysync),
		tst.drain.n, acc_avg(&tst.drain), tst.drain_fail,
		tst.w_user, tst.w_gc, tst.w_index, tst.w_btoc, tst.w_cxt, tst.w_async, tst.ker.n,
		tst.w_gc * 1000 / pages, (tst.w_index + tst.w_btoc + tst.w_cxt) * 1000 / pages,
		tst.ker.n * 1000 / pages, tst.flush.n * 1000 / pages, tst.rmw.n * 1000 / pages,
		tst.fill.n * 1000 / pages,
		acc_avg(&tst.kw), acc_avg(&tst.enc), acc_avg(&tst.kr), acc_avg(&tst.dec), acc_avg(&tst.ker),
		acc_avg(&tst.rmw), acc_avg(&tst.fill), acc_avg(&tst.yw),
		tst.full, tst.part, tst.full + tst.part ? tst.part * 100 / (tst.full + tst.part) : 0);
	return n;
}
