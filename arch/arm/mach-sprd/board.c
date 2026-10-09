// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2024 Otto Pflüger
 */

#include <asm/armv8/mmu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>
#include <linux/sizes.h>

DECLARE_GLOBAL_DATA_PTR;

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
#if defined(CONFIG_TARGET_UMS9230)
	/* HACK: Set SDIO 2x clock source to RPLL */
	*((u32*)0x20010074) = 4;
#elif defined(CONFIG_TARGET_UMS512)
	/*
	 * HACK: Set SDIO 2x clock sources to RPLL (parent index 4,
	 * cf. Linux sdio_parents). Mux registers live in the AP clock
	 * block (base 0x20200000), only bits [2:0] are touched.
	 * Should be done using the clock framework instead.
	 */
	writel((readl((void *)0x20200080) & ~0x7) | 0x4,
	       (void *)0x20200080); /* sdio0 */
	writel((readl((void *)0x20200088) & ~0x7) | 0x4,
	       (void *)0x20200088); /* sdio1 */
	writel((readl((void *)0x20200090) & ~0x7) | 0x4,
	       (void *)0x20200090); /* emmc */
#endif
	return 0;
}
