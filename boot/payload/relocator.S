@ n92 kernelcache relocator: entered by iBEC (ARM, MMU + caches off), copies the
@ table's pieces from wherever this segment landed to their fixed addresses
@ (backwards when dst > src, overlap-safe), then jumps to the T4 stub.
	.arm
	.global _start
_start:
.Lbase:					@ local: "adr rX, _start" (global) assembled as pc-8 = itself -> every
					@ copy came from +offset (the bug behind all PC-less hangs, 2026-12-07)
	cpsid	if
	@ 2026-12-07: standard ARM Linux boot state, whatever iBEC left: if the MMU or the
	@ D-cache is on, clean+invalidate the D-cache (v7 set/way, arch/arm/mm/cache-v7.S) and
	@ turn MMU/caches off (iBoot maps its RAM 1:1, so execution continues in place)
	mrc	p15, 0, r6, c1, c0, 0		@ r6 = SCTLR at entry (kept, recorded below)
	tst	r6, #0x5
	beq	9f
	dmb
	mrc	p15, 1, r0, c0, c0, 1		@ clidr
	ands	r3, r0, #0x7000000
	mov	r3, r3, lsr #23
	beq	8f
	mov	r10, #0
11:	add	r2, r10, r10, lsr #1
	mov	r1, r0, lsr r2
	and	r1, r1, #7
	cmp	r1, #2
	blt	14f
	mcr	p15, 2, r10, c0, c0, 0
	isb
	mrc	p15, 1, r1, c0, c0, 0
	and	r2, r1, #7
	add	r2, r2, #4
	ldr	r4, =0x3ff
	ands	r4, r4, r1, lsr #3
	clz	r5, r4
	ldr	r7, =0x7fff
	ands	r7, r7, r1, lsr #13
12:	mov	r9, r4
13:	orr	r11, r10, r9, lsl r5
	orr	r11, r11, r7, lsl r2
	mcr	p15, 0, r11, c7, c14, 2
	subs	r9, r9, #1
	bge	13b
	subs	r7, r7, #1
	bge	12b
14:	add	r10, r10, #2
	cmp	r3, r10
	bgt	11b
8:	mov	r10, #0
	mcr	p15, 2, r10, c0, c0, 0
	dsb
	isb
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #0x1000			@ I off
	bic	r0, r0, #0x0005			@ M, C off
	mcr	p15, 0, r0, c1, c0, 0
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0		@ invalidate I-cache
	mcr	p15, 0, r0, c8, c7, 0		@ invalidate TLBs
	dsb
	isb
9:
	@ breadcrumbs at PA 0x46000000 (read after DFU via openiBoot): +0 'RLC1', +4 what the high
	@ alias sees after writing 0xA5A55A5A through the LOW alias 0x06000008, +8 'RLC2' before the stub
	ldr	r0, =0x46000000
	ldr	r1, =0x31434c52
	str	r1, [r0]
	ldr	r2, =0x06000008
	ldr	r3, =0xA5A55A5A
	str	r3, [r2]
	ldr	r1, =0x46000008
	ldr	r1, [r1]
	str	r1, [r0, #4]
	mov	r1, #0x10		@ +12 progress: 0x10 before the display writes
	str	r1, [r0, #12]
	@ (2026-12-07: the display register writes + blue fill were here; the relocator hung
	@  between 'RLC1' and the copies -> removed: the kernel's t4fb scanout detection does it)
	ldr	r0, =0x46000000		@ 0x22: blue fill done
	mov	r1, #0x22
	str	r1, [r0, #12]
	adr	r4, .Lbase
	adr	r5, table
1:	ldr	r0, =0x46000000		@ 0x30 + entry: about to copy table entry
	ldr	r1, [r0, #12]
	add	r1, r1, #1
	str	r1, [r0, #12]
	str	r4, [r0, #16]		@ +16: where the relocator landed
	ldmia	r5!, {r0, r1, r2}
	cmp	r2, #0
	beq	3f
	add	r0, r0, r4
	cmp	r1, r0
	bls	4f
	add	r0, r0, r2
	add	r1, r1, r2
2:	ldr	r3, [r0, #-4]!
	str	r3, [r1, #-4]!
	subs	r2, r2, #4
	bne	2b
	b	1b
4:	ldr	r3, [r0], #4
	str	r3, [r1], #4
	subs	r2, r2, #4
	bne	4b
	b	1b
3:	ldr	r0, =0x46000000
	ldr	r1, =0x32434c52		@ +8 'RLC2': copies done
	str	r1, [r0, #8]
	@ 2026-12-07: no T4 stub on this path (it stopped before its record, the kernel never ran):
	@ like the 4S bundle, enter the kernel from here.  ATAGs were copied to 0x1000 by the table.
	ldr	r1, =@@ZIMAGE@@		@ +20 / +24: zImage words as the kernel will see them
	ldr	r1, [r1]
	str	r1, [r0, #20]
	ldr	r1, =@@ZIMAGE24@@
	ldr	r1, [r1]
	str	r1, [r0, #24]
	ldr	r1, =0x33434c52		@ +28 'RLC3': entering the kernel
	str	r1, [r0, #28]
	str	r6, [r0, #44]		@ +44: SCTLR as iBEC left it
	@ read-back calibration: CTLA inside the kernel's __log_buf (BSS, cleared if the kernel runs),
	@ CTLB at 0x500000 (past BSS), CTLC at +0x100 here
	ldr	r1, =0x0032a760
	ldr	r2, =0x414c5443
	str	r2, [r1]
	ldr	r1, =0x00500000
	ldr	r2, =0x424c5443
	str	r2, [r1]
	ldr	r2, =0x434c5443
	str	r2, [r0, #0x100]
	mov	r0, #0
	ldr	r1, =3564		@ machine type (the stub's)
	mov	r2, #0x1000		@ ATAGs (0x1000: past this code, below the kernel at 0x8000)
	ldr	pc, =@@ZIMAGE@@		@ standard zImage: entry at +0, MMU off, r0=0 r1=mach r2=atags
	.ltorg
	.align 2
table:
@@TABLE@@
