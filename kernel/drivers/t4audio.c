// SPDX-License-Identifier: GPL-2.0
/*
 * t4audio: iPhone 4 (n90/n92, Apple A4 = S5L8930) I2S0 playback for mainline Linux.
 *
 * Port of the iDroid 3.0 drivers/char/t4-audio.c that plays music on Android ICS
 * (reference/ics-idroid-2026-12-14), plus an ALSA PCM front end on the same engine.
 *
 * Engine: a high-resolution timer (hardirq) tops the 16-entry I2S0 TX FIFO up every
 * period_us from either
 *   - /dev/t4audio (misc): write() S16LE stereo 44.1 kHz, 0.74 s ring, read() = stats
 *     (same interface as the iDroid driver: the ICS/KK init scripts and HAL use it), or
 *   - ALSA card "t4audio", PCM 0 playback (S16_LE, 2 ch, 44100 Hz only; tinyalsa/aplay).
 * The two front ends are mutually exclusive (the second opener gets -EBUSY).
 * Each 44.1 kHz frame is ONE packed FIFO word (L << 16 | R) with TXCON 0x03000001.
 *
 * NOT done here (userspace t4-beep INITONLY does it, see sound/mainline/README.md):
 * NCO0 = 1.4112 MHz (I2S0 BCLK + codec MCLK), I2S0 clock gate 0x21, codec reset GPIO,
 * CS42L61 register table over I2C0 (shared with the PMU: userspace flock), I2S0 start.
 * This module only touches I2S0 TXCOM/TXFIFO/STATUS and reads one PMGR gate register.
 *
 * Future (b): replace the hrtimer PIO with CDMA (pid 0x1a, fifo 0x84500410) once I2S DMA
 * requests are understood; the ALSA PCM ops below then map 1:1 onto a dmaengine PCM.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/delay.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/initval.h>

#define I2S0_PA		0x84500400
#define I2S_TXCOM	0x08
#define I2S_TXFIFO	0x10
#define I2S_STATUS	0x3c
#define FIFO_LEVEL(st)	(((st) >> 7) & 0x1f)	/* really 4 bits: 16 entries read as 0 */

#define PMGR_GATE21_PA	0xBF101094		/* I2S0 clock gate (kernel idx 0x21): 0x200 off, 0x2FF on */

/*
 * CDMA engine (2026-12-15, from the iOS 5.1.1 AppleCDMA + AppleSamsungI2S kexts): the DT i2s0 dma-channels
 * entry { 0x1a, 0x84500410, 0x40004, 4 } = CDMA channel 0x1a (registers at 0x87000000 + (0x1a << 12)),
 * FIFO, burst 4 | width 4, request line 4. DCR = 0x80 | line << 16 | burst 0x20 | width 0x8 | to-device 2,
 * size register 0, start CSR 0x19; I2S0 TXCOM 0xE (transmit + enable + DMA request). A circular chain of
 * DSEGS descriptors over a coherent buffer plays forever; a slow timer reads the channel's current address
 * and keeps dma_lead_us of audio written ahead (silence when there is none).
 */
#define CDMA_PA		0x87000000
#define I2S0_DMA_CH	0x1a
#define CDMA_DCR	0x000400aa
#define DSEG_WORDS	512			/* 11.6 ms a descriptor */
#define DSEGS		16
#define DRING_WORDS	(DSEG_WORDS * DSEGS)	/* 186 ms; power of two */
#define DRING_MASK	(DRING_WORDS - 1)

static bool dma = true;
module_param(dma, bool, 0444);
MODULE_PARM_DESC(dma, "feed I2S0 by CDMA channel 0x1a (default 1); 0 = hrtimer PIO");
static int dma_tick_us = 5000;
module_param(dma_tick_us, int, 0644);
MODULE_PARM_DESC(dma_tick_us, "CDMA mode: refill timer period in us (default 5000)");
static int dma_lead_us = 30000;
module_param(dma_lead_us, int, 0644);
MODULE_PARM_DESC(dma_lead_us, "CDMA mode: audio kept written ahead of the DMA in us (default 30000)");

