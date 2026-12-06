/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */
/*
 * Qualcomm Diwali (SM7450) GCC clock, reset and power-domain IDs.
 *
 * The IDs match the downstream qcom,gcc-diwali.h binding.  Only the
 * identifiers implemented by the Linux bring-up GCC driver and the U-Boot
 * clock driver are listed here; the rest of the Diwali GCC block is not
 * described by this project yet.
 */

#ifndef _DT_BINDINGS_CLK_QCOM_GCC_DIWALI_H
#define _DT_BINDINGS_CLK_QCOM_GCC_DIWALI_H

/* GCC clocks */
#define GCC_GPLL0					0
#define GCC_GPLL0_OUT_EVEN				1
#define GCC_AGGRE_UFS_PHY_AXI_CLK			5
#define GCC_AGGRE_USB3_PRIM_AXI_CLK			6
#define GCC_CFG_NOC_USB3_PRIM_AXI_CLK			13
#define GCC_EUSB3_0_CLKREF_EN				20
#define GCC_UFS_0_CLKREF_EN				100
#define GCC_UFS_PHY_AHB_CLK				101
#define GCC_UFS_PHY_AXI_CLK				102
#define GCC_UFS_PHY_AXI_CLK_SRC				103
#define GCC_UFS_PHY_ICE_CORE_CLK			104
#define GCC_UFS_PHY_ICE_CORE_CLK_SRC			105
#define GCC_UFS_PHY_PHY_AUX_CLK				106
#define GCC_UFS_PHY_PHY_AUX_CLK_SRC			107
#define GCC_UFS_PHY_RX_SYMBOL_0_CLK			108
#define GCC_UFS_PHY_RX_SYMBOL_0_CLK_SRC			109
#define GCC_UFS_PHY_RX_SYMBOL_1_CLK			110
#define GCC_UFS_PHY_RX_SYMBOL_1_CLK_SRC			111
#define GCC_UFS_PHY_TX_SYMBOL_0_CLK			112
#define GCC_UFS_PHY_TX_SYMBOL_0_CLK_SRC			113
#define GCC_UFS_PHY_UNIPRO_CORE_CLK			114
#define GCC_UFS_PHY_UNIPRO_CORE_CLK_SRC			115
#define GCC_USB30_PRIM_MASTER_CLK			116
#define GCC_USB30_PRIM_MASTER_CLK_SRC			117
#define GCC_USB30_PRIM_MOCK_UTMI_CLK			118
#define GCC_USB30_PRIM_MOCK_UTMI_CLK_SRC		119
#define GCC_USB30_PRIM_MOCK_UTMI_POSTDIV_CLK_SRC	120
#define GCC_USB30_PRIM_SLEEP_CLK			121
#define GCC_AGGRE_UFS_PHY_AXI_HW_CTL_CLK		132
#define GCC_UFS_PHY_AXI_HW_CTL_CLK			133
#define GCC_UFS_PHY_ICE_CORE_HW_CTL_CLK			134
#define GCC_UFS_PHY_PHY_AUX_HW_CTL_CLK			135
#define GCC_UFS_PHY_UNIPRO_CORE_HW_CTL_CLK		136

/* GCC power domains */
#define GCC_UFS_PHY_GDSC				1
#define GCC_USB30_PRIM_GDSC				2

/* GCC resets */
#define GCC_UFS_PHY_BCR					14
#define GCC_USB30_PRIM_BCR				15
#define GCC_QUSB2PHY_PRIM_BCR				27

#endif /* _DT_BINDINGS_CLK_QCOM_GCC_DIWALI_H */
