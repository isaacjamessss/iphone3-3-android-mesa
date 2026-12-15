// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * Loading and starting the microkernel: the buffers, constants, PDS programs
 * and init scripts it needs.
 *
 * The host interface is version 1 of the microkernel's own
 * (DRM_POWERVR_SGX_FW_IF_V1). The microkernel file's header lists its entry
 * points and patch sites.
 */

#include <drm/drm_print.h>

#include <linux/bitfield.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/seq_buf.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <uapi/drm/powervr_sgx_drm.h>

#include "pvrsgx_ccb.h"
#include "pvrsgx_core.h"
#include "pvrsgx_device.h"
#include "pvrsgx_fw.h"
#include "pvrsgx_fwif.h"
#include "pvrsgx_kobj.h"
#include "pvrsgx_mmu.h"
#include "pvrsgx_pds.h"

/* The microkernel file's header. */
#define UKFW_MAGIC0		0x35584753	/* "SGX5" */
#define UKFW_MAGIC1		0x4e524b55	/* "UKRN" */
#define UKFW_HEADER_MIN		0x60
#define UKFW_IF_MAJOR		1
#define UKFW_FEATURES		(PVRSGX_UKFW_CLEANUP_V2 | PVRSGX_UKFW_SECURE | \
				 PVRSGX_UKFW_DONE_SEQ | PVRSGX_UKFW_SINGLE_CONTEXT)
/* Bits 16-31: the microkernel's own build variants, nothing the host must know. */
#define UKFW_FEATURES_PRIVATE	GENMASK(31, 16)
#define UKFW_MAX_IMAGE		(CODE_ARENA_SIZE - PDS_BYTES - 0x10)

struct ukfw_header {
	__le32 magic[2];
	__le32 header_size;
	__le32 interface;
	__le32 features;
	__le32 image_size;
	__le32 image_crc32;
	__le32 n_entries;
	__le32 entries_off;
	__le32 n_patches;
	__le32 patches_off;
	__le32 core_rev;
	__le32 reserved[4];
	char build_id[32];
};

struct ukfw_pair {
	__le32 a, b;
};

enum ukfw_patch_value {
	UKFW_TA3DCTL = 1,
	UKFW_HOSTCTL,
	UKFW_CCBCTL,
	UKFW_CCB,
	UKFW_MISC,
	UKFW_PDTABLE,	/* single-context cores only */
	UKFW_PDS1,	/* entry program 1-4's address >> 4: an SGX535 emit.t2 operand */
	UKFW_PDS2,
	UKFW_PDS3,
	UKFW_PDS4,
	UKFW_PDS0A,	/* entry program 0's address & ~0xf, as EVENT_PDS takes it (USE str #666) */
};

/* The POWER command: data word 1. */
#define POWER_OFF			1

/* The microkernel's timer runs at 1 kHz. */
#define UKERNEL_TIMER_HZ	1000

/*
 * Where each buffer lives: its offset in the kernel data or code arena, and
 * its size.
 */
static const struct {
	bool code;
	u32 offset, size;
} layout[PVRSGX_FW_NBUF] = {
	[PVRSGX_FW_CCB] = { false, 0x0000, 0x2000 },
	[PVRSGX_FW_CCBCTL] = { false, 0x2000, 0x8 },
	[PVRSGX_FW_KICKER] = { false, 0x2010, 0x4 },
	[PVRSGX_FW_TA3DCTL] = { false, 0x3000, sizeof(struct pvrsgx_fw_ta3d_ctl) },
	/* Right after the control block, which fills 0x3000-0x30ff. */
	[PVRSGX_FW_HOSTCTL] = { false, 0x3100, 0x44 },
	[PVRSGX_FW_MISC] = { false, 0x3160, 0x54 },
	/* The image at 0, then the PDS programs from its end. */
	[PVRSGX_FW_UKERNEL] = { true, 0x0000, 0 },
	[PVRSGX_FW_PDS0] = { true, 0x000, 0x18 },
	[PVRSGX_FW_PDS1] = { true, 0x020, 0x38 },
	[PVRSGX_FW_PDS2] = { true, 0x060, 0x18 },
	[PVRSGX_FW_PDS3] = { true, 0x090, 0x100 },
	[PVRSGX_FW_PDS4] = { true, 0x190, 0x68 },
};

static_assert(0x3000 + sizeof(struct pvrsgx_fw_ta3d_ctl) <= 0x3100);

#define PDS_BYTES	0x200

#define DATA_ARENA_SIZE	0xe000
#define CODE_ARENA_SIZE	0xe000

/*
 * Real EDM init (docs/porting/cores/sgx530-edm-path.md): start the open
 * microkernel on a single-context core (the SGX530) through the §9 bare-DOUTU
 * launch folded into the real init. The §9 launch writes the task's code base
 * 15 with data-master 3, which makes it the EDM requestor, so EDMPROTECT admits
 * its stores (confirmed on hardware: the control block commits under EDMPROTECT).
 * The microkernel owns its own state; the host owns ui32InitStatus and does not
 * wait on it. Off by default; only a single-context core acts on it, so the
 * SGX545 path is unaffected.
 */
bool pvrsgx_edm_init;
module_param_named(edm_init, pvrsgx_edm_init, bool, 0444);
MODULE_PARM_DESC(edm_init, "Start the open microkernel via the §9 launch folded into real init (single-context cores)");

static u32 *fw_words(struct pvrsgx_device *sdev, enum pvrsgx_fw_buf b)
{
	return sdev->fw.cpu[b];
}

/* The TA3D control block as the microkernel left it (in-flight slot, PB state). */
void pvrsgx_fw_dump(struct seq_buf *sb, struct pvrsgx_device *sdev, unsigned int b,
		    const char *name)
{
	const u32 *w = fw_words(sdev, b);

	seq_buf_printf(sb, "%s @ 0x%08x:", name, sdev->fw.addr[b]);
	for (u32 i = 0; i < layout[b].size / 4; i++)
		seq_buf_printf(sb, "%s%08x", i % 8 ? " " : "\n  ", READ_ONCE(w[i]));
	seq_buf_puts(sb, "\n");
}

u32 pvrsgx_fw_hostctl(struct pvrsgx_device *sdev, unsigned int word)
{
	return READ_ONCE(fw_words(sdev, PVRSGX_FW_HOSTCTL)[word]);
}

void pvrsgx_fw_hostctl_set(struct pvrsgx_device *sdev, unsigned int word, u32 v)
{
	WRITE_ONCE(fw_words(sdev, PVRSGX_FW_HOSTCTL)[word], v);
}

