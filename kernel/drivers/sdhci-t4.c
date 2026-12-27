// SPDX-License-Identifier: GPL-2.0-only
/*
 * sdhci-t4: iPhone 4 (n90/n92, Apple A4 / S5L8930) Wi-Fi SDIO host on mainline Linux.
 *
 * Port of the working iDroid 3.0 glue (arch/arm/mach-s5l8930/a4-sdio.c, 2026-11-28 /
 * 2026-12-07) plus the iDroid mmc core fixes, done from a module so that neither the DT
 * nor the built-in mmc core has to change (no new zImage needed):
 *
 *  - SDIO controller = plain SDHCI 3.00 at PA 0x80000000 (caps 0x69A530B0, PIO only),
 *    IRQ 0x26 = VIC1 line 6, PMGR clock gate 0x24 (reg 0xBF1010A0).
 *  - BCM4329 reset = GPIO 0x006 (pin cfg 0xBFA00018: 0x212 out-low = reset, 0x213 out-high = run),
 *    openiBoot sequence: low 12 ms, high, wait 150 ms.
 *  - PMU (Dialog D1815 on I2C0 PA 0x83200000, 8-bit addr 0xE8) "gpio-activate-defaults":
 *    without them the chip never answers CMD5. Table = the working iDroid kernel (2026-12-07,
 *    openiBoot values for gpio2/8/9, needed after an iOS/iBEC app boot). Polled I2C, same
 *    register sequence as tools/pmutool.c. Each register is read first and only written when
 *    the masked value differs; every write is read back and logged.
 *  - CIS has no FUNCE: max_dtr 0 would switch the SD clock OFF (every CMD52 times out).
 *    iDroid patched mmc/core/sdio.c; here the host's init_card() sets card->quirk_max_rate
 *    (mmc_sdio_get_max_clock() = min_not_zero(cis max_dtr, quirk_max_rate)) -> 25 MHz.
 *    The per-function max_blksize / enable_timeout defaults are applied in brcmfmac
 *    (bcmsdh.c, brcmf_sdiod_probe) because the functions do not exist yet at init_card time.
 *  - Multi-block CMD53 failed on iDroid -> SDHCI_QUIRK_NO_MULTIBLOCK (param multiblock=1 undoes).
 *  - SDIO IRQ storm brake (iDroid: mmc/core/sdio_irq.c): card IRQs are delivered with
 *    MMC_CAP2_SDIO_IRQ_NOTHREAD (normal-priority sdio_irq_work, no RT ksdioirqd), and the
 *    re-arm (ack_sdio_irq) is deferred by one tick when more than brake_per_tick IRQs arrive
 *    in one jiffy. Hard guard: storm_max IRQ/s for 2 s in a row -> BCM4329 held in reset.
 *    poll=1 = no card IRQ at all, the core polls CCCR INTx every 10 ms (slow, safest).
 *
 * No DT node: fixed SoC addresses (like t4nand). Load before brcmfmac:
 *   insmod sdhci-t4.ko            (params: pmu=1 multiblock=0 poll=0 max_hz=25000000)
 *   echo 1 > /sys/module/sdhci_t4/parameters/hold_reset   -> park the chip (rescue)
 */
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/platform_device.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/irqdomain.h>
#include <linux/jiffies.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include <linux/mmc/host.h>
#include <linux/mmc/card.h>
#include <linux/mmc/core.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sdio_func.h>
#include <linux/ktime.h>
#include "sdhci.h"

#define T4_PA_SDIO		0x80000000
#define T4_SDIO_SIZE		0x100
#define T4_SDIO_VIC1_LINE	6		/* IRQ 0x26 */
#define T4_PA_VIC1		0xBF210000

#define T4_PA_PMGR_GATE_SDIO	0xBF1010A0	/* PMGR 0xBF100000 + 0x1010 + 4 * 0x24 */

#define T4_PA_WLAN_RESET	0xBFA00018	/* GPIO 0x006 pin config */
#define T4_PIN_OUT_LOW		0x212
#define T4_PIN_OUT_HIGH		0x213

#define T4_PA_I2C0		0x83200000
#define T4_PMU_ADDR		0xE8
#define T4_PMU_GPIO0		0x50

