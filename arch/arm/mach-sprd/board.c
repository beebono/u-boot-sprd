// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2024 Otto Pflüger
 */

#include <asm/armv8/mmu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>
#include <blk.h>
#include <mmc.h>
#include <part.h>
#include <memalign.h>
#include <linux/bitops.h>
#include <linux/sizes.h>
#include <linux/string.h>

/*
 * eMMC clocking. The u-boot SPRD clk driver only models the EMMC_2X *gate*, not
 * the rate-settable emmc_2x source mux, so the DT feeds sdhci-sprd a fixed
 * ext-26m ("sdio") clock for its base-clock estimate. For that estimate to be
 * truthful the silicon must actually source emmc_2x from ext-26m. Register
 * facts come from the working mainline Linux ums512 clk driver:
 *   - emmc_2x source mux: ap_clk base 0x20200000 + 0x90, bits[2:0]
 *       sdio_parents: 0=clk_1m 1=ext-26m 2=twpll_307m2 3=twpll_384m
 *                     4=rpll 5=lpll_409m6
 *   - emmc_2x functional gate: aon-gate base 0x327d0000 + 0x13c, BIT(8)
 * The previous bring-up poked 0x20010074 ("SDIO 2x -> RPLL"), which is a
 * different register block entirely and never touched this mux, leaving the
 * real eMMC clock mismatched against the DT and SDHCI dividers wrong.
 */
#define UMS512_AP_CLK_BASE	0x20200000
#define AP_CLK_EMMC_2X		0x90
#define EMMC_2X_SRC_MASK	0x7
#define EMMC_2X_SRC_EXT_26M	1

#define UMS512_AON_GATE_BASE	0x327d0000
#define AON_GATE_EMMC_2X_EN	0x13c
#define EMMC_2X_EN		BIT(8)

DECLARE_GLOBAL_DATA_PTR;

/*
 * Blind bring-up beacon: this board has no UART pad and no proven USB console,
 * so the only way to tell how far u-boot got is a non-volatile breadcrumb.
 * Stamp a magic + stage code into sector 0 of the dedicated "uboot_log"
 * partition, then power off and read it back over FDL:
 *   spd_dump ... read_part uboot_log 0 0x200 /tmp/crumb.bin
 *   xxd /tmp/crumb.bin   # expect "SPRDCRMB" + little-endian stage
 * uboot_log is a 4MB scratch log partition, outside the secure-boot bypass set.
 */
#define SPRD_CRUMB_MAGIC	"SPRDCRMB"
#define SPRD_CRUMB_STAGE_BOARD_INIT	0x00000001
#define SPRD_CRUMB_STAGE_LAST_INIT	0x00000100

/*
 * Stamp a breadcrumb into sector @sect of uboot_log. Reaching here at all
 * proves MMC came up; the stage/sector says how far init got.
 */
static void sprd_breadcrumb(u32 stage, lbaint_t sect)
{
	ALLOC_CACHE_ALIGN_BUFFER(u8, buf, 512);
	struct disk_partition info;
	struct blk_desc *dev;
	struct mmc *mmc;
	int i;

	/* uboot_log lives on eMMC, which is not necessarily mmc 0 (the SD slot
	 * is enabled too). Search every MMC device for the partition. */
	for (i = 0; i < 4; i++) {
		mmc = find_mmc_device(i);
		if (!mmc || mmc_init(mmc))
			continue;

		dev = mmc_get_blk_desc(mmc);
		if (!dev)
			continue;

		if (part_get_info_by_name(dev, "uboot_log", &info) < 0)
			continue;

		memset(buf, 0, 512);
		memcpy(buf, SPRD_CRUMB_MAGIC, 8);
		*(u32 *)(buf + 8) = stage;
		*(u32 *)(buf + 12) = (u32)gd->relocaddr;

		blk_dwrite(dev, info.start + sect, 1, buf);
		return;
	}
}

static struct mm_region unisoc_mem_map[] = {
	{
		/* DRAM */
		.virt = 0x80000000,
		.phys = 0x80000000,
		.size = 8UL * SZ_1G,
		.attrs = PTE_BLOCK_MEMTYPE(MT_NORMAL) |
			 PTE_BLOCK_OUTER_SHARE
	}, {
		/* I/O */
		.virt = 0x00000000,
		.phys = 0x00000000,
		.size = 0x80000000,
		.attrs = PTE_BLOCK_MEMTYPE(MT_DEVICE_NGNRNE) |
			 PTE_BLOCK_NON_SHARE |
			 PTE_BLOCK_PXN | PTE_BLOCK_UXN
	}, {
		0,
	}
};
struct mm_region *mem_map = unisoc_mem_map;

int dram_init(void)
{
	int ret;

	ret = fdtdec_setup_memory_banksize();
	if (ret)
		return ret;

	return fdtdec_setup_mem_size_base();
}

int dram_init_banksize(void)
{
	gd->bd->bi_dram[0].start = gd->ram_base;
	gd->bd->bi_dram[0].size = gd->ram_size;

	return 0;
}

int board_init(void)
{
	u32 v;

	/* Ungate the eMMC 2x functional clock. */
	v = readl((void __iomem *)(UMS512_AON_GATE_BASE + AON_GATE_EMMC_2X_EN));
	writel(v | EMMC_2X_EN,
	       (void __iomem *)(UMS512_AON_GATE_BASE + AON_GATE_EMMC_2X_EN));

	/* Source emmc_2x from ext-26m so the controller really runs at the
	 * 26MHz the DT advertises to sdhci-sprd (truthful base clock). */
	v = readl((void __iomem *)(UMS512_AP_CLK_BASE + AP_CLK_EMMC_2X));
	v = (v & ~EMMC_2X_SRC_MASK) | EMMC_2X_SRC_EXT_26M;
	writel(v, (void __iomem *)(UMS512_AP_CLK_BASE + AP_CLK_EMMC_2X));

	/* Earliest MMC-backed beacon: if sector 0 carries stage 0x01, we are
	 * past relocation, in board_init_r, and eMMC works this early. */
	sprd_breadcrumb(SPRD_CRUMB_STAGE_BOARD_INIT, 0);
	return 0;
}

/*
 * Runs near the very end of init_sequence_r, just before the autoboot / main
 * loop. If sector 1 carries stage 0x100, u-boot survived its whole init and any
 * failure is downstream in bootflow/extlinux/booti/kernel.
 */
int board_late_init(void)
{
	sprd_breadcrumb(SPRD_CRUMB_STAGE_LAST_INIT, 1);
	return 0;
}