/*
 * Fill one of the microkernel's limm placeholders (word 0 0x?dbeef, the value
 * bits of word 1 clear): bits 0-20 to word 0, 21-25 to word 1 bits 4-8, 26-31
 * to word 1 bits 12-17.
 */
static int fw_limm(struct pvrsgx_device *sdev, u32 off, u32 v)
{
	u32 *i = (u32 *)((u8 *)sdev->fw.cpu[PVRSGX_FW_UKERNEL] + off);
	bool ok = (i[0] & 0x1fffff) == 0xdbeef && !(i[1] & 0x0003f1f0);

	if (off > sdev->fw.image_size - 8 || !ok) {
		drm_err(&sdev->base, "%s: no patch placeholder at +0x%x\n", sdev->fw.name, off);
		return -EINVAL;
	}
	i[0] = (i[0] & 0xffe00000) | (v & 0x1fffff);
	i[1] = (i[1] & 0xfffc0e0f) | ((v >> 17) & 0x1f0) | ((v >> 26) << 12);
	return 0;
}

/*
 * The microkernel's control block, rebuilt at every start: after a reset it
 * must not find the previous run's render in flight.
 */
static void ta3dctl_fill(struct pvrsgx_device *sdev)
{
	struct pvrsgx_fw_ta3d_ctl *t = sdev->fw.cpu[PVRSGX_FW_TA3DCTL];
	struct pvrsgx_fw *f = &sdev->fw;

	memset(t, 0, sizeof(*t));
	t->self = f->addr[PVRSGX_FW_TA3DCTL];
	t->host_ctl = f->addr[PVRSGX_FW_HOSTCTL];
	t->ccb_ctl = f->addr[PVRSGX_FW_CCBCTL];
	t->ccb = f->addr[PVRSGX_FW_CCB];
	t->kernel_pd = pvrsgx_mmu_pd_addr(sdev->kernel_mmu);
	/* A fresh microkernel counts finished jobs from 0, and no earlier no-op. */
	WRITE_ONCE(sdev->done_seq, 0);
	WRITE_ONCE(sdev->noops_seen, READ_ONCE(sdev->noops_sent));
}

/*
 * The open microkernel's entry programs and patches, from its file header.
 * A PDS program it doesn't list enters where program 0 does: its event entry
 * dispatches every event itself.
 */
/* SGX535 emit.t2 PDS operand: bit 0 = offset from PDS_EXEC_BASE, bit 1 = not >> 4. */
static uint sgx535_emit_mode;
module_param(sgx535_emit_mode, uint, 0644);

static int fw_build_open(struct pvrsgx_device *sdev)
{
	static const enum pvrsgx_fw_buf value_buf[] = {
		[UKFW_TA3DCTL] = PVRSGX_FW_TA3DCTL,
		[UKFW_HOSTCTL] = PVRSGX_FW_HOSTCTL,
		[UKFW_CCBCTL] = PVRSGX_FW_CCBCTL,
		[UKFW_CCB] = PVRSGX_FW_CCB,
		[UKFW_MISC] = PVRSGX_FW_MISC,
	};
	struct pvrsgx_fw *f = &sdev->fw;
	u32 entry[5];
	int err = 0;

	/* The header check guarantees program 0 is listed. */
	for (u32 i = 0; i < f->n_entries; i++)
		if (!f->entries[i][0])
			memset32(entry, f->entries[i][1], ARRAY_SIZE(entry));
	for (u32 i = 0; i < f->n_entries; i++)
		entry[f->entries[i][0]] = f->entries[i][1];
	for (u32 p = 0; p < ARRAY_SIZE(entry); p++)
		pvrsgx_pds_entry(sdev, PVRSGX_FW_PDS0 + p, entry[p]);

	for (u32 i = 0; i < f->n_patches && !err; i++) {
		u32 v = f->patches[i][1];

		if (v == UKFW_PDTABLE && !f->pdtable.pages) {
			drm_err(&sdev->base, "%s: a PD table patch on a multi-context core\n",
				f->name);
			return -EINVAL;
		}
		if (v == UKFW_PDS0A) {
			err = fw_limm(sdev, f->patches[i][0], f->addr[PVRSGX_FW_PDS0] & ~0xfu);
		} else if (v >= UKFW_PDS1) {	/* Apple's 535 trampoline: limm r2, #(PDS program >> 4) */
			u32 a = f->addr[PVRSGX_FW_PDS1 + v - UKFW_PDS1];

			if (sgx535_emit_mode & 1)	/* offset from PDS_EXEC_BASE */
				a -= pvrsgx_heaps(sdev)->pds_pixel.base;
			if (!(sgx535_emit_mode & 2))
				a >>= 4;
			drm_info(&sdev->base, "535 emit patch +0x%x = 0x%08x (mode %u)\n",
				 f->patches[i][0], a, sgx535_emit_mode);
			err = fw_limm(sdev, f->patches[i][0], a);
		} else
			err = fw_limm(sdev, f->patches[i][0],
				      v == UKFW_PDTABLE ? f->pdtable.dev_addr : f->addr[value_buf[v]]);
	}
	if (err)
		return err;
	return 0;
}

/* Upload and patch the microkernel and assemble its entry programs. */
static int fw_build(struct pvrsgx_device *sdev, const u8 *image)
{
	struct pvrsgx_fw *f = &sdev->fw;

	memcpy(f->cpu[PVRSGX_FW_UKERNEL], image, f->image_size);

	return fw_build_open(sdev);
}

/* Copy n pairs at off of the file, or NULL if they run past its end. */
static u32 (*ukfw_table(const u8 *data, size_t size, u32 off, u32 n))[2]
{
	const struct ukfw_pair *src = (const void *)(data + off);
	u32 (*t)[2];

	if (!n || n > 64 || off > size || n * sizeof(*src) > size - off || !IS_ALIGNED(off, 4))
		return NULL;
	t = kmalloc_array(n, sizeof(*t), GFP_KERNEL);
	if (!t)
		return NULL;
	for (u32 i = 0; i < n; i++) {
		t[i][0] = le32_to_cpu(src[i].a);
		t[i][1] = le32_to_cpu(src[i].b);
	}
	return t;
}

/*
 * The microkernel file: check the header and take
 * its image and tables into f. -ENOENT if data is not one; on -EINVAL, *why
 * says what is wrong. f's tables and image are the caller's to free either way.
 */