#define RING_WORDS	32768			/* 0.74 s at 44.1 kHz; power of two */
#define RING_MASK	(RING_WORDS - 1)

static int period_us = 80;		/* user-tuned on ICS 2026-11-29 (150 us starved the FIFO); 2026-12-15: 200 us = +35% game fps but audibly scratchy -> reverted. Real fix = CDMA */
module_param(period_us, int, 0644);
MODULE_PARM_DESC(period_us, "FIFO refill timer period in us (default 80)");
static int fifo_target = 15;		/* fill level; the status level field is 4 bits -> keep <= 15 */
module_param(fifo_target, int, 0644);
MODULE_PARM_DESC(fifo_target, "TX FIFO fill target, 1..15 (default 15)");
static int max_queue = RING_WORDS - 512;
module_param(max_queue, int, 0644);
MODULE_PARM_DESC(max_queue, "/dev/t4audio: max frames queued before write() blocks (latency), 1024..32256");
static bool check_gate = true;
module_param(check_gate, bool, 0644);
MODULE_PARM_DESC(check_gate, "refuse to start unless the I2S0 clock gate is on (t4-beep init done)");
static bool alsa = true;
module_param(alsa, bool, 0444);
MODULE_PARM_DESC(alsa, "register the ALSA card t4audio (default 1)");

static void __iomem *i2s;
static void __iomem *gate21;
static struct platform_device *t4a_pdev;
static struct snd_card *t4a_card;

/* ---- engine state (UP Cortex-A8, but locked anyway: the timer runs in hardirq) ---- */
enum { OWN_NONE, OWN_MISC, OWN_PCM };
static DEFINE_SPINLOCK(eng_lock);
static int owner;			/* OWN_* */
static int misc_writers;
static bool running;			/* hrtimer armed */
static struct hrtimer t4a_timer;

static void __iomem *cdma_glob, *cdma_ch;
struct t4a_seg { u32 next, flags, addr, len, iv[4]; };
static struct t4a_seg *dsegs;
static u32 *dring;
static dma_addr_t dsegs_pa, dring_pa;
static unsigned int d_last;		/* channel position (word index) at the last tick */
static unsigned int d_played, d_filled, d_data_end;	/* free-running word counters */
static unsigned long st_dma_starts, st_dma_stalls;

static u32 *ring;
static unsigned int r_head, r_tail;	/* head: writer, tail: timer */
static DEFINE_MUTEX(t4a_wlock);
static DECLARE_WAIT_QUEUE_HEAD(t4a_wq);

static struct snd_pcm_substream *pcm_sub;
static bool pcm_active;
static unsigned int pcm_pos;		/* frames into the buffer */
static unsigned int pcm_acc;		/* frames since the last period boundary */

/* stats */
static unsigned long st_frames, st_underruns, st_ticks, st_starved, st_pcm_frames, st_periods, st_gate_refused;
static s64 st_last_ns, st_max_gap_ns;
static unsigned long st_gap_hist[6];	/* <150us, <300, <600, <1ms, <5ms, >=5ms */

static unsigned int ring_used(void) { return r_head - r_tail; }
static unsigned int queue_cap(void) { return clamp(max_queue, 1024, RING_WORDS - 512); }

static bool gate_ok(void)
{
	u32 v;

	if (!check_gate)
		return true;
	v = readl(gate21);
	if ((v & 0xf0) == 0xf0)
		return true;
	st_gate_refused++;
	pr_warn_ratelimited("t4audio: I2S0 clock gate off (0x%08x): run t4-audio-init (t4-beep INITONLY) first\n", v);
	return false;
}

static inline u32 pack(u32 w)
{
	return (w << 16) | (w >> 16);	/* LE frame (low half = L) -> FIFO word L << 16 | R */
}


/* ---- CDMA engine ---------------------------------------------------------------- */
static unsigned int dma_hw_idx(void)
{
	u32 a = readl(cdma_ch + 0x10);		/* current data address */

	if (a < dring_pa || a >= dring_pa + DRING_WORDS * 4)
		return d_last;
	return ((a - dring_pa) >> 2) & DRING_MASK;
}