static bool pmu = true;
module_param(pmu, bool, 0444);
MODULE_PARM_DESC(pmu, "apply the iOS PMU gpio-activate-defaults (needed for CMD5)");
static bool multiblock;
module_param(multiblock, bool, 0444);
MODULE_PARM_DESC(multiblock, "allow multi-block CMD53 (failed on iDroid)");
static bool poll;
module_param(poll, bool, 0444);
MODULE_PARM_DESC(poll, "no SDIO card interrupt, poll CCCR INTx every 10 ms");
static uint max_hz = 25000000;
module_param(max_hz, uint, 0444);
MODULE_PARM_DESC(max_hz, "SDIO clock when the CIS has no TPLFE_MAX_TRAN_SPEED");
static uint brake_per_tick = 64;
module_param(brake_per_tick, uint, 0644);
MODULE_PARM_DESC(brake_per_tick, "card IRQs per jiffy before re-arming is deferred one tick");
static uint storm_max = 100000;
module_param(storm_max, uint, 0644);
MODULE_PARM_DESC(storm_max, "card IRQs/s (2 s in a row) that park the BCM4329 in reset");

/* ---- debug (2026-12-14): BCM4329 firmware upload fails with -110 on the first RAM write */
static int trace = 48;
module_param(trace, int, 0644);
MODULE_PARM_DESC(trace, "log the next N CMD53 requests longer than 4 bytes (and their IRQs)");
static int trace_irq = 1;
module_param(trace_irq, int, 0644);
MODULE_PARM_DESC(trace_irq, "with trace: also log every SDHCI IRQ status of a traced request");
static int err_dumps = 4;
module_param(err_dumps, int, 0644);
MODULE_PARM_DESC(err_dumps, "full SDHCI register dumps on the first N error interrupts");
static uint reset_ms = 12;
module_param(reset_ms, uint, 0444);
MODULE_PARM_DESC(reset_ms, "BCM4329 reset pulse length (openiBoot 12 ms)");
static bool exit_cccr_reset = true;
module_param(exit_cccr_reset, bool, 0644);
MODULE_PARM_DESC(exit_cccr_reset, "on rmmod: CMD52 CCCR ABORT(F1) then ABORT.RES before the GPIO reset");

static int fifo_guard;
module_param(fifo_guard, int, 0644);
MODULE_PARM_DESC(fifo_guard, "0 off (default); 1 = before the next request after a data error: wait for the data lines, drain stale read-buffer words, reset DATA if still busy; 2 = also whenever the buffer reports data available");

#define T4_RING 16
struct t4_req_log {
	ktime_t t;
	u32 opcode, arg, blksz, blocks, flags, prnsts;
};

struct t4_sdio {
	struct platform_device *pdev;
	struct sdhci_host *host;
	void __iomem *reset_pin;
	void (*orig_ack)(struct mmc_host *mmc);
	struct delayed_work rearm;
	struct timer_list storm_timer;
	unsigned long brake_jiffy;
	unsigned int brake_count;
	atomic_t irqs;
	unsigned int storm_hits;
	bool parked;
	bool added;
	struct t4_req_log ring[T4_RING];
	unsigned int ring_pos;
	unsigned int nreq;
	bool traced;		/* current request is traced */
	bool data_err;		/* a data error happened since the last guard run */
	unsigned int pops;
	ktime_t t_req;
};

static struct t4_sdio *t4;

/* ---- PMU (polled I2C0, copy of tools/pmutool.c / iDroid a4-sdio.c) ------------------- */
static const u8 t4_pmu_gpio_activate[10][2] = {
	{0x00, 0x00}, {0x00, 0x00}, {0x02, 0x02}, {0x00, 0x00}, {0xff, 0x49},
	{0x02, 0x00}, {0x00, 0x00}, {0xff, 0x80}, {0xff, 0x0b}, {0xff, 0xbb},
};