static int ukfw_parse(const u8 *data, size_t size, struct pvrsgx_fw *f, const char **why)
{
	const struct ukfw_header *h = (const void *)data;
	u32 hsize, isize, iface;
	bool entry0 = false;

	if (size < UKFW_HEADER_MIN || le32_to_cpu(h->magic[0]) != UKFW_MAGIC0 ||
	    le32_to_cpu(h->magic[1]) != UKFW_MAGIC1)
		return -ENOENT;
	hsize = le32_to_cpu(h->header_size);
	isize = le32_to_cpu(h->image_size);
	iface = le32_to_cpu(h->interface);
	f->features = le32_to_cpu(h->features);
	*why = "bad sizes";
	if (hsize < UKFW_HEADER_MIN || !IS_ALIGNED(hsize, 8) || hsize > size ||
	    !isize || !IS_ALIGNED(isize, 8) || isize > size - hsize || isize > UKFW_MAX_IMAGE)
		return -EINVAL;
	*why = "interface or features not supported";
	if (iface >> 16 != UKFW_IF_MAJOR ||
	    (f->features & ~(UKFW_FEATURES | UKFW_FEATURES_PRIVATE)))
		return -EINVAL;
	*why = "image CRC mismatch";
	if (crc32_le(~0, data + hsize, isize) != ~le32_to_cpu(h->image_crc32))
		return -EINVAL;

	*why = "bad entry or patch table";
	f->n_entries = le32_to_cpu(h->n_entries);
	f->n_patches = le32_to_cpu(h->n_patches);
	f->entries = ukfw_table(data, size, le32_to_cpu(h->entries_off), f->n_entries);
	if (f->n_patches)
		f->patches = ukfw_table(data, size, le32_to_cpu(h->patches_off), f->n_patches);
	if (!f->entries || (f->n_patches && !f->patches))
		return -EINVAL;
	for (u32 i = 0; i < f->n_entries; i++) {
		if (f->entries[i][0] > 4 || f->entries[i][1] >= isize ||
		    !IS_ALIGNED(f->entries[i][1], 8))
			return -EINVAL;
		entry0 |= !f->entries[i][0];
	}
	for (u32 i = 0; i < f->n_patches; i++) {
		if (f->patches[i][0] > isize - 8 || !IS_ALIGNED(f->patches[i][0], 8) ||
		    f->patches[i][1] < UKFW_TA3DCTL || f->patches[i][1] > UKFW_PDS0A)
			return -EINVAL;
	}
	if (!entry0)
		return -EINVAL;

	f->image_size = isize;
	f->image = kmemdup(data + hsize, isize, GFP_KERNEL);
	return f->image ? 0 : -ENOMEM;
}

static int ukfw_load(struct pvrsgx_device *sdev, const struct firmware *fw)
{
	const struct ukfw_header *h = (const void *)fw->data;
	struct pvrsgx_fw *f = &sdev->fw;
	const char *why = "";
	u32 iface;
	int err;

	err = ukfw_parse(fw->data, fw->size, f, &why);
	if (err == -EINVAL)
		drm_err(&sdev->base, "%s: %s\n", f->name, why);
	if (err)
		return err;
	/*
	 * Secure mode keeps the firmware out of every client directory, which a
	 * single-context core can't do: there the image must not claim it.
	 */
	if (pvrsgx_core_single_context(sdev->family)) {
		if ((f->features & (PVRSGX_UKFW_SECURE | PVRSGX_UKFW_SINGLE_CONTEXT)) !=
		    PVRSGX_UKFW_SINGLE_CONTEXT) {
			drm_err(&sdev->base, "%s: not an image for a single-context core\n",
				f->name);
			return -EINVAL;
		}
	} else if (f->features & PVRSGX_UKFW_SINGLE_CONTEXT) {
		drm_err(&sdev->base, "%s: an image for a single-context core\n", f->name);
		return -EINVAL;
	} else if (!(f->features & PVRSGX_UKFW_SECURE)) {
		drm_err(&sdev->base, "%s: not a secure-mode image; clients would reach the firmware\n",
			f->name);
		return -EINVAL;
	}
	iface = le32_to_cpu(h->interface);
	if (h->core_rev && le32_to_cpu(h->core_rev) != sdev->core_rev)
		drm_warn(&sdev->base, "%s: validated on core revision 0x%x, this is 0x%x\n",
			 f->name, le32_to_cpu(h->core_rev), sdev->core_rev);
	drm_info(&sdev->base, "%s: open microkernel %.32s, interface %u.%u, features 0x%x\n",
		 f->name, h->build_id, iface >> 16, iface & 0xffff, f->features);
	return 0;
}

/*
 * Single-context cores: the microkernel loads list 0 from this table, by the
 * slot a HW context names, so no directory address it loads is GPU-writable.
 * Read-only on the GPU, between the code arena and the kernel code objects.
 * Every slot no VM holds names the firmware's directory.
 */
#define PDTABLE_OFFSET	0xf000
#define PDTABLE_SLOTS	(SGX_MMU_PAGE_SIZE / sizeof(u32))

/* The PD table sits past the code arena, inside the kernel code heap's first 64 KiB. */
static_assert(PDTABLE_OFFSET >= CODE_ARENA_SIZE);
static_assert(SZ_64K - SGX_MMU_PAGE_SIZE >= PDTABLE_OFFSET);

static int pdtable_init(struct pvrsgx_device *sdev)
{
	struct pvrsgx_fw *f = &sdev->fw;
	int err;

	if (!pvrsgx_core_single_context(sdev->family))
		return 0;
	err = pvrsgx_kmem_alloc(sdev, &f->pdtable,
				pvrsgx_heaps(sdev)->kernel_code.base + PDTABLE_OFFSET,
				SGX_MMU_PAGE_SIZE, SGX_MMU_PTE_READONLY, 0);
	if (err)
		return err;
	memset32(f->pdtable.cpu, pvrsgx_mmu_pd_addr(sdev->kernel_mmu), PDTABLE_SLOTS);
	return 0;
}

/* A slot naming directory pd, for a new VM; its HW contexts carry the slot. */
int pvrsgx_fw_pd_slot_get(struct pvrsgx_device *sdev, u32 pd)
{
	int slot = ida_alloc_range(&sdev->fw.pd_slots, 1, PDTABLE_SLOTS - 1, GFP_KERNEL);

	if (slot < 0)
		return slot;
	WRITE_ONCE(((u32 *)sdev->fw.pdtable.cpu)[slot], pd);
	/* In memory before any command names the slot. */
	wmb();
	/* And not a stale line in the GPU's data cache, should the table be read through it. */
	mutex_lock(&sdev->ccb_lock);
	sdev->fw.cache_control |= PVRSGX_CC_INVAL_DATA;
	mutex_unlock(&sdev->ccb_lock);
	return slot;
}

