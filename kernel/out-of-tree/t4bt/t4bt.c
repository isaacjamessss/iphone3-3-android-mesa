// SPDX-License-Identifier: GPL-2.0
/*
 * t4bt (2026-12-16): iPhone 4 (A4) Bluetooth plumbing, loadable at runtime, no DT rebuild:
 *  - adds the uart3 node (Apple ADT /arm-io/uart3: 0x82800000, vic0 irq 0x19) to the live device tree with an
 *    of_changeset; samsung_tty ("apple,s5l-uart") probes it -> /dev/ttySACn (n = next free index)
 *  - its clocks "uart" + "clk_uart_baud0" = a fixed 100 MHz clock via clkdev (UCON clksel 0 measured
 *    ~99.5 MHz: 115200 works for UBAUD 51..55; 3 Mbaud = UBAUD 1 verified with tools/bt/t4hci)
 *  - the uart3 RTS pin (GPIO 0x800, 0xBFA00100) to its UART function 0x630 (iBoot leaves it GPIO high)
 *  - BT_WAKE (GPIO 0x007, 0xBFA0001C) held asserted while on (param bt_wake_on)
 *  - an rfkill "bluetooth" switch driving BT_RST_N (GPIO 0x100, 0xBFA00020, active low): unblock = reset
 *    pulse + 150 ms, block = held in reset. The BCM4329C0 is powered together with Wi-Fi; no PMU writes.
 */
#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/rfkill.h>
#include <linux/serial_core.h>

#define GPIO_BASE	0xBFA00000
#define PIN_BT_RESET	0x020	/* GPIO 0x100 */
#define PIN_U3_RTS	0x100	/* GPIO 0x800 */
#define PIN_BT_WAKE	0x01c	/* GPIO 0x007, host -> chip wake (Broadcom LPM; active high by default) */
#define PIN_OUT_LOW	0x212
#define PIN_OUT_HIGH	0x213
#define PIN_UART_FN	0x630
#define UART3_BASE	0x82800000
#define UART3_DEV	"82800000.serial"

static void __iomem *gpio;
static struct clk_hw *clk;
static struct clk_lookup *cl_uart, *cl_baud;
static struct of_changeset cs;
static struct device_node *u3_np;
static struct uart_port *u3_port;
static const struct uart_ops *u3_orig_ops;
static struct uart_ops u3_ops;
/* reset the chip whenever its tty is opened, hold it in reset when closed: Android's libbt-vendor then
 * needs no rfkill (mainline rfkill wants CAP_NET_ADMIN, which com.android.bluetooth lacks; ro.rfkilldisabled=1) */
static int auto_reset = 1;
module_param(auto_reset, int, 0644);
static bool cs_applied;
static struct rfkill *rfk;
/* BT_WAKE while on: 1 = drive high (keeps a sleep-mode chip awake with LPM polarity 1), 0 = low */
static int bt_wake_on = 1;
module_param(bt_wake_on, int, 0644);

static int t4bt_set_block(void *data, bool blocked)
{
	writel(PIN_OUT_LOW, gpio + PIN_BT_RESET);
	writel(blocked ? PIN_OUT_LOW : (bt_wake_on ? PIN_OUT_HIGH : PIN_OUT_LOW), gpio + PIN_BT_WAKE);
	if (!blocked) {
		msleep(10);
		writel(PIN_OUT_HIGH, gpio + PIN_BT_RESET);
		msleep(150);
	}
	pr_info("t4bt: bluetooth %s\n", blocked ? "held in reset" : "out of reset");
	return 0;
}

static int t4bt_u3_startup(struct uart_port *port)
{
	if (auto_reset)
		t4bt_set_block(NULL, false);
	return u3_orig_ops->startup(port);
}

static void t4bt_u3_shutdown(struct uart_port *port)
{
	u3_orig_ops->shutdown(port);
	if (auto_reset)
		t4bt_set_block(NULL, true);
}

static void t4bt_hook_port(void)
{
	struct platform_device *pdev = of_find_device_by_node(u3_np);

	u3_port = pdev ? platform_get_drvdata(pdev) : NULL;
	if (pdev)
		put_device(&pdev->dev);
	if (!u3_port || !u3_port->ops) {
		pr_warn("t4bt: uart3 port not found, no auto reset\n");
		u3_port = NULL;
		return;
	}
	u3_orig_ops = u3_port->ops;
	u3_ops = *u3_orig_ops;
	u3_ops.startup = t4bt_u3_startup;
	u3_ops.shutdown = t4bt_u3_shutdown;
	u3_port->ops = &u3_ops;
	pr_info("t4bt: chip reset on tty open/close\n");
}