static int t4_pmu_xfer(void __iomem *i2c, int write, u8 reg, u8 *buf, int len)
{
	u32 st = 0;
	int i, t;

	writel(readl(i2c + 0x0C), i2c + 0x0C);	/* clear stale status */
	writel(T4_PMU_ADDR >> 1, i2c + 0x00);
	writel(0, i2c + 0x14);
	writel(reg, i2c + 0x10);
	writel(len, i2c + 0x18);
	if (write)
		for (i = 0; i < len; i++)
			writel(buf[i], i2c + 0x20);
	writel((write ? 1 : 0) | 4, i2c + 0x24);
	for (t = 0; t < 2000 && !(st = readl(i2c + 0x0C)); t++)
		udelay(50);
	if (!st)
		return -ETIMEDOUT;
	if (st & 0x20) {
		writel(st, i2c + 0x0C);
		return -EIO;
	}
	if (!write)
		for (i = 0; i < len; i++)
			buf[i] = readl(i2c + 0x20);
	writel(st, i2c + 0x0C);
	return 0;
}

/*
 * Userspace (pmutool: battery, backlight, clock scripts) drives the same polled controller through /dev/mem, with a lock of
 * its own that the kernel can't take. A transfer started in the middle of one of those reads garbage: 2026-12-23, gpio2 read
 * 0x80 instead of 0x09, 0x82 was written, and the Wi-Fi chip came out of reset with a wrong strap (no scans). So: a value
 * counts when two reads a few ms apart agree, only a value this board is known to have is changed, writes are checked.
 */
static int t4_pmu_read(void __iomem *i2c, u8 reg, u8 *val)
{
	u8 a = 0, b = 0;
	int ret = -EIO;

	for (int n = 0; n < 40; n++) {
		preempt_disable();
		ret = t4_pmu_xfer(i2c, 0, reg, &a, 1);
		preempt_enable();
		usleep_range(2000 + n * 100, 3000 + n * 100);
		if (ret)
			continue;
		preempt_disable();
		ret = t4_pmu_xfer(i2c, 0, reg, &b, 1);
		preempt_enable();
		if (!ret && a == b) {
			*val = a;
			return 0;
		}
	}
	return ret ? ret : -EAGAIN;
}

/* what the bits outside the mask hold on the n92 (iBoot's values; every boot log since 2026-11-28) */
static const u8 t4_pmu_gpio_rest[10] = { [2] = 0x09, [5] = 0xd8 };

static void t4_pmu_apply_gpio_defaults(struct device *dev)
{
	void __iomem *i2c = ioremap(T4_PA_I2C0, 0x100);
	u8 old, v, rb;
	int i, ret;

	if (!i2c) {
		dev_err(dev, "PMU: cannot map I2C0\n");
		return;
	}
	for (i = 0; i < 10; i++) {
		u8 mask = t4_pmu_gpio_activate[i][0], val = t4_pmu_gpio_activate[i][1];

		if (!mask)
			continue;
		for (int n = 0; n < 10; n++) {
			ret = t4_pmu_read(i2c, T4_PMU_GPIO0 + i, &old);
			if (ret || (old & ~mask) == (t4_pmu_gpio_rest[i] & ~mask))
				break;
			msleep(20);
		}
		if (ret || (old & ~mask) != (t4_pmu_gpio_rest[i] & ~mask)) {
			dev_err(dev, "PMU: gpio%d (0x%02x) reads 0x%02x (%d), not what this board has: not writing\n",
				i, T4_PMU_GPIO0 + i, old, ret);
			continue;
		}
		v = (old & ~mask) | (val & mask);
		if (v == old) {
			dev_info(dev, "PMU gpio%d = 0x%02x (ok)\n", i, old);
			continue;
		}
		rb = old;
		for (int n = 0; n < 10 && rb != v; n++) {
			preempt_disable();
			ret = t4_pmu_xfer(i2c, 1, T4_PMU_GPIO0 + i, &v, 1);
			preempt_enable();
			if (!ret)
				ret = t4_pmu_read(i2c, T4_PMU_GPIO0 + i, &rb);
		}
		dev_info(dev, "PMU gpio%d 0x%02x -> 0x%02x%s (readback 0x%02x)\n", i, old, v, rb == v ? "" : " FAILED", rb);
	}
	iounmap(i2c);
}