/* The VM is gone: its slot names the firmware's directory again. */
void pvrsgx_fw_pd_slot_put(struct pvrsgx_device *sdev, int slot)
{
	WRITE_ONCE(((u32 *)sdev->fw.pdtable.cpu)[slot], pvrsgx_mmu_pd_addr(sdev->kernel_mmu));
	/* The slot names the firmware's directory before another VM can take it. */
	wmb();
	ida_free(&sdev->fw.pd_slots, slot);
}

/* The arenas and the built image, once the file is loaded. */
static int fw_arenas(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_heap_layout *h = pvrsgx_heaps(sdev);
	struct pvrsgx_fw *f = &sdev->fw;
	u32 pds_base;
	int err;

	f->interface = DRM_POWERVR_SGX_FW_IF_V1;

	/*
	 * The PTE flags: data read-write and EDM-protected where the core allows
	 * it, code read-only.
	 */
	err = pvrsgx_kmem_alloc(sdev, &f->data, h->kernel_data.base, DATA_ARENA_SIZE,
				SGX_MMU_PTE_CACHECONSISTENT |
				(pvrsgx_data_edmprotect(sdev->family) ?
				 SGX_MMU_PTE_EDMPROTECT : 0), 0);
	if (err)
		return err;
	err = pvrsgx_kmem_alloc(sdev, &f->code, h->kernel_code.base, CODE_ARENA_SIZE,
				SGX_MMU_PTE_READONLY, 0);
	if (err)
		return err;
	err = pdtable_init(sdev);
	if (err)
		return err;

	pds_base = ALIGN(f->image_size, 0x10);
	for (int b = 0; b < PVRSGX_FW_NBUF; b++) {
		struct pvrsgx_kmem *km = layout[b].code ? &f->code : &f->data;
		u32 off = layout[b].offset;

		if (b >= PVRSGX_FW_PDS0 && b <= PVRSGX_FW_PDS4) {
			/*
			 * SGX535: an entry program is 12 data words (DS1 at word 8, as
			 * Apple's IMGSGX535 builds it) plus two instructions, 56 bytes:
			 * give each one a 64-byte slot (PDS3 keeps its 0x100).
			 */
			static const u16 off535[] = { 0x000, 0x040, 0x080, 0x0c0, 0x1c0 };

			if (sdev->family->core == 535)
				off = off535[b - PVRSGX_FW_PDS0];
			off += pds_base;
		}
		f->addr[b] = km->dev_addr + off;
		f->cpu[b] = (u8 *)km->cpu + off;
	}
	return fw_build(sdev, f->image);
}

int pvrsgx_fw_init(struct pvrsgx_device *sdev)
{
	struct pvrsgx_fw *f = &sdev->fw;
	const struct firmware *fw;
	int err;

	ida_init(&f->pd_slots);
	f->name = sdev->core->fw_name;
	err = request_firmware(&fw, f->name, sdev->base.dev);
	if (err) {
		drm_err(&sdev->base, "no microkernel: %s (%d)\n", f->name, err);
		return err;
	}
	err = ukfw_load(sdev, fw);
	if (err == -ENOENT)
		drm_err(&sdev->base, "%s: not a microkernel file\n", f->name);
	release_firmware(fw);
	if (err)
		return err;
	return fw_arenas(sdev);
}

static struct pvrsgx_device *sdev535;	/* the kick535 harness's device */
static uint rst535 = 0x7e;		/* kick535 bit 7: the SOFT_RESET bits pulsed */
module_param(rst535, uint, 0644);

void pvrsgx_fw_fini(struct pvrsgx_device *sdev)
{
	if (sdev535 == sdev)
		sdev535 = NULL;
	kfree(sdev->fw.entries);
	kfree(sdev->fw.patches);
	sdev->fw.entries = NULL;
	sdev->fw.patches = NULL;
	kfree(sdev->fw.image);
	sdev->fw.image = NULL;
	pvrsgx_kmem_free(sdev, &sdev->fw.pdtable);
	pvrsgx_kmem_free(sdev, &sdev->fw.code);
	pvrsgx_kmem_free(sdev, &sdev->fw.data);
	ida_destroy(&sdev->fw.pd_slots);
}

/* USE_CODE_BASE's data master for the pixel windows and for the microkernel's. */
#define USE_CODE_BASE_DM_PIXEL		1
#define USE_CODE_BASE_DM_UKERNEL	3

static u32 use_code_base(struct pvrsgx_device *sdev, u32 n)
{
	return sdev->cr->use_code_base0 + 4 * n;
}

/* A code base's value: the address in the core's unit, and the data master. */
static u32 use_code_base_val(struct pvrsgx_device *sdev, u64 addr, u32 dm)
{
	const struct pvrsgx_core_regs *cr = sdev->cr;

	return (u32)(addr >> cr->use_code_base_addr_shift) | dm << cr->use_code_base_dm_shift;
}

/*
 * The event program's address as the event PDS base register takes it. A core
 * without EDM_VERTEX_PDSADDR_FULL_RANGE holds 26 bits there, the 64 MiB above
 * PDS_EXEC_BASE that PDS code may lie in: taken as an offset from that base,
 * which is an assumption.
 */
/* SGX535: write the event PDS address as an offset from PDS_EXEC_BASE (26 bits). */
static bool sgx535_pds_off;	/* full address: the PDS fetches it as a device address */
module_param(sgx535_pds_off, bool, 0444);

static u32 event_pds_addr(struct pvrsgx_device *sdev)
{
	u32 a = sdev->fw.addr[PVRSGX_FW_PDS0] & ~0xfu;

	if (!(sdev->family->features & PVRSGX_FEATURE_EDM_VERTEX_PDSADDR_FULL_RANGE) ||
	    (sdev->family->core == 535 && sgx535_pds_off))
		a -= pvrsgx_heaps(sdev)->pds_pixel.base;
	return a;
}