/* the next real word for the DMA ring from the active front end; call with eng_lock held */
static bool src_next(u32 *w, struct snd_pcm_substream **elapsed)
{
	if (owner == OWN_PCM && pcm_active && pcm_sub) {
		struct snd_pcm_runtime *rt = pcm_sub->runtime;

		*w = pack(((const u32 *)rt->dma_area)[pcm_pos]);
		if (++pcm_pos >= rt->buffer_size)
			pcm_pos = 0;
		st_pcm_frames++;
		if (++pcm_acc >= rt->period_size) {
			pcm_acc = 0;
			st_periods++;
			*elapsed = pcm_sub;
		}
		return true;
	}
	if (owner == OWN_MISC && r_tail != r_head) {
		*w = ring[r_tail & RING_MASK];
		r_tail++;
		st_frames++;
		return true;
	}
	return false;
}

/* write ahead of the DMA up to the lead (never into the descriptor it is reading); eng_lock held */
static void dma_fill(struct snd_pcm_substream **elapsed)
{
	unsigned int lead = clamp(dma_lead_us, 2000, 150000) * 441 / 10000;
	unsigned int target = d_played + min(lead, (unsigned int)(DRING_WORDS - 2 * DSEG_WORDS));
	u32 w;

	while ((int)(target - d_filled) > 0) {
		if (src_next(&w, elapsed))
			d_data_end = d_filled + 1;
		else
			w = 0;			/* silence until data comes */
		dring[d_filled & DRING_MASK] = w;
		d_filled++;
	}
	wmb();
}

static void dma_stop_locked(void)
{
	int i;

	writel(2, cdma_ch + 0x0);		/* abort */
	for (i = 0; i < 100 && ((readl(cdma_ch + 0x0) >> 16) & 3) == 1; i++)
		udelay(10);
	writel(0xC, i2s + I2S_TXCOM);		/* back to plain TX (PIO idle state) */
}

static void dma_start_locked(void)
{
	struct snd_pcm_substream *elapsed = NULL;

	d_last = 0;
	d_played = d_filled = d_data_end = 0;
	dma_fill(&elapsed);			/* (a period this early is reported on the first tick) */
	if (!(readl(cdma_glob + 0x10) & BIT(I2S0_DMA_CH)))
		writel(BIT(I2S0_DMA_CH), cdma_glob + 0x0);	/* clock the channel */
	writel(2, cdma_ch + 0x0);
	writel(CDMA_DCR, cdma_ch + 0x4);
	writel(I2S0_PA + I2S_TXFIFO, cdma_ch + 0x8);
	writel(dsegs_pa, cdma_ch + 0x14);
	writel(0, cdma_ch + 0xc);
	writel(0x19, cdma_ch + 0x0);		/* go (AppleCDMA) */
	writel(0xE, i2s + I2S_TXCOM);		/* TX + DMA requests */
	st_dma_starts++;
}

static enum hrtimer_restart t4a_dma_tick(struct hrtimer *t)
{
	struct snd_pcm_substream *elapsed = NULL;
	unsigned long flags;
	unsigned int idx, adv;
	bool keep;

	spin_lock_irqsave(&eng_lock, flags);
	st_ticks++;
	idx = dma_hw_idx();
	adv = (idx - d_last) & DRING_MASK;
	d_last = idx;
	if (!adv && d_played != d_filled)
		st_dma_stalls++;
	d_played += adv;
	if ((int)(d_filled - d_played) < 0) {	/* the DMA overtook us: it played stale words */
		st_underruns++;
		d_filled = d_played;
	}
	dma_fill(&elapsed);
	if (owner == OWN_MISC && ring_used() < queue_cap() / 2)
		wake_up_interruptible(&t4a_wq);
	if (owner == OWN_PCM)
		keep = pcm_active;
	else
		keep = owner == OWN_MISC && (r_tail != r_head || (int)(d_data_end - d_played) > 0);
	if (!keep) {
		dma_stop_locked();
		running = false;
		if (owner == OWN_MISC && !misc_writers)
			owner = OWN_NONE;
	}
	spin_unlock_irqrestore(&eng_lock, flags);