/* ---- clock gate 0x24 (openiBoot clock_gate_switch) ------------------------------------ */
static int t4_sdio_gate_on(void)
{
	void __iomem *r = ioremap(T4_PA_PMGR_GATE_SDIO, 4);
	int i, ret = -ETIMEDOUT;

	if (!r)
		return -ENOMEM;
	writel(readl(r) | 0xF, r);
	for (i = 0; i < 100000; i++) {
		u32 v = readl(r);

		if (((v ^ (v >> 4)) & 0xF) == 0) {
			ret = 0;
			break;
		}
		udelay(1);
	}
	pr_info("sdhci-t4: gate 0x24 %s (0x%08x)\n", ret ? "TIMEOUT" : "on", readl(r));
	iounmap(r);
	return ret;
}

static void t4_wlan_reset(bool hold)
{
	if (!t4 || !t4->reset_pin)
		return;
	writel(hold ? T4_PIN_OUT_LOW : T4_PIN_OUT_HIGH, t4->reset_pin);
}

/* writing 1 parks the BCM4329 (releases DAT1 = stops a storm); 0 is refused: rmmod/insmod */
static int hold_reset_set(const char *val, const struct kernel_param *kp)
{
	bool v;
	int ret = kstrtobool(val, &v);

	if (ret)
		return ret;
	if (!v)
		return -EINVAL;
	if (t4) {
		t4->parked = true;
		t4_wlan_reset(true);
		pr_warn("sdhci-t4: BCM4329 held in reset (user request)\n");
	}
	return 0;
}
static const struct kernel_param_ops hold_reset_ops = { .set = hold_reset_set };
module_param_cb(hold_reset, &hold_reset_ops, NULL, 0200);
MODULE_PARM_DESC(hold_reset, "write 1: hold the BCM4329 in reset (rescue)");

/* ---- SDIO IRQ brake / storm guard ---------------------------------------------------- */
static void t4_rearm_work(struct work_struct *w)
{
	struct mmc_host *mmc = t4->host->mmc;

	if (!t4->parked)
		t4->orig_ack(mmc);
}

static void t4_ack_sdio_irq(struct mmc_host *mmc)
{
	atomic_inc(&t4->irqs);
	if (t4->parked)
		return;			/* chip in reset: leave the card interrupt masked */
	if (t4->brake_jiffy != jiffies) {
		t4->brake_jiffy = jiffies;
		t4->brake_count = 0;
	} else if (++t4->brake_count > brake_per_tick) {
		t4->brake_count = 0;
		schedule_delayed_work(&t4->rearm, 1);
		return;
	}
	t4->orig_ack(mmc);
}

static void t4_storm_check(struct timer_list *tl)
{
	unsigned int rate = atomic_xchg(&t4->irqs, 0);

	t4->storm_hits = rate > storm_max ? t4->storm_hits + 1 : 0;
	if (t4->storm_hits >= 2 && !t4->parked) {
		t4->parked = true;
		t4_wlan_reset(true);
		pr_err("sdhci-t4: SDIO IRQ storm (%u/s) - BCM4329 held in reset\n", rate);
		return;
	}
	mod_timer(&t4->storm_timer, jiffies + HZ);
}

/* ---- request / IRQ tracing ------------------------------------------------------------ */
static void t4_decode(const char *pfx, const struct t4_req_log *l)
{
	u32 a = l->arg;

	if (l->opcode == 53)
		pr_info("sdhci-t4 %s: CMD53 %s F%u %s %s addr 0x%05x cnt %u | blksz %u blocks %u prnsts %08x\n",
			pfx, a >> 31 ? "W" : "R", (a >> 28) & 7, a & BIT(27) ? "BLK" : "BYTE",
			a & BIT(26) ? "inc" : "fix", (a >> 9) & 0x1ffff, a & 0x1ff,
			l->blksz, l->blocks, l->prnsts);
	else if (l->opcode == 52)
		pr_info("sdhci-t4 %s: CMD52 %s F%u addr 0x%05x data 0x%02x | prnsts %08x\n",
			pfx, a >> 31 ? "W" : "R", (a >> 28) & 7, (a >> 9) & 0x1ffff, a & 0xff,
			l->prnsts);
	else
		pr_info("sdhci-t4 %s: CMD%u arg %08x | prnsts %08x\n", pfx, l->opcode, a,
			l->prnsts);
}