/* Where the event PDS registers are a guess, the address must read back before any kick. */
static int check_event_pds(struct pvrsgx_device *sdev)
{
	u32 want = event_pds_addr(sdev), got;

	if (!sdev->family->event_pds_guessed)
		return 0;
	got = sgx_rd(sdev, sdev->cr->event_pds_base);
	if (got != want) {
		drm_err(&sdev->base,
			"event PDS base 0x%04x reads 0x%08x, not 0x%08x; not starting the microkernel\n",
			sdev->cr->event_pds_base, got, want);
		return -EIO;
	}
	return 0;
}

/*
 * SGX535 bring-up knobs (iPhone 4): Apple's IMGSGX535 start sequence writes
 * EVENT_PDS_ENABLE 0x2a04f00f, data0 3, data1 0x3d01 and 0x630 = 2 (DPM slot
 * select) before the kick. -1 = keep the driver's own value.
 */
static int sgx535_pds_en = 0x2a04f00f, sgx535_pds_d0 = 3, sgx535_pds_d1 = 0x3d01, sgx535_w630 = 2;
static int sgx535_arb = 0xc07c, sgx535_bank0 = -1;
extern bool pvrsgx_535_base0;
/* Apple's arrangement: all 16 directory lists on one page directory (list 15's), then a dir-cache invalidate. */
static void sgx_soft_reset_all(struct pvrsgx_device *sdev);
static bool sgx535_alllists = true;	/* Apple: all 16 dir lists on one PD (needed for the 3D) */
module_param(sgx535_alllists, bool, 0444);
extern bool pvrsgx_535_base0;
module_param_named(sgx535_base0, pvrsgx_535_base0, bool, 0444);	/* 0xca0 MEM_ARB_CONFIG (Apple 0xc07c), 0xc78 BIF_BANK0 */
module_param(sgx535_arb, int, 0444);
module_param(sgx535_bank0, int, 0444);
module_param(sgx535_pds_en, int, 0444);
module_param(sgx535_pds_d0, int, 0444);
module_param(sgx535_pds_d1, int, 0444);
module_param(sgx535_w630, int, 0444);

/* SGX535 bring-up: the core's state at a failed start, before any cleanup. */
static void dump535(struct pvrsgx_device *sdev)
{
	static const u16 r[] = { 0x000, 0x004, 0x080, 0x110, 0x118, 0x12c, 0x130, 0x13c,
		0x630, 0xa0c, 0xa48, 0xa58, 0xa68, 0xa6c, 0xa70, 0xa74, 0xab8, 0xac4, 0xac8,
		0xacc, 0xb14, 0xc00, 0xc04, 0xc08, 0xc74, 0xc78, 0xc84, 0xc70, 0xca0, 0xc0c };
	const u32 *w = sdev->fw.cpu[PVRSGX_FW_PDS0];

	for (unsigned int i = 0; i < ARRAY_SIZE(r); i += 3)
		drm_info(&sdev->base, "535 regs %03x=%08x %03x=%08x %03x=%08x\n",
			 r[i], sgx_rd(sdev, r[i]),
			 i + 1 < ARRAY_SIZE(r) ? r[i + 1] : 0, i + 1 < ARRAY_SIZE(r) ? sgx_rd(sdev, r[i + 1]) : 0,
			 i + 2 < ARRAY_SIZE(r) ? r[i + 2] : 0, i + 2 < ARRAY_SIZE(r) ? sgx_rd(sdev, r[i + 2]) : 0);
	drm_info(&sdev->base, "535 PDS0 @%08x: %08x %08x %08x %08x  %08x %08x %08x %08x  %08x %08x %08x %08x  %08x %08x\n",
		 sdev->fw.addr[PVRSGX_FW_PDS0], w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7],
		 w[8], w[9], w[10], w[11], w[12], w[13]);
	drm_info(&sdev->base, "535 ukernel @%08x kcode heap %08x kicker @%08x\n",
		 sdev->fw.addr[PVRSGX_FW_UKERNEL], (u32)pvrsgx_heaps(sdev)->kernel_code.base,
		 sdev->fw.addr[PVRSGX_FW_KICKER]);
}

/*
 * SGX535 bring-up harness: write a mode to /sys/module/powervr_sgx/parameters/kick535
 * to send a host kick now, with extras (bits): 0 clear host events, 1 re-arm the
 * event PDS enable, 2 write 0x630=2, 3 rewrite the event PDS base/data, 4 write
 * EVENT_KICK 0 first, 5 don't bump the kicker, 6 pulse 0xa74 bit 0.
 */

static int kick535_set(const char *val, const struct kernel_param *kp)
{
	struct pvrsgx_device *sdev = sdev535;
	const struct pvrsgx_core_regs *cr;
	unsigned int m;
	u32 *k;

	if (kstrtouint(val, 0, &m) || !sdev || !sdev->fw_running)
		return -ENODEV;
	cr = sdev->cr;
	k = sdev->fw.cpu[PVRSGX_FW_KICKER];
	if (m & 1) {
		sgx_wr(sdev, SGX_CR_EVENT_HOST_CLEAR, 0xffffffff);
		sgx_wr(sdev, SGX_CR_EVENT_HOST_CLEAR2, 0xffffffff);
		sgx_wr(sdev, 0x140, 0xffffffff);
	}
	if (m & 2) {
		u32 en = sgx_rd(sdev, cr->event_pds_enable);

		sgx_wr(sdev, cr->event_pds_enable, 0);
		sgx_wr(sdev, cr->event_pds_enable, en);
	}
	if (m & 4)
		sgx_wr(sdev, 0x630, 2);
	if (m & 8) {
		sgx_wr(sdev, cr->event_pds_base, event_pds_addr(sdev));
		sgx_wr(sdev, cr->event_pds_data0, 3);
		sgx_wr(sdev, cr->event_pds_data1, 0x3d01);
	}
	if (m & 128) {		/* soft-reset the cores (not the BIF), as before init */
		sgx_wr(sdev, 0x80, rst535);
		udelay(10);
		sgx_wr(sdev, 0x80, 0);
		udelay(10);
	}
	if (m & 64) {
		sgx_wr(sdev, 0xa74, sgx_rd(sdev, 0xa74) | 1);
		sgx_wr(sdev, 0xa74, sgx_rd(sdev, 0xa74) & ~1u);
	}
	if (!(m & 32))
		*k = (*k + 1) & 0xff;
	wmb();
	if (m & 16)
		sgx_wr(sdev, SGX_CR_EVENT_KICK, 0);
	sgx_wr(sdev, SGX_CR_EVENT_KICK, SGX_CR_EVENT_KICK_NOW);
	udelay(200);
	drm_info(&sdev->base, "kick535 mode %#x: kicker %u, event status %#x/%#x, BIF int %#x, a58 %#x\n",
		 m, *k, sgx_rd(sdev, SGX_CR_EVENT_STATUS), sgx_rd(sdev, SGX_CR_EVENT_STATUS2),
		 sgx_rd(sdev, SGX_CR_BIF_INT_STAT), sgx_rd(sdev, cr->event_pds_enable));
	return 0;
}