	if (elapsed)
		snd_pcm_period_elapsed(elapsed);
	if (!keep)
		return HRTIMER_NORESTART;
	hrtimer_forward_now(t, ns_to_ktime((u64)clamp(dma_tick_us, 1000, 20000) * 1000));
	return HRTIMER_RESTART;
}

static enum hrtimer_restart t4a_pio_tick(struct hrtimer *t)
{
	struct snd_pcm_substream *elapsed = NULL;
	u32 lvl = FIFO_LEVEL(readl(i2s + I2S_STATUS));
	int n = 0, tgt = clamp(fifo_target, 1, 15);
	bool keep = false;
	s64 now, gap;
	unsigned long flags;

	spin_lock_irqsave(&eng_lock, flags);
	st_ticks++;
	now = ktime_to_ns(ktime_get());
	gap = st_last_ns ? now - st_last_ns : 0;
	if (gap > st_max_gap_ns)
		st_max_gap_ns = gap;
	if (st_last_ns)
		st_gap_hist[gap < 150000 ? 0 : gap < 300000 ? 1 : gap < 600000 ? 2 :
			    gap < 1000000 ? 3 : gap < 5000000 ? 4 : 5]++;
	st_last_ns = now;
	if (lvl > 15)
		lvl = 15;

	if (owner == OWN_PCM && pcm_active && pcm_sub) {
		struct snd_pcm_runtime *rt = pcm_sub->runtime;
		const u32 *buf = (const u32 *)rt->dma_area;

		if (lvl == 0)
			st_starved++;
		while (lvl + n < tgt && n < 16) {
			writel(pack(buf[pcm_pos]), i2s + I2S_TXFIFO);
			if (++pcm_pos >= rt->buffer_size)
				pcm_pos = 0;
			n++;
		}
		st_pcm_frames += n;
		pcm_acc += n;
		if (pcm_acc >= rt->period_size) {
			pcm_acc %= rt->period_size;
			st_periods++;
			elapsed = pcm_sub;
		}
		keep = true;
	} else if (owner == OWN_MISC) {
		if (lvl == 0 && r_tail != r_head)
			st_starved++;
		while (lvl + n < tgt && n < 16) {	/* hard cap: never spin in hardirq if the I2S stalls */
			if (r_tail == r_head) {
				if (lvl + n < 2)
					st_underruns++;
				break;
			}
			writel(ring[r_tail & RING_MASK], i2s + I2S_TXFIFO);
			r_tail++;
			n++;
		}
		st_frames += n;
		if (ring_used() < queue_cap() / 2)
			wake_up_interruptible(&t4a_wq);
		keep = !(r_tail == r_head && lvl + n == 0);	/* drained: stop until the next write */
		if (!keep && !misc_writers)
			owner = OWN_NONE;
	}

	if (!keep) {
		running = false;
		st_last_ns = 0;
	}
	spin_unlock_irqrestore(&eng_lock, flags);

	if (elapsed)
		snd_pcm_period_elapsed(elapsed);	/* may call trigger(STOP): takes eng_lock itself */
	if (!keep)
		return HRTIMER_NORESTART;
	hrtimer_forward_now(t, ns_to_ktime((u64)clamp(period_us, 20, 2000) * 1000));
	return HRTIMER_RESTART;
}

static enum hrtimer_restart t4a_tick(struct hrtimer *t)
{
	if (dma && dring)
		return t4a_dma_tick(t);
	return t4a_pio_tick(t);
}

/* call with eng_lock held */
static void t4a_kick_locked(void)
{
	if (running)
		return;
	running = true;
	if (dma && dring) {
		dma_start_locked();
		hrtimer_start(&t4a_timer, ns_to_ktime((u64)clamp(dma_tick_us, 1000, 20000) * 1000),
			      HRTIMER_MODE_REL);
		return;
	}
	writel(0xC, i2s + I2S_TXCOM);	/* TX running (as left by t4-audio-init) */
	hrtimer_start(&t4a_timer, ns_to_ktime((u64)clamp(period_us, 20, 2000) * 1000),
		      HRTIMER_MODE_REL);
}