/*
 * dl1 (2026-12-14): after one DATA_CRC on a 4-byte CMD53 read, every later PIO read
 * returned the previous read's word: a word was left in the controller's buffer that
 * SDHCI_RESET_DATA did not flush. Before the next request: let the data lines settle,
 * drain whatever the buffer still says it holds, and log it.
 */
static void t4_fifo_guard(struct sdhci_host *host)
{
	u32 ps0 = sdhci_readl(host, SDHCI_PRESENT_STATE), ps, w[4] = {};
	int i, n = 0, reset = 0;

	for (i = 0; i < 200; i++) {
		ps = sdhci_readl(host, SDHCI_PRESENT_STATE);
		if (!(ps & (SDHCI_DOING_READ | SDHCI_DOING_WRITE | SDHCI_DATA_INHIBIT)))
			break;
		udelay(100);
	}
	while ((sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_DATA_AVAILABLE) && n < 256) {
		u32 v = sdhci_readl(host, SDHCI_BUFFER);

		if (n < 4)
			w[n] = v;
		n++;
	}
	ps = sdhci_readl(host, SDHCI_PRESENT_STATE);
	if (ps & (SDHCI_DOING_READ | SDHCI_DOING_WRITE | SDHCI_DATA_INHIBIT)) {
		sdhci_writeb(host, SDHCI_RESET_DATA, SDHCI_SOFTWARE_RESET);
		for (i = 0; i < 1000 && (sdhci_readb(host, SDHCI_SOFTWARE_RESET) & SDHCI_RESET_DATA); i++)
			udelay(10);
		reset = 1;
		ps = sdhci_readl(host, SDHCI_PRESENT_STATE);
	}
	pr_info("sdhci-t4 guard: prnsts %08x -> %08x, drained %d word(s) %08x %08x %08x %08x%s\n",
		ps0, ps, n, w[0], w[1], w[2], w[3], reset ? ", DATA reset" : "");
}

/*
 * For brcmfmac (via symbol_get, no load-order dependency): pop ONE word from the SDHCI
 * buffer without a transfer. Only called when brcmfmac sees the one-word read lag.
 */
int t4_sdhci_fifo_pop(void);
int t4_sdhci_fifo_pop(void)
{
	struct sdhci_host *host;
	unsigned long flags;
	u32 ps0, ps1, v;

	if (!t4 || !t4->host)
		return -ENODEV;
	host = t4->host;
	spin_lock_irqsave(&host->lock, flags);
	ps0 = sdhci_readl(host, SDHCI_PRESENT_STATE);
	v = sdhci_readl(host, SDHCI_BUFFER);
	ps1 = sdhci_readl(host, SDHCI_PRESENT_STATE);
	spin_unlock_irqrestore(&host->lock, flags);
	t4->pops++;
	pr_info("sdhci-t4: fifo pop #%u: prnsts %08x -> %08x, popped %08x\n", t4->pops, ps0, ps1, v);
	return 0;
}
EXPORT_SYMBOL_GPL(t4_sdhci_fifo_pop);

static void t4_request(struct mmc_host *mmc, struct mmc_request *mrq)
{
	struct sdhci_host *host = mmc_priv(mmc);
	struct t4_req_log *l;

	if ((fifo_guard >= 1 && t4->data_err) ||
	    (fifo_guard >= 2 && (sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_DATA_AVAILABLE))) {
		t4->data_err = false;
		t4_fifo_guard(host);
	}
	l = &t4->ring[t4->ring_pos++ % T4_RING];

	l->t = ktime_get();
	l->opcode = mrq->cmd->opcode;
	l->arg = mrq->cmd->arg;
	l->flags = mrq->cmd->flags;
	l->blksz = mrq->data ? mrq->data->blksz : 0;
	l->blocks = mrq->data ? mrq->data->blocks : 0;
	l->prnsts = sdhci_readl(host, SDHCI_PRESENT_STATE);
	t4->nreq++;
	t4->t_req = l->t;
	t4->traced = false;
	/* register accesses (4-byte CMD53) are only kept in the history ring */
	if (mrq->data && trace > 0 &&
	    (mrq->data->blksz * mrq->data->blocks > 4 || (mrq->cmd->arg & BIT(27)))) {
		trace--;
		t4->traced = true;
		t4_decode("req", l);
	}
	sdhci_request(mmc, mrq);
}