static const struct kernel_param_ops kick535_ops = { .set = kick535_set };
module_param_cb(kick535, &kick535_ops, NULL, 0200);

/* Init script part 2: the core's script, then the bases. */
static int init_script_part2(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_core_family *fam = sdev->family;
	const struct pvrsgx_heap_layout *h = pvrsgx_heaps(sdev);
	const struct pvrsgx_core_regs *cr = sdev->cr;
	struct pvrsgx_fw *f = &sdev->fw;
	int err;

	for (u32 i = 0; i < fam->num_init_regs; i++)
		sgx_wr(sdev, fam->init_regs[i].reg, fam->init_regs[i].val);
	/*
	 * Code bases 0-9 the pixel shader heap, 10-13 the vertex shader heap, 15
	 * ours. A client's PDS program can name any of them, so 14 is a second
	 * name for 0 rather than whatever it held.
	 */
	for (u32 i = 0; i < 10; i++)
		sgx_wr(sdev, use_code_base(sdev, PVRSGX_USSE_PIXEL_BASE_INDEX + i),
		       use_code_base_val(sdev, h->usse_pixel.base + (i << PVRSGX_USSE_WINDOW_LOG2),
					 USE_CODE_BASE_DM_PIXEL));
	sgx_wr(sdev, use_code_base(sdev, PVRSGX_USSE_SPARE_BASE_INDEX),
	       use_code_base_val(sdev, h->usse_pixel.base, USE_CODE_BASE_DM_PIXEL));
	for (u32 i = 0; i < 4; i++)
		sgx_wr(sdev, use_code_base(sdev, PVRSGX_USSE_VERTEX_BASE_INDEX + i),
		       use_code_base_val(sdev, h->usse_vertex.base + (i << PVRSGX_USSE_WINDOW_LOG2),
					 0));
	sgx_wr(sdev, use_code_base(sdev, PVRSGX_USSE_UKERNEL_BASE_INDEX),
	       use_code_base_val(sdev, h->kernel_code.base, USE_CODE_BASE_DM_UKERNEL));
	sgx_wr(sdev, cr->pds_exec_base, h->pds_pixel.base);
	sgx_wr_opt(sdev, cr->cr_b30, 0x100);	/* unnamed; its start value */
	sgx_wr(sdev, SGX_CR_EVENT_KICKER, f->addr[PVRSGX_FW_KICKER]);
	sgx_wr(sdev, cr->event_pds_base, event_pds_addr(sdev));
	if (pvrsgx_edm_init && pvrsgx_core_single_context(sdev->family)) {
		/* §9 event-control words for the EDM launch (edm-path.md §2). */
		sgx_wr(sdev, cr->event_pds_data0, 3);
		sgx_wr(sdev, cr->event_pds_data1, 0x00013d01);
	} else {
		sgx_wr(sdev, cr->event_pds_data0, 1);
		sgx_wr(sdev, cr->event_pds_data1, 6);
	}
	if (fam->core == 535) {
		if (sgx535_pds_d0 >= 0)
			sgx_wr(sdev, cr->event_pds_data0, sgx535_pds_d0);
		if (sgx535_pds_d1 >= 0)
			sgx_wr(sdev, cr->event_pds_data1, sgx535_pds_d1);
		if (sgx535_w630 >= 0)
			sgx_wr(sdev, 0x630, sgx535_w630);
		if (sgx535_arb >= 0)
			sgx_wr(sdev, 0xca0, sgx535_arb);
		if (sgx535_alllists) {
			u32 pd = sgx_rd(sdev, 0xc70);	/* list 15: the microkernel's */

			sgx_wr(sdev, 0xc84, pd);
			for (u32 i = 1; i < 16; i++)
				sgx_wr(sdev, 0xc34 + 4 * i, pd);
		}
		if (sgx535_bank0 >= 0)
			sgx_wr(sdev, 0xc78, sgx535_bank0);
		if (sgx535_alllists) {
			sgx_wr(sdev, 0xc00, 8);	/* BIF_CTRL: invalidate the directory cache */
			udelay(10);
			sgx_wr(sdev, 0xc00, 0);
		}
		if (pvrsgx_535_base0)	/* Apple: USE_CODE_BASE_0 = DM 3 | microkernel >> 7 */
			sgx_wr(sdev, use_code_base(sdev, 0),
			       use_code_base_val(sdev, h->kernel_code.base, USE_CODE_BASE_DM_UKERNEL));
	}
	/* Before the events are enabled, so a wrong guess starts nothing. */
	err = check_event_pds(sdev);
	if (err)
		return err;
	sgx_wr(sdev, cr->event_pds_enable,
	       fam->core == 535 && sgx535_pds_en != -1 ? (u32)sgx535_pds_en : cr->event_pds_enable_all);
	if (fam->core == 535)
		drm_info(&sdev->base, "535 start: pds base 0x%08x d0 0x%x d1 0x%x en 0x%08x 630 0x%x code15 0x%08x exec 0x%08x\n",
			 sgx_rd(sdev, cr->event_pds_base), sgx_rd(sdev, cr->event_pds_data0),
			 sgx_rd(sdev, cr->event_pds_data1), sgx_rd(sdev, cr->event_pds_enable),
			 sgx_rd(sdev, 0x630), sgx_rd(sdev, use_code_base(sdev, 15)),
			 sgx_rd(sdev, cr->pds_exec_base));
	return 0;
}

static void deinit_script(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_core_regs *cr = sdev->cr;

	sgx_wr(sdev, cr->event_pds_enable, 0);
	sgx_wr(sdev, cr->event_pds_base, 0);
	sgx_wr(sdev, cr->event_pds_data0, 0);
	sgx_wr(sdev, cr->event_pds_data1, 0);
	sgx_wr(sdev, use_code_base(sdev, PVRSGX_USSE_UKERNEL_BASE_INDEX), 0);
	sgx_wr(sdev, SGX_CR_EVENT_HOST_ENABLE, 0);
	sgx_wr(sdev, SGX_CR_EVENT_HOST_ENABLE2, 0);
	sgx_wr(sdev, SGX_CR_CLKGATECTL, 0);
	sgx_wr_opt(sdev, cr->clkgatectl2, 0);
}

