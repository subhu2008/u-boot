// SPDX-License-Identifier: BSD-3-Clause
/*
 * Clock driver for Qualcomm Diwali (SM7450) GCC
 *
 * Minimal subset of the Diwali global clock controller: the UFS host and
 * PHY clocks, resets and GDSC, plus the USB30 primary clocks and GDSC used
 * by the U-Boot host/gadget stack.
 *
 * GPLL0 is left running by ABL at 600 MHz (main) / 300 MHz (even).  The
 * driver only votes for it when the lock bit is clear; the RCG tables below
 * assume that rate, like the Linux gcc-diwali driver does.
 */

#include <clk-uclass.h>
#include <dm.h>
#include <errno.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/iopoll.h>

#include <dt-bindings/clock/qcom,gcc-diwali.h>

#include "clock-qcom.h"

#define GPLL0_MODE_REG		0x0
#define GPLL0_ACTIVE_REG	0x62018

#define UFS_PHY_GDSCR		0x87004
#define USB30_PRIM_GDSCR	0x49004

#define GDSC_POWER_UP_US	100000

#define UFS_PHY_AXI_RCG		0x8702c
#define UFS_PHY_ICE_RCG		0x87074
#define UFS_PHY_UNIPRO_RCG	0x8708c
#define UFS_PHY_PHY_AUX_RCG	0x870a8
#define USB30_PRIM_MASTER_RCG	0x49028
#define USB30_PRIM_MOCK_RCG	0x49040

/*
 * Frequency tables use GPLL0 main at 600 MHz and GPLL0 even at 300 MHz.
 * The pre-divider encoding is the one used by U-Boot's F() macro.
 */
static const struct freq_tbl ftbl_ufs_phy_axi[] = {
	F(25000000, CFG_CLK_SRC_GPLL0_EVEN, 12, 0, 0),
	F(75000000, CFG_CLK_SRC_GPLL0_EVEN, 4, 0, 0),
	F(150000000, CFG_CLK_SRC_GPLL0, 4, 0, 0),
	F(300000000, CFG_CLK_SRC_GPLL0, 2, 0, 0),
	{ }
};

static const struct freq_tbl ftbl_ufs_phy_core[] = {
	F(75000000, CFG_CLK_SRC_GPLL0_EVEN, 4, 0, 0),
	F(150000000, CFG_CLK_SRC_GPLL0, 4, 0, 0),
	F(300000000, CFG_CLK_SRC_GPLL0, 2, 0, 0),
	{ }
};

static const struct freq_tbl ftbl_ufs_phy_phy_aux[] = {
	F(19200000, CFG_CLK_SRC_CXO, 1, 0, 0),
	{ }
};

static const struct freq_tbl ftbl_usb30_prim_master[] = {
	F(66666667, CFG_CLK_SRC_GPLL0_EVEN, 4.5, 0, 0),
	F(133333333, CFG_CLK_SRC_GPLL0, 4.5, 0, 0),
	F(200000000, CFG_CLK_SRC_GPLL0, 3, 0, 0),
	F(240000000, CFG_CLK_SRC_GPLL0, 2.5, 0, 0),
	{ }
};

static bool ufs_configured;
static bool usb_configured;

/* Vote for GPLL0 only if the bootloader left it unlocked. */
static void diwali_gpll0_enable(phys_addr_t base)
{
	u32 val;

	if (readl(base + GPLL0_MODE_REG) & BIT(31))
		return;

	setbits_le32(base + GPLL0_ACTIVE_REG, BIT(0));
	if (readl_poll_timeout(base + GPLL0_MODE_REG, val, val & BIT(31),
			       GDSC_POWER_UP_US))
		printf("diwali-gcc: GPLL0 is not locked\n");
}

/*
 * Program the UFS roots before the first UFS gate is enabled.  The UFS
 * GDSC is powered through the standard DM power-domain path, so it is
 * already up when the consumer device probes and enables its first clock.
 * The GCC registers live in the always-on core domain, so reading the
 * GDSC status here is safe even if the power domain failed to come up.
 */
