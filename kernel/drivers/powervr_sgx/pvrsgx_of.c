// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * An SGX on a device tree SoC (Documentation/devicetree/bindings/gpu/
 * img,powervr-sgx.yaml). On TI parts the GPU node has no clocks or power
 * domain of its own: its ti-sysc parent module enables both, and applies the
 * SGX interrupt quirk, when the GPU device is runtime-resumed. Every register
 * access happens with the parent held awake.
 */

#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/sizes.h>

#include "pvrsgx_device.h"
#include "pvrsgx_drv.h"
#include "pvrsgx_fw.h"
#include "pvrsgx_pm.h"

/*
 * Apple S5L8930 (A4): no clock framework. The GPU's power zone and clock are PMGR
 * gate words, listed in order in "apple,pmgr-gates" (physical addresses): writing
 * the low nibble 0xf requests on, and the gate is on when bits 7:4 read back equal
 * to bits 3:0 (iDroid's s5l_clock_gate_toggle_idx). iPhone 4: hperf0 0xbf101018,
 * then the SGX clock 0xbf101020.
 */
static int apple_gate(struct device *dev, u32 pa, bool on, bool pulse)
{
	void __iomem *g = ioremap(pa, 4);
	u32 v;
	int err;

	if (!g)
		return -ENOMEM;
	if (pulse) {
		writel(readl(g) | BIT(31), g);
		udelay(25);
		writel(readl(g) & ~BIT(31), g);
	}
	writel(on ? readl(g) | 0xf : readl(g) & ~0xfu, g);
	err = readl_poll_timeout(g, v, ((v ^ (v >> 4)) & 0xf) == 0, 10, 100000);
	if (on)
		dev_info(dev, "PMGR gate %#x on: %#x%s\n", pa, v, err ? " (TIMEOUT)" : "");
	iounmap(g);
	return err;
}

/*
 * The gates in order (power zone hperf0 -- only the SGX and the VXD video decoder,
 * which Linux doesn't use -- then the SGX clock). Cycle them off in reverse then on,
 * with a reset pulse on the SGX clock, so a core left halted by an earlier load
 * (it then ignores every kick) starts clean.
 */
static int pvrsgx_apple_gates_on(struct device *dev)
{
	int n = of_property_count_u32_elems(dev->of_node, "apple,pmgr-gates");
	u32 pa[4];
	int err;

	if (n <= 0 || n > ARRAY_SIZE(pa) ||
	    of_property_read_u32_array(dev->of_node, "apple,pmgr-gates", pa, n))
		return -EINVAL;
	for (int i = n - 1; i >= 0; i--)
		apple_gate(dev, pa[i], false, false);
	for (int i = 0; i < n; i++) {
		err = apple_gate(dev, pa[i], true, i == n - 1);
		if (err)
			return err;
	}
	return 0;
}

static int pvrsgx_of_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pvrsgx_device *sdev;
	struct resource *res, win;
	int err, irq;
	bool apple = of_device_is_compatible(dev->of_node, "apple,s5l8930-sgx");

	/* Clocks and resets on the GPU node itself (non-TI parts) aren't handled yet. */
	if (of_property_present(dev->of_node, "clocks") ||
	    of_property_present(dev->of_node, "resets")) {
		dev_err(dev, "GPU node with its own clocks or resets; not touching it\n");
		return -ENODEV;
	}
	if (apple) {
		err = pvrsgx_apple_gates_on(dev);
		if (err)
			return err;
	} else if (!dev->parent || !pm_runtime_enabled(dev->parent)) {
		dev_err(dev, "no runtime-PM parent to clock the GPU; not touching it\n");
		return -ENODEV;
	}

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	/* The A4's window is 4 KiB (Apple DT); every SGX535 register is below 0x1000. */
	if (!res || resource_size(res) < (apple ? SZ_4K : PVRSGX_REGS_MIN))
		return -ENODEV;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	err = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (err)
		return err;
	dma_set_max_seg_size(dev, UINT_MAX);

	sdev = pvrsgx_alloc(dev);
	if (IS_ERR(sdev))
		return PTR_ERR(sdev);
	sdev->family = pvrsgx_core_family_get((uintptr_t)device_get_match_data(dev));
	sdev->irq = irq;
	platform_set_drvdata(pdev, sdev);

	/* Map only the registers: nothing past them is named (OMAP3 maps 32 MiB). */
	win = DEFINE_RES_MEM_NAMED(res->start, apple ? SZ_4K : PVRSGX_REGS_MIN, PVRSGX_DRIVER_NAME);
	sdev->regs = devm_ioremap_resource(dev, &win);
	if (IS_ERR(sdev->regs))
		return PTR_ERR(sdev->regs);

	/* The A4's gates stay on while the driver is bound (no runtime PM yet). */
	if (apple)
		return pvrsgx_probe_common(sdev);

	/* The module is clocked only while its parent is awake. */
	err = pm_runtime_resume_and_get(dev->parent);
	if (err)
		return err;
	err = pvrsgx_probe_common(sdev);
	pm_runtime_put(dev->parent);
	return err;
}

static void pvrsgx_of_remove(struct platform_device *pdev)
{
	pvrsgx_remove_common(platform_get_drvdata(pdev));
}

static void pvrsgx_of_shutdown(struct platform_device *pdev)
{
	pvrsgx_shutdown_common(platform_get_drvdata(pdev));
}

static const struct of_device_id pvrsgx_of_ids[] = {
	{ .compatible = "img,powervr-sgx530", .data = (void *)530 },
	{ .compatible = "apple,s5l8930-sgx", .data = (void *)535 },
	{ }
};
MODULE_DEVICE_TABLE(of, pvrsgx_of_ids);

static struct platform_driver pvrsgx_of_driver = {
	.probe = pvrsgx_of_probe,
	.remove = pvrsgx_of_remove,
	.shutdown = pvrsgx_of_shutdown,
	.driver = {
		.name = PVRSGX_DRIVER_NAME,
		.of_match_table = pvrsgx_of_ids,
		.pm = pm_ptr(&pvrsgx_pm_ops),
	},
};

int pvrsgx_of_register(void)
{
	return platform_driver_register(&pvrsgx_of_driver);
}

void pvrsgx_of_unregister(void)
{
	platform_driver_unregister(&pvrsgx_of_driver);
}