static const struct rfkill_ops t4bt_rfkill_ops = { .set_block = t4bt_set_block };

static int t4bt_add_uart(void)
{
	struct device_node *soc, *vic, *np;
	u32 reg[2] = { UART3_BASE, 0x1000 }, irq = 0x19, width = 4, parent;
	int ret;

	soc = of_find_node_by_path("/soc");
	vic = of_find_node_by_path("/soc/interrupt-controller@BF200000");
	if (!soc || !vic || !vic->phandle) {
		pr_err("t4bt: /soc or vic0 (with a phandle) not found\n");
		ret = -ENODEV;
		goto out;
	}
	parent = vic->phandle;
	of_changeset_init(&cs);
	np = of_changeset_create_node(&cs, soc, "serial@82800000");
	if (!np) { ret = -ENOMEM; goto out; }
	ret = of_changeset_add_prop_string(&cs, np, "compatible", "apple,s5l-uart") ?:
	      of_changeset_add_prop_u32_array(&cs, np, "reg", reg, 2) ?:
	      of_changeset_add_prop_u32_array(&cs, np, "reg-io-width", &width, 1) ?:
	      of_changeset_add_prop_u32_array(&cs, np, "interrupt-parent", &parent, 1) ?:
	      of_changeset_add_prop_u32_array(&cs, np, "interrupts", &irq, 1);
	if (!ret)
		ret = of_changeset_apply(&cs);	/* the OF reconfig notifier creates + probes the device */
	if (ret) {
		of_changeset_destroy(&cs);
		goto out;
	}
	cs_applied = true;
	u3_np = np;
out:
	of_node_put(vic);
	of_node_put(soc);
	return ret;
}

static void t4bt_cleanup(void)
{
	if (u3_port) {
		u3_port->ops = u3_orig_ops;
		u3_port = NULL;
	}
	if (cs_applied) {
		of_changeset_revert(&cs);
		of_changeset_destroy(&cs);
	}
	if (rfk) {
		rfkill_unregister(rfk);
		rfkill_destroy(rfk);
	}
	if (cl_baud) clkdev_drop(cl_baud);
	if (cl_uart) clkdev_drop(cl_uart);
	if (!IS_ERR_OR_NULL(clk)) clk_hw_unregister_fixed_rate(clk);
	if (gpio) iounmap(gpio);
}

static int __init t4bt_init(void)
{
	int ret;

	gpio = ioremap(GPIO_BASE, 0x1000);
	if (!gpio)
		return -ENOMEM;
	writel(PIN_UART_FN, gpio + PIN_U3_RTS);

	clk = clk_hw_register_fixed_rate(NULL, "t4-uart3", NULL, 0, 100000000);
	if (IS_ERR(clk)) { ret = PTR_ERR(clk); goto fail; }
	cl_uart = clkdev_hw_create(clk, "uart", UART3_DEV);
	cl_baud = clkdev_hw_create(clk, "clk_uart_baud0", UART3_DEV);
	if (!cl_uart || !cl_baud) { ret = -ENOMEM; goto fail; }

	rfk = rfkill_alloc("t4-bluetooth", NULL, RFKILL_TYPE_BLUETOOTH, &t4bt_rfkill_ops, NULL);
	if (!rfk) { ret = -ENOMEM; goto fail; }
	rfkill_init_sw_state(rfk, true);	/* blocked until something turns Bluetooth on */
	ret = rfkill_register(rfk);
	if (ret) { rfkill_destroy(rfk); rfk = NULL; goto fail; }
	t4bt_set_block(NULL, true);

	ret = t4bt_add_uart();
	if (ret)
		goto fail;
	t4bt_hook_port();
	pr_info("t4bt: uart3 node added (" UART3_DEV "), rfkill registered\n");
	return 0;
fail:
	pr_err("t4bt: init failed %d\n", ret);
	t4bt_cleanup();
	return ret;
}

static void __exit t4bt_exit(void)
{
	t4bt_cleanup();
}

module_init(t4bt_init);
module_exit(t4bt_exit);
MODULE_DESCRIPTION("iPhone 4 Bluetooth uart3 + rfkill");
MODULE_LICENSE("GPL");