static u32 t4_irq(struct sdhci_host *host, u32 intmask)
{
	bool err = intmask & (SDHCI_INT_ERROR | SDHCI_INT_ERROR_MASK);

	if (t4->traced && trace_irq && !err)
		pr_info("sdhci-t4 irq %08x prnsts %08x +%lld us\n", intmask,
			sdhci_readl(host, SDHCI_PRESENT_STATE),
			ktime_us_delta(ktime_get(), t4->t_req));
	if (err) {
		int i;

		if (intmask & SDHCI_INT_DATA_MASK & ~(SDHCI_INT_DATA_END | SDHCI_INT_DATA_AVAIL |
						     SDHCI_INT_SPACE_AVAIL | SDHCI_INT_DMA_END))
			t4->data_err = true;

		pr_err("sdhci-t4 ERROR irq %08x (%s%s%s%s%s) +%lld us after req #%u\n", intmask,
		       intmask & SDHCI_INT_TIMEOUT ? "CMD_TIMEOUT " : "",
		       intmask & SDHCI_INT_CRC ? "CMD_CRC " : "",
		       intmask & SDHCI_INT_DATA_TIMEOUT ? "DATA_TIMEOUT " : "",
		       intmask & SDHCI_INT_DATA_CRC ? "DATA_CRC " : "",
		       intmask & SDHCI_INT_DATA_END_BIT ? "DATA_ENDBIT " : "",
		       ktime_us_delta(ktime_get(), t4->t_req), t4->nreq);
		pr_err("sdhci-t4   prnsts %08x (DAT[3:0] %x CMDlvl %u wr_act %u rd_act %u dat_inh %u cmd_inh %u buf_wr %u buf_rd %u)\n",
		       sdhci_readl(host, SDHCI_PRESENT_STATE),
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 20) & 0xf,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 24) & 1,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 8) & 1,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 9) & 1,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 1) & 1,
		       sdhci_readl(host, SDHCI_PRESENT_STATE) & 1,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 10) & 1,
		       (sdhci_readl(host, SDHCI_PRESENT_STATE) >> 11) & 1);
		pr_err("sdhci-t4   cmd %04x arg %08x xfer %04x blksz %04x blkcnt %04x resp %08x hctl %02x clk %04x tmo %02x ier %08x\n",
		       sdhci_readw(host, SDHCI_COMMAND), sdhci_readl(host, SDHCI_ARGUMENT),
		       sdhci_readw(host, SDHCI_TRANSFER_MODE), sdhci_readw(host, SDHCI_BLOCK_SIZE),
		       sdhci_readw(host, SDHCI_BLOCK_COUNT), sdhci_readl(host, SDHCI_RESPONSE),
		       sdhci_readb(host, SDHCI_HOST_CONTROL), sdhci_readw(host, SDHCI_CLOCK_CONTROL),
		       sdhci_readb(host, SDHCI_TIMEOUT_CONTROL), sdhci_readl(host, SDHCI_INT_ENABLE));
		for (i = 0; i < T4_RING; i++) {
			struct t4_req_log *l = &t4->ring[(t4->ring_pos + i) % T4_RING];
			char pfx[24];

			if (!l->opcode && !l->arg)
				continue;
			snprintf(pfx, sizeof(pfx), "hist-%d", T4_RING - i);
			t4_decode(pfx, l);
		}
		if (err_dumps > 0) {
			err_dumps--;
			sdhci_dumpregs(host);
		}
	}
	return intmask;
}