/*
 * Start: clocks, init script part 1, reset, part 2, then the first event kick,
 * and the microkernel's init entry sets INIT_COMPLETE.
 */
int pvrsgx_fw_start(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_core_regs *cr = sdev->cr;
	u32 *hc = fw_words(sdev, PVRSGX_FW_HOSTCTL);
	bool first = !sdev->fw_started, was_powered = READ_ONCE(sdev->powered);
	int err;

	WRITE_ONCE(sdev->powered, true);

	/*
	 * A restart starts from a fresh image and empty arenas: the microkernel
	 * changes both as it runs, and a module reload (which recovers) is
	 * exactly this.
	 */
	if (!first) {
		sdev->fw_gen++;
		/*
		 * After a hang the clocks are on and the cores may be busy. After a
		 * clean stop (runtime suspend) they are gated and quiet already, and
		 * a register read there can hang the SoC.
		 */
		if (was_powered) {
			/* What an unload and reload (which recovers) does in between. */
			deinit_script(sdev);
			sgx_soft_reset_all(sdev);
			sgx_rd(sdev, SGX_CR_SOFT_RESET);
			/* Behind gma500 bus mastering is the display's too: leave it. */
			if (sdev->pdev)
				pci_clear_master(sdev->pdev);
			fsleep(10000);
			if (sdev->pdev)
				pci_set_master(sdev->pdev);
		}
		memset(sdev->fw.data.cpu, 0, sdev->fw.data.size);
		memset(sdev->fw.code.cpu, 0, sdev->fw.code.size);
		err = fw_build(sdev, sdev->fw.image);
		if (err)
			return err;
		/*
		 * Nothing the old run pointed at matters any more. Freeing can take
		 * locks a fence waiter holds, so the reap work does it, not a reset.
		 */
		WRITE_ONCE(sdev->restarts, sdev->restarts + 1);
		queue_work(sdev->free_wq, &sdev->reap_work);
	}
	memset(hc, 0, layout[PVRSGX_FW_HOSTCTL].size);
	hc[HOSTCTL_UK_TIMER_CLOCK] = pvrsgx_clock_hz(sdev) / UKERNEL_TIMER_HZ;
	hc[HOSTCTL_FLAGS] = HOSTCTL_HOST_BGBLOCK;
	/* The power status starts clear at every start. */
	hc[HOSTCTL_POWER_STATUS] = 0;
	pvrsgx_ccb_reset(sdev);
	ta3dctl_fill(sdev);
	/* The first command invalidates the directory cache, keeping what a reap queued. */
	mutex_lock(&sdev->ccb_lock);
	sdev->fw.cache_control |= PVRSGX_CC_INVAL_BIF_PD;
	mutex_unlock(&sdev->ccb_lock);

	/* Every unit's clock gated automatically, but the DPM's: it stays on. */
	sgx_wr(sdev, SGX_CR_CLKGATECTL,
	       (SGX_CLKG_ALL(cr->clkgatectl_units, SGX_CLKG_AUTO) & ~cr->clkgatectl_dpm) |
	       field_prep(cr->clkgatectl_dpm, SGX_CLKG_ON));
	sgx_wr_opt(sdev, cr->clkgatectl2, SGX_CLKG_ALL(cr->clkgatectl2_units, SGX_CLKG_AUTO));
	sgx_wr(sdev, cr->event_pds_enable, 0);
	sgx_wr(sdev, SGX_CR_EVENT_TIMER, 0);

	pvrsgx_reset(sdev, true);

	/*
	 * The core remembers the last kicker value it saw (a soft reset doesn't clear
	 * it), so a reload that starts from 0 again kicks with an unchanged value and
	 * is ignored: start single-kick cores from a varying value.
	 */
	*(u32 *)sdev->fw.cpu[PVRSGX_FW_KICKER] = cr->event_kick2 ? 0 : (u8)jiffies;
	err = init_script_part2(sdev);
	if (err)
		return err;

	hc[HOSTCTL_INIT_STATUS] = 0;
	/* The image and the host control block are in memory before the kick. */
	wmb();
	/* The init kick; a core with one kick register (BRN_22934) takes it there. */
	if (cr->event_kick2)
		sgx_wr(sdev, cr->event_kick2, cr->event_kick2_now);
	else {
		/*
		 * EVENT_KICK fires only when the kicker word (EVENT_KICKER) has
		 * changed: bump it first, as the CCB path does and as Apple's
		 * IMGSGX535 does before its first kick.
		 */
		*(u32 *)sdev->fw.cpu[PVRSGX_FW_KICKER] =
			(*(u32 *)sdev->fw.cpu[PVRSGX_FW_KICKER] + 1) & 0xff;
		wmb();
		sgx_wr(sdev, SGX_CR_EVENT_KICK, SGX_CR_EVENT_KICK_NOW);
	}

	if (pvrsgx_edm_init && pvrsgx_core_single_context(sdev->family)) {
		/*
		 * EDM real init (edm-path.md §2/§6): the init task runs under the §9
		 * launch, does its init, and ends. The one event entry dispatches on
		 * ui32InitStatus (0 = run init, non-zero = handlers); the microkernel
		 * normally sets it, but the host owns it here, so give the init task
		 * time to run, then the host writes INIT_COMPLETE and does NOT wait
		 * (the wait could never complete under the open model).
		 */
		msleep(20);
		if (sgx_rd(sdev, SGX_CR_BIF_INT_STAT) & cr->bif_int_stat_fault_req) {
			drm_err(&sdev->base,
				"microkernel did not start (EDM launch faulted: BIF int 0x%x fault 0x%x, event status 0x%x)\n",
				sgx_rd(sdev, SGX_CR_BIF_INT_STAT), sgx_rd(sdev, SGX_CR_BIF_FAULT),
				sgx_rd(sdev, SGX_CR_EVENT_STATUS));
			return -EIO;
		}
		WRITE_ONCE(hc[HOSTCTL_INIT_STATUS], HOSTCTL_INIT_COMPLETE);
		/* The flag is in memory before the next event dispatches on it. */
		wmb();
		drm_info(&sdev->base,
			 "EDM init: event status 0x%08x, BIF int 0x%x, timer 0x%08x\n",
			 sgx_rd(sdev, SGX_CR_EVENT_STATUS), sgx_rd(sdev, SGX_CR_BIF_INT_STAT),
			 sgx_rd(sdev, SGX_CR_EVENT_TIMER));
	} else {
		err = pvrsgx_poll(sdev, &hc[HOSTCTL_INIT_STATUS], HOSTCTL_INIT_COMPLETE,
				  HOSTCTL_INIT_COMPLETE, 500000);
		if (err) {
			drm_err(&sdev->base,
				"microkernel did not start (init status 0x%x, event status 0x%x; BIF int 0x%x fault 0x%x req 0x%x)\n",
				hc[HOSTCTL_INIT_STATUS], sgx_rd(sdev, SGX_CR_EVENT_STATUS),
				sgx_rd(sdev, SGX_CR_BIF_INT_STAT), sgx_rd(sdev, SGX_CR_BIF_FAULT),
				sgx_rd(sdev, SGX_CR_BIF_MEM_REQ_STAT));
			if (sdev->family->core == 535)
				dump535(sdev);
			return err;
		}
	}
	WRITE_ONCE(sdev->uk_lockups, 0);
	WRITE_ONCE(sdev->fw_running, true);
	if (sdev->family->core == 535)
		sdev535 = sdev;
	sdev->fw_started = true;
	if (first || sdev->reset_count != sdev->reset_logged) {
		drm_info(&sdev->base, "microkernel started%s\n", first ? "" : " again");
		sdev->reset_logged = sdev->reset_count;
	}
	return 0;
}