static void diwali_ufs_setup(struct msm_clk_priv *priv)
{
	const struct freq_tbl *freq;

	if (ufs_configured)
		return;
	ufs_configured = true;

	/*
	 * CFG_GDSCR (gdscr + 4) carries the power-up/down status for this
	 * GDSC type: bit 16 set means powered, bit 15 set means collapsed.
	 */
	printf("M55XQ-GCC: UFS clock setup (GDSC=%#010x CFG=%#010x)\n",
	       readl(priv->base + UFS_PHY_GDSCR),
	       readl(priv->base + UFS_PHY_GDSCR + 4));

	diwali_gpll0_enable(priv->base);

	freq = qcom_find_freq(ftbl_ufs_phy_axi, 300000000);
	if (!freq)
		return;
	clk_rcg_set_rate_mnd(priv->base, UFS_PHY_AXI_RCG, freq->pre_div,
			     freq->m, freq->n, freq->src, 8);

	freq = qcom_find_freq(ftbl_ufs_phy_core, 300000000);
	if (!freq)
		return;
	clk_rcg_set_rate_mnd(priv->base, UFS_PHY_ICE_RCG, freq->pre_div,
			     freq->m, freq->n, freq->src, 0);
	clk_rcg_set_rate_mnd(priv->base, UFS_PHY_UNIPRO_RCG, freq->pre_div,
			     freq->m, freq->n, freq->src, 0);

	freq = qcom_find_freq(ftbl_ufs_phy_phy_aux, 19200000);
	if (!freq)
		return;
	clk_rcg_set_rate_mnd(priv->base, UFS_PHY_PHY_AUX_RCG, freq->pre_div,
			     freq->m, freq->n, freq->src, 0);

	printf("M55XQ-GCC: UFS roots programmed\n");
}

static void diwali_usb_setup(struct msm_clk_priv *priv)
{
	const struct freq_tbl *freq;

	if (usb_configured)
		return;
	usb_configured = true;

	diwali_gpll0_enable(priv->base);

	freq = qcom_find_freq(ftbl_usb30_prim_master, 200000000);
	if (!freq)
		return;
	clk_rcg_set_rate_mnd(priv->base, USB30_PRIM_MASTER_RCG,
			     freq->pre_div, freq->m, freq->n, freq->src, 8);

	/* MOCK_UTMI is the always-on CXO divided by one. */
	clk_rcg_set_rate(priv->base, USB30_PRIM_MOCK_RCG, 0,
			 CFG_CLK_SRC_CXO);
}

static int diwali_enable(struct clk *clk)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);

	switch (clk->id) {
	case GCC_AGGRE_UFS_PHY_AXI_CLK:
	case GCC_UFS_0_CLKREF_EN:
	case GCC_UFS_PHY_AHB_CLK:
	case GCC_UFS_PHY_AXI_CLK:
	case GCC_UFS_PHY_PHY_AUX_CLK:
	case GCC_UFS_PHY_RX_SYMBOL_0_CLK:
	case GCC_UFS_PHY_RX_SYMBOL_1_CLK:
	case GCC_UFS_PHY_TX_SYMBOL_0_CLK:
	case GCC_UFS_PHY_UNIPRO_CORE_CLK:
		diwali_ufs_setup(priv);
		break;
	case GCC_AGGRE_USB3_PRIM_AXI_CLK:
	case GCC_CFG_NOC_USB3_PRIM_AXI_CLK:
	case GCC_EUSB3_0_CLKREF_EN:
	case GCC_USB30_PRIM_MASTER_CLK:
	case GCC_USB30_PRIM_MOCK_UTMI_CLK:
	case GCC_USB30_PRIM_SLEEP_CLK:
		diwali_usb_setup(priv);
		break;
	default:
		break;
	}

	return qcom_gate_clk_en(priv, clk->id);
}

static ulong diwali_set_rate(struct clk *clk, ulong rate)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	const struct freq_tbl *freq;

	diwali_gpll0_enable(priv->base);

	switch (clk->id) {
	case GCC_UFS_PHY_AXI_CLK:
		freq = qcom_find_freq(ftbl_ufs_phy_axi, rate);
		if (!freq)
			return rate;
		clk_rcg_set_rate_mnd(priv->base, UFS_PHY_AXI_RCG,
				     freq->pre_div, freq->m, freq->n,
				     freq->src, 8);
		return freq->freq;
	case GCC_UFS_PHY_ICE_CORE_CLK:
		freq = qcom_find_freq(ftbl_ufs_phy_core, rate);
		if (!freq)
			return rate;
		clk_rcg_set_rate_mnd(priv->base, UFS_PHY_ICE_RCG,
				     freq->pre_div, freq->m, freq->n,
				     freq->src, 0);
		return freq->freq;
	case GCC_UFS_PHY_UNIPRO_CORE_CLK:
		freq = qcom_find_freq(ftbl_ufs_phy_core, rate);
		if (!freq)
			return rate;
		clk_rcg_set_rate_mnd(priv->base, UFS_PHY_UNIPRO_RCG,
				     freq->pre_div, freq->m, freq->n,
				     freq->src, 0);
		return freq->freq;
	case GCC_UFS_PHY_PHY_AUX_CLK:
		freq = qcom_find_freq(ftbl_ufs_phy_phy_aux, rate);
		if (!freq)
			return rate;
		clk_rcg_set_rate_mnd(priv->base, UFS_PHY_PHY_AUX_RCG,
				     freq->pre_div, freq->m, freq->n,
				     freq->src, 0);
		return freq->freq;
	case GCC_USB30_PRIM_MASTER_CLK:
		freq = qcom_find_freq(ftbl_usb30_prim_master, rate);
		if (!freq)
			return rate;
		clk_rcg_set_rate_mnd(priv->base, USB30_PRIM_MASTER_RCG,
				     freq->pre_div, freq->m, freq->n,
				     freq->src, 8);
		return freq->freq;
	case GCC_USB30_PRIM_MOCK_UTMI_CLK:
		clk_rcg_set_rate(priv->base, USB30_PRIM_MOCK_RCG, 0,
				 CFG_CLK_SRC_CXO);
		return 19200000;
	default:
		return rate;
	}
}