/* ---- /dev/t4audio ------------------------------------------------------------- */
static int t4a_open(struct inode *ino, struct file *f)
{
	unsigned long flags;
	int ret = 0;

	if (!(f->f_mode & FMODE_WRITE))
		return 0;			/* read-only open = stats */
	spin_lock_irqsave(&eng_lock, flags);
	if (owner == OWN_PCM) {
		ret = -EBUSY;
	} else {
		owner = OWN_MISC;
		misc_writers++;
	}
	spin_unlock_irqrestore(&eng_lock, flags);
	return ret;
}

static int t4a_release(struct inode *ino, struct file *f)
{
	unsigned long flags;

	if (!(f->f_mode & FMODE_WRITE))
		return 0;
	spin_lock_irqsave(&eng_lock, flags);
	if (--misc_writers == 0 && !running)
		owner = OWN_NONE;		/* otherwise the timer drops it once drained */
	spin_unlock_irqrestore(&eng_lock, flags);
	return 0;
}

static ssize_t t4a_write(struct file *f, const char __user *ubuf, size_t len, loff_t *off)
{
	static u32 tmp[512];
	size_t done = 0;
	unsigned long flags;
	unsigned int cap = queue_cap();

	len &= ~3;
	if (!len)
		return 0;
	if (!gate_ok())
		return -EIO;
	mutex_lock(&t4a_wlock);
	while (done < len) {
		size_t n, i, room;

		if (wait_event_interruptible(t4a_wq, ring_used() < cap)) {
			mutex_unlock(&t4a_wlock);
			return done ? done : -ERESTARTSYS;
		}
		room = (size_t)(cap - ring_used()) * 4;
		n = min3(room, len - done, sizeof(tmp));
		if (copy_from_user(tmp, ubuf + done, n)) {
			mutex_unlock(&t4a_wlock);
			return done ? done : -EFAULT;
		}
		for (i = 0; i < n / 4; i++)
			ring[(r_head + i) & RING_MASK] = pack(tmp[i]);
		wmb();
		spin_lock_irqsave(&eng_lock, flags);
		r_head += n / 4;
		t4a_kick_locked();
		spin_unlock_irqrestore(&eng_lock, flags);
		done += n;
	}
	mutex_unlock(&t4a_wlock);
	return done;
}

static ssize_t t4a_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	static const char *const own[] = { "none", "misc", "pcm" };
	char s[768];
	int n = scnprintf(s, sizeof(s),
		"frames %lu underruns %lu ticks %lu queued %u running %d period %dus target %d\n"
		"starved %lu maxgap %lldus gaps <150us %lu <300 %lu <600 %lu <1ms %lu <5ms %lu >=5ms %lu\n"
		"owner %s pcm_frames %lu periods %lu gate 0x%08x gate_refused %lu hres_ns %u max_queue %d\n"
		"engine %s dma_starts %lu dma_stalls %lu played %u filled %u tick %dus lead %dus\n",
		st_frames, st_underruns, st_ticks, ring_used(), running, period_us, fifo_target,
		st_starved, (long long)div_s64(st_max_gap_ns, 1000), st_gap_hist[0], st_gap_hist[1],
		st_gap_hist[2], st_gap_hist[3], st_gap_hist[4], st_gap_hist[5],
		own[owner], st_pcm_frames, st_periods, readl(gate21), st_gate_refused,
		hrtimer_resolution, max_queue, dma && dring ? "cdma" : "pio", st_dma_starts, st_dma_stalls,
		d_played, d_filled, dma_tick_us, dma_lead_us);

	return simple_read_from_buffer(ubuf, len, off, s, n);
}

static const struct file_operations t4a_fops = {
	.owner = THIS_MODULE,
	.open = t4a_open,
	.release = t4a_release,
	.write = t4a_write,
	.read = t4a_read,
	.llseek = noop_llseek,
};

static struct miscdevice t4a_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "t4audio",
	.fops = &t4a_fops,
	.mode = 0666,
};