/*
 * Hold every unit and the BIF in reset. On the SGX535 first quiesce the bus the way Apple's
 * IMGSGX535 resetSGXBegin does (kext 0x8090342c): BIF_CTRL PAUSE, PAUSE | CLEAR_FAULT, PAUSE,
 * acknowledge the events, then wait for BIF_MEM_REQ_STAT (0xca8) to drain before SOFT_RESET.
 * Resetting with memory requests in flight hangs the A4's bus (solid blue screen).
 */
static void sgx_soft_reset_all(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_core_regs *cr = sdev->cr;

	if (sdev->family->core == 535) {
		int i;

		sgx_wr(sdev, 0xc00, 0x2);
		sgx_wr(sdev, 0xc00, 0x12);
		sgx_wr(sdev, 0xc00, 0x2);
		sgx_wr(sdev, SGX_CR_EVENT_HOST_CLEAR, sgx_rd(sdev, SGX_CR_EVENT_STATUS));
		sgx_wr(sdev, SGX_CR_EVENT_HOST_CLEAR2, sgx_rd(sdev, SGX_CR_EVENT_STATUS2));
		for (i = 0; i < 10000 && sgx_rd(sdev, 0xca8); i++)
			udelay(1);
		if (i == 10000)
			drm_warn(&sdev->base, "535 reset: memory requests did not drain (0xca8 %08x)\n",
				 sgx_rd(sdev, 0xca8));
	}
	sgx_wr(sdev, SGX_CR_SOFT_RESET, cr->soft_reset_bif | cr->soft_reset_cores);
}
/*
 * Every unit and the BIF held in reset, at once and without the microkernel:
 * no GPU memory access after this returns. For a hang, before the jobs' memory
 * can go, and when the device is lost.
 */
void pvrsgx_fw_halt(struct pvrsgx_device *sdev)
{
	sgx_soft_reset_all(sdev);
	sgx_rd(sdev, SGX_CR_SOFT_RESET);
	if (sdev->pdev)
		pci_clear_master(sdev->pdev);
}

/* Ask the microkernel to power off, then hold the cores in reset. */
void pvrsgx_fw_stop(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_core_regs *cr = sdev->cr;
	u32 *hc = fw_words(sdev, PVRSGX_FW_HOSTCTL);
	u32 data[6] = { 0, POWER_OFF };

	if (sdev->fw_running) {
		if (pvrsgx_edm_init && pvrsgx_core_single_context(sdev->family)) {
			/*
			 * EDM bring-up stop. The DDK power-off (KCMD_POWER + the
			 * POWER_STATUS poll) completes on the 530 — the microkernel is the
			 * EDM requestor, so k_power's store commits — but it then gates the
			 * clocks, and deinit_script's register writes on the gated OMAP3
			 * ti-sysc target-module bus-error (the same idle-SGX fault that
			 * blocks a cold probe), wedging the unload. So stop host-side with
			 * the clocks still up: drop power, drain the IRQ, run deinit_script,
			 * then soft-reset. (A clean power-off that re-enables the clocks
			 * before deinit_script can replace this once validated.)
			 */
			WRITE_ONCE(sdev->powered, false);
			pvrsgx_irq_sync(sdev);
			deinit_script(sdev);
			WRITE_ONCE(sdev->fw_running, false);
			sgx_soft_reset_all(sdev);
			sgx_rd(sdev, SGX_CR_SOFT_RESET);
			return;
		}
		if (pvrsgx_ccb_send(sdev, PVRSGX_KCMD_POWER, data, NULL) ||
		    pvrsgx_poll(sdev, &hc[HOSTCTL_POWER_STATUS], HOSTCTL_POWMAN_POWEROFF_COMPLETE,
				HOSTCTL_POWMAN_POWEROFF_COMPLETE, 500000))
			drm_warn(&sdev->base, "microkernel did not power off\n");
		/* Wait for the clocks to gate; the DPM's stays on. */
		for (int i = 0; i < 500; i++) {
			if (!(sgx_rd(sdev, cr->clkgatestatus) & ~cr->clkgatestatus_dpm))
				break;
			usleep_range(100, 200);
		}
		WRITE_ONCE(sdev->powered, false);
		pvrsgx_irq_sync(sdev);
		deinit_script(sdev);
		WRITE_ONCE(sdev->fw_running, false);
		sgx_soft_reset_all(sdev);
		sgx_rd(sdev, SGX_CR_SOFT_RESET);
	} else if (READ_ONCE(sdev->powered)) {
		/* A failed start: the clocks are on, the microkernel isn't. */
		WRITE_ONCE(sdev->powered, false);
		pvrsgx_irq_sync(sdev);
		deinit_script(sdev);
		sgx_soft_reset_all(sdev);
		sgx_rd(sdev, SGX_CR_SOFT_RESET);
	}
}

#if IS_ENABLED(CONFIG_DRM_POWERVR_SGX_KUNIT_TEST)
#include "tests/pvrsgx_fw_test.c"
#include "tests/pvrsgx_equiv_test.c"
#endif