static const struct gate_clk diwali_clks[] = {
	GATE_CLK(GCC_AGGRE_UFS_PHY_AXI_CLK,		0x870d4, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB3_PRIM_AXI_CLK,		0x49088, BIT(0)),
	GATE_CLK(GCC_CFG_NOC_USB3_PRIM_AXI_CLK,		0x49084, BIT(0)),
	GATE_CLK(GCC_EUSB3_0_CLKREF_EN,			0x9c00c, BIT(0)),
	GATE_CLK(GCC_UFS_0_CLKREF_EN,			0x9c000, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_AHB_CLK,			0x87020, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_AXI_CLK,			0x87018, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_AXI_HW_CTL_CLK,		0x87018, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_ICE_CORE_CLK,		0x8706c, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_ICE_CORE_HW_CTL_CLK,	0x8706c, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_PHY_AUX_CLK,		0x870a4, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_PHY_AUX_HW_CTL_CLK,	0x870a4, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_RX_SYMBOL_0_CLK,		0x87028, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_RX_SYMBOL_1_CLK,		0x870c0, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_TX_SYMBOL_0_CLK,		0x87024, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_UNIPRO_CORE_CLK,		0x87064, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_UNIPRO_CORE_HW_CTL_CLK,	0x87064, BIT(1)),
	GATE_CLK(GCC_USB30_PRIM_MASTER_CLK,		0x49018, BIT(0)),
	GATE_CLK(GCC_USB30_PRIM_MOCK_UTMI_CLK,		0x49024, BIT(0)),
	GATE_CLK(GCC_USB30_PRIM_SLEEP_CLK,		0x49020, BIT(0)),
};

static const struct qcom_reset_map diwali_resets[] = {
	[GCC_UFS_PHY_BCR] = { 0x87000 },
	[GCC_USB30_PRIM_BCR] = { 0x49000 },
	[GCC_QUSB2PHY_PRIM_BCR] = { 0x22000 },
};

/*
 * Both Diwali GDSCs report power state in the CFG_GDSCR register
 * (gdscr + 0x4), not in bit 31 of the control register.  Linux
 * gcc-sm4450 marks both domains POLL_CFG_GDSCR, so use the same
 * status path here; otherwise qcom_power_on() polls a bit that the
 * hardware does not implement and times out on a healthy domain.
 */
static const struct qcom_power_map diwali_gdscs[] = {
	[GCC_UFS_PHY_GDSC] = { UFS_PHY_GDSCR,
			       POLL_CFG_GDSCR | RETAIN_FF_ENABLE },
	[GCC_USB30_PRIM_GDSC] = { USB30_PRIM_GDSCR,
				  POLL_CFG_GDSCR | RETAIN_FF_ENABLE },
};

static struct msm_clk_data diwali_gcc_data = {
	.power_domains = diwali_gdscs,
	.num_power_domains = ARRAY_SIZE(diwali_gdscs),
	.clks = diwali_clks,
	.num_clks = ARRAY_SIZE(diwali_clks),
	.resets = diwali_resets,
	.num_resets = ARRAY_SIZE(diwali_resets),

	.enable = diwali_enable,
	.set_rate = diwali_set_rate,
};

static const struct udevice_id gcc_diwali_of_match[] = {
	{
		.compatible = "qcom,diwali-gcc",
		.data = (ulong)&diwali_gcc_data,
	},
	{ }
};

U_BOOT_DRIVER(gcc_diwali) = {
	.name = "gcc_diwali",
	.id = UCLASS_NOP,
	.of_match = gcc_diwali_of_match,
	.bind = qcom_cc_bind,
	.flags = DM_FLAG_PRE_RELOC | DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