/* ---- ALSA PCM ------------------------------------------------------------------ */
static const struct snd_pcm_hardware t4a_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID |
		SNDRV_PCM_INFO_BLOCK_TRANSFER | SNDRV_PCM_INFO_PAUSE,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_44100,
	.rate_min = 44100,
	.rate_max = 44100,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = 128 * 1024,
	.period_bytes_min = 256 * 4,
	.period_bytes_max = 64 * 1024,
	.periods_min = 2,
	.periods_max = 64,
};

static int t4a_pcm_open(struct snd_pcm_substream *sub)
{
	unsigned long flags;
	int ret = 0;

	if (!gate_ok())
		return -EIO;
	spin_lock_irqsave(&eng_lock, flags);
	if (owner != OWN_NONE)
		ret = -EBUSY;
	else
		owner = OWN_PCM;
	spin_unlock_irqrestore(&eng_lock, flags);
	if (ret)
		return ret;
	sub->runtime->hw = t4a_hw;
	return 0;
}

static int t4a_pcm_close(struct snd_pcm_substream *sub)
{
	unsigned long flags;

	spin_lock_irqsave(&eng_lock, flags);
	pcm_active = false;
	pcm_sub = NULL;
	owner = OWN_NONE;
	spin_unlock_irqrestore(&eng_lock, flags);
	return 0;
}

static int t4a_pcm_prepare(struct snd_pcm_substream *sub)
{
	unsigned long flags;

	spin_lock_irqsave(&eng_lock, flags);
	pcm_pos = 0;
	pcm_acc = 0;
	pcm_sub = sub;
	spin_unlock_irqrestore(&eng_lock, flags);
	return 0;
}

static int t4a_pcm_trigger(struct snd_pcm_substream *sub, int cmd)
{
	unsigned long flags;

	spin_lock_irqsave(&eng_lock, flags);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
	case SNDRV_PCM_TRIGGER_RESUME:
		pcm_sub = sub;
		pcm_active = true;
		t4a_kick_locked();
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		pcm_active = false;		/* the timer stops itself on its next tick */
		break;
	default:
		spin_unlock_irqrestore(&eng_lock, flags);
		return -EINVAL;
	}
	spin_unlock_irqrestore(&eng_lock, flags);
	return 0;
}

static snd_pcm_uframes_t t4a_pcm_pointer(struct snd_pcm_substream *sub)
{
	return READ_ONCE(pcm_pos);
}

static const struct snd_pcm_ops t4a_pcm_ops = {
	.open = t4a_pcm_open,
	.close = t4a_pcm_close,
	.prepare = t4a_pcm_prepare,
	.trigger = t4a_pcm_trigger,
	.pointer = t4a_pcm_pointer,
};

static int t4a_alsa_init(void)
{
	struct snd_card *card;
	struct snd_pcm *pcm;
	int ret;

	t4a_pdev = platform_device_register_simple("t4audio", -1, NULL, 0);
	if (IS_ERR(t4a_pdev)) {
		ret = PTR_ERR(t4a_pdev);
		t4a_pdev = NULL;
		return ret;
	}
	ret = snd_card_new(&t4a_pdev->dev, SNDRV_DEFAULT_IDX1, "t4audio", THIS_MODULE, 0, &card);
	if (ret)
		goto err_pdev;
	strscpy(card->driver, "t4audio", sizeof(card->driver));
	strscpy(card->shortname, "iPhone 4 I2S0", sizeof(card->shortname));
	strscpy(card->longname, "iPhone 4 CS42L61 via A4 I2S0 (hrtimer PIO)", sizeof(card->longname));
	ret = snd_pcm_new(card, "t4audio", 0, 1, 0, &pcm);
	if (ret)
		goto err_card;
	strscpy(pcm->name, "t4audio I2S0", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &t4a_pcm_ops);
	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL, 0, 0);
	ret = snd_card_register(card);
	if (ret)
		goto err_card;
	t4a_card = card;
	return 0;
err_card:
	snd_card_free(card);
err_pdev:
	platform_device_unregister(t4a_pdev);
	t4a_pdev = NULL;
	return ret;
}

