// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * The PDS programs that enter the microkernel, assembled at load.
 */

#include <drm/drm_print.h>
#include "pvrsgx_device.h"
#include "pvrsgx_fw.h"
#include "pvrsgx_pds.h"

/*
 * DOUTU word 0 for microkernel code at device address a: code base 15 plus the
 * 512 KiB segment, then the offset in the segment in 8-byte instructions, << 4.
 * Bit 27 is set on every microkernel entry.
 */
u32 pvrsgx_doutu(u32 kcode, u32 a)
{
	u32 off = a - kcode, seg = off >> 19;

	return ((seg + 15) & 15) | 0x8000000 | (((off - (seg << 19)) * 2) & 0x3ffff0);
}

void pvrsgx_pds_ds(struct pvrsgx_pds *p, unsigned int r, u32 v)
{
	unsigned int k = r & 0x3f;

	p->w[(k >> 1) * 4 + (r >= 0x40 ? 2 : 0) + (k & 1)] = v;
}

static void pds_emit(struct pvrsgx_pds *p, u32 i)
{
	p->w[p->data + p->pc++] = i;
}

static unsigned int ds0w(unsigned int r)
{
	return r >= 0x80 ? r - 0x40 : r;
}

/* MOVS: four words from one DS0 pair and one DS1 pair to a DOUT destination. */
void pvrsgx_pds_movs(struct pvrsgx_pds *p, unsigned int dest, unsigned int a,
		     unsigned int b, unsigned int c, unsigned int d)
{
	unsigned int src[4] = { a, b, c, d }, r1 = 0, r2 = 0, sel = 0;

	for (int i = 0; i < 4; i++) {
		unsigned int s;

		if (src[i] >= 0x40 && src[i] < 0x80) {
			r2 = (src[i] - 0x40) >> 1;
			s = 2 + (src[i] & 1);
		} else {
			r1 = ds0w(src[i]) >> 1;
			s = ds0w(src[i]) & 1;
		}
		sel |= s << (11 - 2 * i);
	}
	pds_emit(p, (u32)PDS_CC_ALWAYS << 24 | r1 << 18 | r2 << 13 | sel | dest);
}

void pvrsgx_pds_halt(struct pvrsgx_pds *p)
{
	pds_emit(p, 0xaf000000u);
}

struct pvrsgx_pds pvrsgx_pds_prog(struct pvrsgx_device *sdev, enum pvrsgx_fw_buf b,
				  unsigned int data)
{
	return (struct pvrsgx_pds){ sdev->fw.cpu[b], data, 0 };
}

/*
 * SGX535 (and the SGX530's EDM launch) DOUTU word 0, from Apple's IMGSGX535 driver:
 * code base index in b0-3, offset bits 18:15 in b4-7, offset bits 14:4 in b8-18,
 * and b21 (the EDM requestor flag). Offset 0 on base 15 = 0x0020000f.
 */
bool pvrsgx_535_base0;	/* microkernel in code base 0, as Apple's (set from pvrsgx_fw.c) */

static u32 doutu_535(u32 kcode, u32 a)
{
	u32 off = a - kcode;

	return (pvrsgx_535_base0 ? 0 : PVRSGX_USSE_UKERNEL_BASE_INDEX) |
	       ((off >> 11) & 0xf0) | ((off << 4) & 0x7ff00) | 0x200000;
}

/* Start the microkernel at offset e: DOUTU with word 1 = 2. */
void pvrsgx_pds_entry(struct pvrsgx_device *sdev, enum pvrsgx_fw_buf b, u32 e)
{
	struct pvrsgx_pds p = pvrsgx_pds_prog(sdev, b, 4);
	bool c535 = sdev->family->core == 535;
	u32 doutu = (c535 ? doutu_535 : pvrsgx_doutu)(pvrsgx_heaps(sdev)->kernel_code.base,
						      sdev->fw.addr[PVRSGX_FW_UKERNEL] + e);

	if (c535) {
		/*
		 * Apple's IMGSGX535 entry program: DOUTU word 0 in DS0[0], 0x04000000 in
		 * DS0[1], 1 in DS1[0] at word 8 (an 8-word data interleave), then
		 * MOVS->DOUTU, HALT after the 12 data words. Each 535 entry has a
		 * 64-byte slot (pvrsgx_fw.c), so the 56-byte program doesn't overrun.
		 */
		p = pvrsgx_pds_prog(sdev, b, 12);
		p.w[0] = doutu;
		p.w[1] = 0x04000000;
		p.w[8] = 0x00000001;
		pvrsgx_pds_movs(&p, PDS_DOUTU, PDS_D0(0), PDS_D0(1), PDS_D1(0), PDS_D0(0));
		pvrsgx_pds_halt(&p);
		drm_info(&sdev->base, "535 PDS%u entry 0x%x doutu 0x%08x\n", b - PVRSGX_FW_PDS0, e, doutu);
		return;
	}

	if (b == PVRSGX_FW_PDS0 && pvrsgx_edm_init &&
	    pvrsgx_core_single_context(sdev->family)) {
		/*
		 * EDM launch (edm-path.md §2): the §9 bare-DOUTU event program — the
		 * three fixed DOUTU words in an 8-word data interleave (code base 15 |
		 * bit 21, so the task runs with data-master 3 as the EDM requestor;
		 * offset 0), one MOVS->DOUTU, HALT. This is the launch that makes the
		 * microkernel's stores commit under EDMPROTECT; it starts the
		 * init/event entry at offset 0.
		 */
		p = pvrsgx_pds_prog(sdev, b, 12);
		p.w[0] = 0x0020000f;	/* DS0[0]: code base 15, bit 21, no temps */
		p.w[1] = 0x04000000;	/* DS0[1] */
		p.w[8] = 0x00000001;	/* DS1[0]: DOUTU word 2 */
		pvrsgx_pds_movs(&p, PDS_DOUTU, PDS_D0(0), PDS_D0(1), PDS_D1(0), PDS_D0(0));
		pvrsgx_pds_halt(&p);
		return;
	}

	if (sdev->family->features & PVRSGX_FEATURE_PDS_DATA_INTERLEAVE_2DWORDS) {
		pvrsgx_pds_ds(&p, PDS_D0(0), doutu);
		pvrsgx_pds_ds(&p, PDS_D0(1), 2);
		pvrsgx_pds_movs(&p, PDS_DOUTU, PDS_D0(0), PDS_D0(1), PDS_D1(0), PDS_D0(0));
	} else {
		/*
		 * Whether the data store interleaves one word at a time is unknown:
		 * the memory row [doutu, 0, 0, 2] gives DOUTU (doutu, 2, 0)
		 * under either layout.
		 */
		pvrsgx_pds_ds(&p, PDS_D0(0), doutu);
		pvrsgx_pds_ds(&p, PDS_D0(1), 0);
		pvrsgx_pds_ds(&p, PDS_D1(0), 0);
		pvrsgx_pds_ds(&p, PDS_D1(1), 2);
		pvrsgx_pds_movs(&p, PDS_DOUTU, PDS_D0(0), PDS_D1(1), PDS_D0(1), PDS_D0(0));
	}
	pvrsgx_pds_halt(&p);
}