/* raw CMD52 write to function 0 (the core's busy pre-wait is skipped for CCCR ABORT) */
static int t4_cmd52_f0_write(struct mmc_host *mmc, u32 addr, u8 val)
{
	struct mmc_command cmd = {};

	cmd.opcode = SD_IO_RW_DIRECT;
	cmd.arg = BIT(31) | (addr << 9) | val;
	cmd.flags = MMC_RSP_SPI_R5 | MMC_RSP_R5 | MMC_CMD_AC;
	return mmc_wait_for_cmd(mmc, &cmd, 0);
}

/* ---- sdhci glue ---------------------------------------------------------------------- */
static void t4_init_card(struct mmc_host *mmc, struct mmc_card *card)
{
	/* CIS has no FUNCE: cis.max_dtr stays 0 -> min_not_zero() picks this */
	card->quirk_max_rate = max_hz;
	dev_info(mmc_dev(mmc), "init_card: quirk_max_rate %u Hz\n", max_hz);
}

static const struct sdhci_ops t4_sdhci_ops = {
	.set_clock = sdhci_set_clock,
	.set_bus_width = sdhci_set_bus_width,
	.reset = sdhci_reset,
	.set_uhs_signaling = sdhci_set_uhs_signaling,
	.irq = t4_irq,
};

static int t4_map_irq(void)
{
	struct device_node *np;
	struct irq_domain *d;

	for (np = of_find_compatible_node(NULL, NULL, "arm,pl192-vic"); np;
	     np = of_find_compatible_node(np, NULL, "arm,pl192-vic")) {
		struct resource r;

		if (!of_address_to_resource(np, 0, &r) && r.start == T4_PA_VIC1)
			break;
	}
	if (!np)
		return -ENODEV;
	d = irq_find_host(np);
	of_node_put(np);
	if (!d)
		return -ENODEV;
	return irq_create_mapping(d, T4_SDIO_VIC1_LINE) ?: -EINVAL;
}