/* ---- module ---------------------------------------------------------------------- */
static int __init t4a_init(void)
{
	int ret;

	if (!of_machine_is_compatible("samsung,s5l8930"))
		return -ENODEV;
	i2s = ioremap(I2S0_PA, 0x1000);
	gate21 = ioremap(PMGR_GATE21_PA, 4);
	ring = vzalloc(RING_WORDS * 4);
	if (!i2s || !gate21 || !ring) {
		ret = -ENOMEM;
		goto err;
	}
	hrtimer_setup(&t4a_timer, t4a_tick, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	ret = misc_register(&t4a_misc);
	if (ret)
		goto err;
	if (dma) {
		struct device *d = t4a_misc.this_device;
		int i;

		cdma_glob = ioremap(CDMA_PA, 0x20);
		cdma_ch = ioremap(CDMA_PA + (I2S0_DMA_CH << 12), 0x40);
		dma_coerce_mask_and_coherent(d, DMA_BIT_MASK(32));
		dring = dma_alloc_coherent(d, DRING_WORDS * 4, &dring_pa, GFP_KERNEL);
		dsegs = dma_alloc_coherent(d, sizeof(*dsegs) * DSEGS, &dsegs_pa, GFP_KERNEL);
		if (!cdma_glob || !cdma_ch || !dring || !dsegs) {
			pr_warn("t4audio: CDMA setup failed, hrtimer PIO\n");
			if (dring)
				dma_free_coherent(d, DRING_WORDS * 4, dring, dring_pa);
			if (dsegs)
				dma_free_coherent(d, sizeof(*dsegs) * DSEGS, dsegs, dsegs_pa);
			dring = NULL;
			dsegs = NULL;
		} else {
			for (i = 0; i < DSEGS; i++) {	/* circular: no LAST flag, the last points at the first */
				dsegs[i].next = dsegs_pa + ((i + 1) % DSEGS) * sizeof(*dsegs);
				dsegs[i].flags = 3;	/* enable | data */
				dsegs[i].addr = dring_pa + i * DSEG_WORDS * 4;
				dsegs[i].len = DSEG_WORDS * 4;
			}
			wmb();
		}
	}
	if (alsa) {
		int a = t4a_alsa_init();

		if (a)
			pr_warn("t4audio: ALSA card not registered (%d), /dev/t4audio only\n", a);
	}
	pr_info("t4audio: /dev/t4audio%s, engine %s (CDMA ch 0x1a tick %d us lead %d us | PIO %d us, target %d, timer resolution %u ns), gate21 0x%08x\n",
		t4a_card ? " + ALSA card t4audio" : "", dring ? "CDMA" : "hrtimer PIO", dma_tick_us, dma_lead_us,
		period_us, fifo_target,
		hrtimer_resolution, readl(gate21));
	return 0;
err:
	vfree(ring);
	if (gate21)
		iounmap(gate21);
	if (i2s)
		iounmap(i2s);
	return ret;
}

static void __exit t4a_exit(void)
{
	/* no file or PCM can be open here (both hold a module reference) */
	hrtimer_cancel(&t4a_timer);
	if (dring) {
		unsigned long flags;

		spin_lock_irqsave(&eng_lock, flags);
		dma_stop_locked();
		spin_unlock_irqrestore(&eng_lock, flags);
		dma_free_coherent(t4a_misc.this_device, DRING_WORDS * 4, dring, dring_pa);
		dma_free_coherent(t4a_misc.this_device, sizeof(*dsegs) * DSEGS, dsegs, dsegs_pa);
	}
	if (cdma_ch)
		iounmap(cdma_ch);
	if (cdma_glob)
		iounmap(cdma_glob);
	misc_deregister(&t4a_misc);
	hrtimer_cancel(&t4a_timer);
	if (t4a_card)
		snd_card_free(t4a_card);
	if (t4a_pdev)
		platform_device_unregister(t4a_pdev);
	vfree(ring);
	iounmap(gate21);
	iounmap(i2s);
}

module_init(t4a_init);
module_exit(t4a_exit);
MODULE_DESCRIPTION("iPhone 4 (S5L8930) I2S0 playback: /dev/t4audio + ALSA PCM, hrtimer PIO");
MODULE_LICENSE("GPL");
