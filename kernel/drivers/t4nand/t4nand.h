/* SPDX-License-Identifier: GPL-2.0 */
/* t4nand: iPhone 4 (S5L8930) NAND on mainline - shared glue */
#ifndef T4NAND_H
#define T4NAND_H
#include <linux/platform_device.h>
#include "h2fmi.h"

void t4_gate_reset(int gate);
u64 t4_lperf1_hz(void);
int t4_cdma_init(struct platform_device *dev, void __iomem *regs, void __iomem *aes_regs,
		 const int *irqs, int nchan);
int t4_h2fmi_init(struct platform_device *dev, int bus, struct h2fmi_platform_data *pdata,
		  void __iomem *base, void __iomem *flash, void __iomem *ecc,
		  phys_addr_t base_pa, int gate, int gate_bch);
int t4ftl_attach(struct apple_vfl *v);
int t4ftl_stats(char *buf, int len);
int t4_h2fmi_stats(char *buf, int len);
#endif