static int __init t4_sdio_init(void)
{
	struct sdhci_host *host;
	struct mmc_host *mmc;
	struct device *dev;
	int irq, ret;

	if (!of_machine_is_compatible("samsung,s5l8930"))
		return -ENODEV;

	t4 = kzalloc(sizeof(*t4), GFP_KERNEL);
	if (!t4)
		return -ENOMEM;
	INIT_DELAYED_WORK(&t4->rearm, t4_rearm_work);
	timer_setup(&t4->storm_timer, t4_storm_check, 0);

	t4->pdev = platform_device_register_simple("sdhci-t4", -1, NULL, 0);
	if (IS_ERR(t4->pdev)) {
		ret = PTR_ERR(t4->pdev);
		goto err_free;
	}
	dev = &t4->pdev->dev;

	t4->reset_pin = ioremap(T4_PA_WLAN_RESET, 4);
	if (!t4->reset_pin) {
		ret = -ENOMEM;
		goto err_pdev;
	}

	irq = t4_map_irq();
	if (irq < 0) {
		dev_err(dev, "cannot map VIC1 line %d: %d\n", T4_SDIO_VIC1_LINE, irq);
		ret = irq;
		goto err_pin;
	}

	/* iDroid order: PMU gpio defaults, 20 ms, clock on, reset pulse */
	t4_wlan_reset(true);
	if (pmu) {
		t4_pmu_apply_gpio_defaults(dev);
		msleep(20);
	}
	ret = t4_sdio_gate_on();
	if (ret)
		goto err_pin;
	t4_wlan_reset(true);
	if (reset_ms > 20)
		msleep(reset_ms);
	else
		mdelay(reset_ms);
	t4_wlan_reset(false);
	msleep(150);

	host = sdhci_alloc_host(dev, 0);
	if (IS_ERR(host)) {
		ret = PTR_ERR(host);
		goto err_hold;
	}
	t4->host = host;
	host->hw_name = "t4-sdio";
	host->ops = &t4_sdhci_ops;
	host->irq = irq;
	host->ioaddr = ioremap(T4_PA_SDIO, T4_SDIO_SIZE);
	if (!host->ioaddr) {
		ret = -ENOMEM;
		goto err_host;
	}
	host->quirks = SDHCI_QUIRK_BROKEN_DMA | SDHCI_QUIRK_BROKEN_ADMA |
		       SDHCI_QUIRK_BROKEN_CARD_DETECTION | SDHCI_QUIRK_BROKEN_TIMEOUT_VAL;
	if (!multiblock)
		host->quirks |= SDHCI_QUIRK_NO_MULTIBLOCK;
	host->quirks2 = SDHCI_QUIRK2_NO_1_8_V;

	dev_info(dev, "caps 0x%08x ver 0x%04x prnsts 0x%08x irq %d\n",
		 readl(host->ioaddr + SDHCI_CAPABILITIES),
		 readw(host->ioaddr + SDHCI_HOST_VERSION),
		 readl(host->ioaddr + SDHCI_PRESENT_STATE), irq);

	mmc = host->mmc;
	mmc->caps |= MMC_CAP_NONREMOVABLE | MMC_CAP_4_BIT_DATA;
	mmc->pm_caps |= MMC_PM_KEEP_POWER;

	ret = sdhci_setup_host(host);
	if (ret)
		goto err_unmap;

	/* iDroid ran the card in default speed (hs=0) at 25 MHz */
	mmc->caps &= ~(MMC_CAP_SD_HIGHSPEED | MMC_CAP_MMC_HIGHSPEED | MMC_CAP_UHS);
	mmc->caps |= MMC_CAP_NONREMOVABLE;
	if (poll) {
		mmc->caps &= ~MMC_CAP_SDIO_IRQ;
	} else {
		mmc->caps2 |= MMC_CAP2_SDIO_IRQ_NOTHREAD;
		t4->orig_ack = host->mmc_host_ops.ack_sdio_irq;
		host->mmc_host_ops.ack_sdio_irq = t4_ack_sdio_irq;
	}
	host->mmc_host_ops.init_card = t4_init_card;
	host->mmc_host_ops.request = t4_request;

	ret = __sdhci_add_host(host);
	if (ret)
		goto err_cleanup;
	t4->added = true;
	mod_timer(&t4->storm_timer, jiffies + HZ);
	dev_info(dev, "%s, max %u Hz, %s\n", poll ? "polled SDIO IRQ" : "SDIO IRQ + brake",
		 max_hz, multiblock ? "multi-block" : "single-block CMD53");
	return 0;

err_cleanup:
	sdhci_cleanup_host(host);
err_unmap:
	iounmap(host->ioaddr);
err_host:
	t4->host = NULL;	/* devm: freed with the platform device */
err_hold:
	t4_wlan_reset(true);
err_pin:
	iounmap(t4->reset_pin);
err_pdev:
	platform_device_unregister(t4->pdev);
err_free:
	kfree(t4);
	t4 = NULL;
	return ret;
}
module_init(t4_sdio_init);

static void __exit t4_sdio_exit(void)
{
	timer_delete_sync(&t4->storm_timer);
	t4->parked = true;
	cancel_delayed_work_sync(&t4->rearm);
	if (t4->added && exit_cccr_reset && t4->host->mmc->card &&
	    t4->host->mmc->card->sdio_funcs >= 1) {
		struct mmc_host *mmc = t4->host->mmc;
		int e1, e2;

		sdio_claim_host(mmc->card->sdio_func[0]);
		e1 = t4_cmd52_f0_write(mmc, SDIO_CCCR_ABORT, 1);
		e2 = t4_cmd52_f0_write(mmc, SDIO_CCCR_ABORT, 0x08);
		sdio_release_host(mmc->card->sdio_func[0]);
		pr_info("sdhci-t4: exit: CCCR ABORT(F1) %d, ABORT.RES %d, prnsts %08x\n", e1, e2,
			sdhci_readl(t4->host, SDHCI_PRESENT_STATE));
	}
	if (t4->added)
		sdhci_remove_host(t4->host, 0);
	t4_wlan_reset(true);
	iounmap(t4->host->ioaddr);	/* host itself is devm (platform device) */
	iounmap(t4->reset_pin);
	platform_device_unregister(t4->pdev);
	kfree(t4);
	t4 = NULL;
}
module_exit(t4_sdio_exit);

MODULE_DESCRIPTION("iPhone 4 (A4) Wi-Fi SDIO host (SDHCI 3.0 + BCM4329 power/reset)");
MODULE_LICENSE("GPL");
