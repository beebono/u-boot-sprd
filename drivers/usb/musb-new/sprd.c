// SPDX-License-Identifier: GPL-2.0+
/*
 * Unisoc Spreadtrum MUSB glue layer
 *
 * Minimal UMS512 gadget bring-up based on the vendor BSP sequence.
 */

#include <clk.h>
#include <dm.h>
#include <malloc.h>
#include <asm/io.h>
#include <dm/device_compat.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/usb/musb.h>
#include "musb_core.h"
#include "musb_uboot.h"

#define SPRD_AON_APB_APB_EB1			0x0004
#define SPRD_AON_APB_APB_RST1			0x0010
#define SPRD_AON_APB_OTG_PHY_TEST		0x0204
#define SPRD_AON_APB_OTG_PHY_CTRL		0x0208

#define SPRD_ANLG_PHY_G2_USB20_UTMI_CTL1	0x0058

#define SPRD_OTG_UTMI_EB			BIT(8)
#define SPRD_ANA_EB				BIT(12)
#define SPRD_OTG_PHY_SOFT_RST			BIT(9)
#define SPRD_OTG_UTMI_SOFT_RST			BIT(8)
#define SPRD_OTG_VBUS_VALID_PHYREG		BIT(24)
#define SPRD_UTMI_WIDTH_SEL			BIT(30)
#define SPRD_USB20_DATABUS16_8			BIT(28)
#define SPRD_USB20_VBUSVLDEXT			BIT(16)

struct sprd_glue {
	struct musb_host_data mdata;
	struct device dev;
	struct clk clk;
	void __iomem *aon_apb;
	void __iomem *hsphy;
	void __iomem *ana_g2;
	bool enabled;
};

#define to_sprd_glue(d)	container_of(d, struct sprd_glue, dev)

static struct musb_fifo_cfg sprd_musb_mode_cfg[] = {
	MUSB_EP_FIFO_SINGLE(5, FIFO_TX, 512),
	MUSB_EP_FIFO_SINGLE(6, FIFO_RX, 512),
};

static struct musb_hdrc_config sprd_musb_config = {
	.fifo_cfg	= sprd_musb_mode_cfg,
	.fifo_cfg_size	= ARRAY_SIZE(sprd_musb_mode_cfg),
	.multipoint	= true,
	.dyn_fifo	= true,
	.num_eps	= 7,
	.ram_bits	= 11,
};

static irqreturn_t sprd_musb_interrupt(int irq, void *__hci)
{
	struct musb *musb = __hci;
	irqreturn_t retval = IRQ_NONE;

	musb->int_usb = musb_readb(musb->mregs, MUSB_INTRUSB);
	if (musb->int_usb)
		musb_writeb(musb->mregs, MUSB_INTRUSB, musb->int_usb);

	musb->int_tx = musb_readw(musb->mregs, MUSB_INTRTX);
	if (musb->int_tx)
		musb_writew(musb->mregs, MUSB_INTRTX, musb->int_tx);

	musb->int_rx = musb_readw(musb->mregs, MUSB_INTRRX);
	if (musb->int_rx)
		musb_writew(musb->mregs, MUSB_INTRRX, musb->int_rx);

	if (musb->int_usb || musb->int_tx || musb->int_rx)
		retval |= musb_interrupt(musb);

	return retval;
}

static int sprd_usb_phy_init(struct sprd_glue *glue)
{
	setbits_le32(glue->aon_apb + SPRD_AON_APB_APB_EB1,
		     SPRD_OTG_UTMI_EB | SPRD_ANA_EB);
	setbits_le32(glue->aon_apb + SPRD_AON_APB_OTG_PHY_TEST,
		     SPRD_OTG_VBUS_VALID_PHYREG);
	setbits_le32(glue->aon_apb + SPRD_AON_APB_OTG_PHY_CTRL,
		     SPRD_UTMI_WIDTH_SEL);
	/*
	 * VBUSVLDEXT / DATABUS16_8 live in the analog G2 syscon
	 * (sprd,syscon-anag2), not the controller's PHY reg window. The
	 * vendor phy-sprd-sharkl5 driver applies UTMI_CTL1 via its ana_g2
	 * regmap; mirror that here.
	 */
	setbits_le32(glue->ana_g2 + SPRD_ANLG_PHY_G2_USB20_UTMI_CTL1,
		     SPRD_USB20_VBUSVLDEXT | SPRD_USB20_DATABUS16_8);

	setbits_le32(glue->aon_apb + SPRD_AON_APB_APB_RST1,
		     SPRD_OTG_PHY_SOFT_RST | SPRD_OTG_UTMI_SOFT_RST);
	mdelay(5);
	clrbits_le32(glue->aon_apb + SPRD_AON_APB_APB_RST1,
		     SPRD_OTG_PHY_SOFT_RST | SPRD_OTG_UTMI_SOFT_RST);

	return 0;
}

static int sprd_musb_enable(struct musb *musb)
{
	struct sprd_glue *glue = to_sprd_glue(musb->controller);

	musb_ep_select(musb->mregs, 0);
	musb_writeb(musb->mregs, MUSB_FADDR, 0);

	if (glue->enabled)
		return 0;

	sprd_usb_phy_init(glue);
	glue->enabled = true;

	return 0;
}

static void sprd_musb_disable(struct musb *musb)
{
	struct sprd_glue *glue = to_sprd_glue(musb->controller);

	glue->enabled = false;
}

static int sprd_musb_init(struct musb *musb)
{
	struct sprd_glue *glue = to_sprd_glue(musb->controller);
	int ret;

	ret = clk_enable(&glue->clk);
	if (ret) {
		dev_err(musb->controller, "failed to enable usb clock\n");
		return ret;
	}

	musb->isr = sprd_musb_interrupt;

	return 0;
}

static int sprd_musb_exit(struct musb *musb)
{
	struct sprd_glue *glue = to_sprd_glue(musb->controller);

	clk_disable(&glue->clk);

	return 0;
}

static const struct musb_platform_ops sprd_musb_ops = {
	.init		= sprd_musb_init,
	.exit		= sprd_musb_exit,
	.enable		= sprd_musb_enable,
	.disable	= sprd_musb_disable,
};

static int sprd_gadget_handle_interrupts(struct udevice *dev)
{
	struct sprd_glue *glue = dev_get_priv(dev);

	glue->mdata.host->isr(0, glue->mdata.host);

	return 0;
}

static const struct usb_gadget_generic_ops sprd_gadget_ops = {
	.handle_interrupts	= sprd_gadget_handle_interrupts,
};

static int sprd_musb_probe(struct udevice *dev)
{
	struct sprd_glue *glue = dev_get_priv(dev);
	struct musb_host_data *host = &glue->mdata;
	struct musb_hdrc_platform_data pdata;
	ofnode phy_node, aon_node;
	void *base = dev_read_addr_ptr(dev);
	u64 anag2_addr;
	int ret;

	if (!base)
		return -EINVAL;

	ret = clk_get_by_name(dev, "core_clk", &glue->clk);
	if (ret) {
		dev_err(dev, "failed to get core clock: %d\n", ret);
		return ret;
	}

	phy_node = ofnode_parse_phandle(dev_ofnode(dev), "usb-phy", 0);
	if (!ofnode_valid(phy_node)) {
		dev_err(dev, "missing usb-phy phandle\n");
		return -EINVAL;
	}

	glue->hsphy = (void __iomem *)ofnode_get_addr(phy_node);
	if (!glue->hsphy)
		return -EINVAL;

	aon_node = ofnode_parse_phandle(phy_node, "sprd,syscon-enable", 0);
	if (!ofnode_valid(aon_node)) {
		dev_err(dev, "missing sprd,syscon-enable phandle\n");
		return -EINVAL;
	}

	glue->aon_apb = (void __iomem *)ofnode_get_addr(aon_node);
	if (!glue->aon_apb)
		return -EINVAL;

	/*
	 * sprd,syscon-anag2 is an inline <addr size> reg on the phy node, not
	 * a phandle. Pull its base for the UTMI_CTL1 programming above.
	 */
	ret = ofnode_read_u64_index(phy_node, "sprd,syscon-anag2", 0,
				    &anag2_addr);
	if (ret) {
		dev_err(dev, "missing sprd,syscon-anag2: %d\n", ret);
		return ret;
	}

	glue->ana_g2 = (void __iomem *)(uintptr_t)anag2_addr;

	memset(&pdata, 0, sizeof(pdata));
	pdata.mode = MUSB_PERIPHERAL;
	pdata.power = 250;
	pdata.platform_ops = &sprd_musb_ops;
	pdata.config = &sprd_musb_config;

	host->host = musb_init_controller(&pdata, &glue->dev, base);
	if (!host->host)
		return -EIO;

	return usb_add_gadget_udc(&glue->dev, &host->host->g);
}

static int sprd_musb_remove(struct udevice *dev)
{
	struct sprd_glue *glue = dev_get_priv(dev);
	struct musb_host_data *host = &glue->mdata;

	usb_del_gadget_udc(&host->host->g);
	musb_stop(host->host);
	free(host->host);
	host->host = NULL;

	return 0;
}

static const struct udevice_id sprd_musb_ids[] = {
	{ .compatible = "sprd,sharkl5pro-musb" },
	{ .compatible = "sprd,sharkl3-musb" },
	{ }
};

U_BOOT_DRIVER(sprd_musb) = {
	.name		= "sprd_musb",
	.id		= UCLASS_USB_GADGET_GENERIC,
	.of_match	= sprd_musb_ids,
	.probe		= sprd_musb_probe,
	.remove		= sprd_musb_remove,
	.ops		= &sprd_gadget_ops,
	.plat_auto	= sizeof(struct usb_plat),
	.priv_auto	= sizeof(struct sprd_glue),
};
