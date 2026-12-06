// SPDX-License-Identifier: GPL-2.0+
/*
 * Common initialisation for Qualcomm Snapdragon boards.
 * U-Boot proper only, see mem_map.c and dram.c for parts shared with SPL
 *
 * Copyright (c) 2024 Linaro Ltd.
 * Author: Casey Connolly <casey.connolly@linaro.org>
 */

#define LOG_CATEGORY LOGC_BOARD
#define pr_fmt(fmt) "QCOM: " fmt

#include <asm/io.h>
#include <asm/psci.h>
#include <command.h>
#include <cpu_func.h>
#include <dm/device.h>
#include <dm/device-internal.h>
#include <dm/ofnode.h>
#include <dm/uclass.h>
#include <dwc3-uboot.h>
#include <env.h>
#include <fdt_support.h>
#include <init.h>
#include <linux/arm-smccc.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/libfdt.h>
#include <linux/psci.h>
#include <linux/sizes.h>
#include <lmb.h>
#include <malloc.h>
#include <power/pmic.h>
#include <power/regulator.h>
#include <scsi.h>
#include <soc/qcom/smem.h>
#include <sort.h>
#include <time.h>

#include "qcom-priv.h"

enum qcom_boot_source qcom_boot_source __section(".data") = 0;
enum qcom_memmap_source qcom_memmap_source __section(".data") = 0;

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
/*
 * Bring-up diagnostics for the Samsung M55XQ (SM7450).  There is no UART
 * adapter, so the panel is the only observation channel.  ABL leaves its
 * continuous-splash display scanning out of the framebuffer, so we can
 * write pixels directly without depending on the video uclass or on the
 * console being up.
 *
 * The panel shows two rows of 84x84 white squares.  Count each row from
 * the left; the highest numbered square in a row is the last point
 * reached.  Row 1, at y=80, covers the pre-relocation FDT setup:
 *
 *   1  board_fdt_blob_setup() entry (the panel is cleared first)
 *   2  the internal and external FDT pointers were fetched
 *   3  both FDT headers were checked
 *   4  reached the internal-FDT memory parse
 *   5  reached the external-FDT memory parse
 *   6  both memory parse attempts returned
 *   7  the memory map was accepted (past the panic checks)
 *   8  board_fdt_blob_setup() finished, PSCI fixup included
 *
 * Row 2, at y=200, covers the later init stages:
 *
 *   1  dm_init_and_scan() finished (DM scan/bind done)
 *   2  board_init(), after DM autoprobe
 *   3  just before console_init_r() (stdio/serial devices are up)
 *   4  board_late_init() entry (console init done)
 *   5  board_late_init() finished (init sequence done)
 *
 * Three full-width bars follow below the squares:
 *
 *   y 240..247  bootcmd's "mark" command, after main_loop started
 *   y 320..327  bootmenu entered (after its clear-screen)
 *   y 400..407  menu_get_choice() returned (timer/input loop worked)
 *
 * All markers are white (a8b8g8r8, 0x00ffffff).  Row 1 is written with
 * the MMU off, so it does not flush caches; row 2 and the bars are
 * written after caches are enabled and are flushed explicitly.
 */
#define M55XQ_DIAG_FB_BASE	0xb8000000UL
#define M55XQ_DIAG_FB_WIDTH	1080
#define M55XQ_DIAG_FB_STRIDE	4320
#define M55XQ_DIAG_FB_HEIGHT	2400
#define M55XQ_DIAG_WHITE	0x00ffffff

#define M55XQ_DIAG_SQ_X		40
#define M55XQ_DIAG_SQ_Y_EARLY	80
#define M55XQ_DIAG_SQ_Y_LATE	200
#define M55XQ_DIAG_SQ_SIZE	84
#define M55XQ_DIAG_SQ_PITCH	124
#define M55XQ_DIAG_SQ_MAX	8

void m55xq_diag_bar(int y);
void m55xq_diag_stage(int row, int index);

static void m55xq_diag_fill(int y, int rows)
{
	u32 *p = (u32 *)(M55XQ_DIAG_FB_BASE + (ulong)y * M55XQ_DIAG_FB_STRIDE);
	u32 *end = p + (size_t)rows * M55XQ_DIAG_FB_WIDTH;

	for (; p < end; p++)
		*p = M55XQ_DIAG_WHITE;
}

static void m55xq_diag_clear(void)
{
	memset((void *)M55XQ_DIAG_FB_BASE, 0,
	       (size_t)M55XQ_DIAG_FB_HEIGHT * M55XQ_DIAG_FB_STRIDE);
}

static void m55xq_diag_square(int row, int index)
{
	int y = row ? M55XQ_DIAG_SQ_Y_LATE : M55XQ_DIAG_SQ_Y_EARLY;
	int x = M55XQ_DIAG_SQ_X + index * M55XQ_DIAG_SQ_PITCH;
	u32 *line = (u32 *)(M55XQ_DIAG_FB_BASE +
			    (ulong)y * M55XQ_DIAG_FB_STRIDE +
			    (ulong)x * 4);
	int i, j;

	for (i = 0; i < M55XQ_DIAG_SQ_SIZE; i++) {
		for (j = 0; j < M55XQ_DIAG_SQ_SIZE; j++)
			line[j] = M55XQ_DIAG_WHITE;
		line = (u32 *)((ulong)line + M55XQ_DIAG_FB_STRIDE);
	}
}

void m55xq_diag_stage(int row, int index)
{
	int y = row ? M55XQ_DIAG_SQ_Y_LATE : M55XQ_DIAG_SQ_Y_EARLY;
	ulong start;

	if (index < 0 || index >= M55XQ_DIAG_SQ_MAX)
		return;

	m55xq_diag_square(row, index);

	/*
	 * The early row is written before the MMU and caches are enabled,
	 * so the write already reaches DRAM directly.  Do not issue cache
	 * maintenance there: it is unnecessary and the MMU-off path is a
	 * suspect in the first-light hang.  The later row runs with caches
	 * on and must be flushed.
	 */
	if (!row)
		return;

	start = M55XQ_DIAG_FB_BASE + (ulong)y * M55XQ_DIAG_FB_STRIDE;
	flush_dcache_range(start,
			   start + (ulong)M55XQ_DIAG_SQ_SIZE *
				   M55XQ_DIAG_FB_STRIDE);
}

void m55xq_diag_bar(int y)
{
	ulong start = M55XQ_DIAG_FB_BASE + (ulong)y * M55XQ_DIAG_FB_STRIDE;

	m55xq_diag_fill(y, 8);
	flush_dcache_range(start, start + 8 * M55XQ_DIAG_FB_STRIDE);
}
#endif

#if defined(CONFIG_M55XQ_REBOOT_MODE)
/*
 * Samsung's Qualcomm ABL does not look at the legacy Exynos IMEM cookie to
 * decide what to boot next.  It reads the PON restart reason from the PMK8350
 * SDAM block instead:
 *
 *   PMK8350 SID 0, SDAM base 0x7100, offset 0x48, bits <1 7>
 *   -> SPMI register 0x7148, mask 0xfe, value = reason << 1
 *
 * The stock kernel writes both the SDAM reason and the SEC IMEM cookie for
 * normal, recovery and bootloader.  It leaves IMEM alone for download mode,
 * so do the same here.  A plain PSCI SYSTEM_RESET is used afterwards; the
 * PMIC/RTC state survives that reset, which is exactly what ABL reads.
 */
#define M55XQ_SDAM_REASON_REG		0x7148
#define M55XQ_SDAM_REASON_MASK		0xfe

#define M55XQ_IMEM_RESTART_REASON	0x146aa65cUL

/* Samsung PON restart reasons (SDAM), from qpnp-power-on.h. */
#define M55XQ_PON_REASON_RECOVERY	0x01
#define M55XQ_PON_REASON_BOOTLOADER	0x02
#define M55XQ_PON_REASON_NORMALBOOT	0x14
#define M55XQ_PON_REASON_DOWNLOAD	0x15

/* Samsung SEC restart reasons (IMEM), from sec_qc_rbcmd.h. */
#define M55XQ_SEC_REASON_NORMAL		0x00000000
#define M55XQ_SEC_REASON_BOOTLOADER	0x77665500
#define M55XQ_SEC_REASON_RECOVERY	0x77665502

struct m55xq_reboot_reason {
	const char *name;
	u8 pon;
	u32 sec;
	bool write_sec;
};

static const struct m55xq_reboot_reason m55xq_reboot_reasons[] = {
	{
		.name = "normal",
		.pon = M55XQ_PON_REASON_NORMALBOOT,
		.sec = M55XQ_SEC_REASON_NORMAL,
		.write_sec = true,
	},
	{
		.name = "recovery",
		.pon = M55XQ_PON_REASON_RECOVERY,
		.sec = M55XQ_SEC_REASON_RECOVERY,
		.write_sec = true,
	},
	{
		.name = "bootloader",
		.pon = M55XQ_PON_REASON_BOOTLOADER,
		.sec = M55XQ_SEC_REASON_BOOTLOADER,
		.write_sec = true,
	},
	{
		.name = "download",
		.pon = M55XQ_PON_REASON_DOWNLOAD,
		.sec = 0,
		.write_sec = false,
	},
};

static int m55xq_get_pmic(struct udevice **pmic)
{
	int ret;

	ret = pmic_get("pmic@0", pmic);
	if (ret) {
		printf("m55xq: cannot get PMIC pmic@0: %d\n", ret);
		return ret;
	}

	return 0;
}

static int m55xq_show_restart_reason(void)
{
	struct udevice *pmic;
	u32 imem;
	int sdam, ret;

	ret = m55xq_get_pmic(&pmic);
	if (ret)
		return ret;

	sdam = pmic_reg_read(pmic, M55XQ_SDAM_REASON_REG);
	if (sdam < 0) {
		printf("m55xq: SDAM read failed: %d\n", sdam);
		return sdam;
	}

	imem = readl((void *)M55XQ_IMEM_RESTART_REASON);

	printf("m55xq: SDAM[%#x] = %#04x (reason %#04x), IMEM[%#lx] = %#010x\n",
	       M55XQ_SDAM_REASON_REG, sdam,
	       (sdam & M55XQ_SDAM_REASON_MASK) >> 1,
	       M55XQ_IMEM_RESTART_REASON, imem);

	return 0;
}

static int m55xq_set_restart_reason(int mode)
{
	const struct m55xq_reboot_reason *r = &m55xq_reboot_reasons[mode];
	struct udevice *pmic;
	u32 value;
	int sdam, ret;

	ret = m55xq_get_pmic(&pmic);
	if (ret)
		return ret;

	sdam = pmic_reg_read(pmic, M55XQ_SDAM_REASON_REG);
	if (sdam < 0) {
		printf("m55xq: SDAM read failed: %d\n", sdam);
		return sdam;
	}

	value = ((u32)sdam & ~M55XQ_SDAM_REASON_MASK) |
		((u32)r->pon << 1);

	ret = pmic_reg_write(pmic, M55XQ_SDAM_REASON_REG, value);
	if (ret) {
		printf("m55xq: SDAM write failed: %d\n", ret);
		return ret;
	}

	if (r->write_sec) {
		writel(r->sec, (void *)M55XQ_IMEM_RESTART_REASON);
		/*
		 * IMEM is mapped MT_DEVICE_NGNRNE in this port, so the flush
		 * is not strictly required.  Keep it: the reset must never
		 * race a cached write on a future mapping change.
		 */
		flush_dcache_range(M55XQ_IMEM_RESTART_REASON,
				   M55XQ_IMEM_RESTART_REASON +
				   sizeof(u32));
	}

	printf("m55xq: reboot mode %s: SDAM[%#x] 0x%02x -> 0x%02x",
	       r->name, M55XQ_SDAM_REASON_REG, sdam, value);
	if (r->write_sec)
		printf(", IMEM[%#lx] = %#010x", M55XQ_IMEM_RESTART_REASON,
		       r->sec);
	else
		printf(", IMEM untouched");
	printf("\n");

	/* Read back so the panel shows whether the PMIC accepted the write. */
	sdam = pmic_reg_read(pmic, M55XQ_SDAM_REASON_REG);
	if (sdam < 0) {
		printf("m55xq: SDAM read-back failed: %d\n", sdam);
		return sdam;
	}
	if (((u32)sdam & M55XQ_SDAM_REASON_MASK) != ((u32)r->pon << 1)) {
		printf("m55xq: SDAM read-back mismatch: %#04x\n", sdam);
		return -EIO;
	}
	if (r->write_sec &&
	    readl((void *)M55XQ_IMEM_RESTART_REASON) != r->sec) {
		printf("m55xq: IMEM read-back mismatch\n");
		return -EIO;
	}

	return 0;
}

static int do_m55xq_reboot_mode(struct cmd_tbl *cmdtp, int flag, int argc,
				char *const argv[])
{
	int i, ret;

	if (argc == 1)
		return m55xq_show_restart_reason() ? CMD_RET_FAILURE :
						     CMD_RET_SUCCESS;
	if (argc != 2)
		return CMD_RET_USAGE;

	for (i = 0; i < ARRAY_SIZE(m55xq_reboot_reasons); i++) {
		if (!strcmp(argv[1], m55xq_reboot_reasons[i].name)) {
			ret = m55xq_set_restart_reason(i);
			return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
		}
	}

	printf("m55xq: unknown reboot mode '%s'\n", argv[1]);
	return CMD_RET_USAGE;
}

U_BOOT_CMD(m55xq_reboot_mode, 2, 0, do_m55xq_reboot_mode,
	   "set the Samsung ABL restart reason",
	   "<normal|recovery|bootloader|download>\n"
	   "    Write the PMK8350 SDAM restart reason that ABL reads after a\n"
	   "    reset.  Also write the SEC IMEM cookie for normal, recovery\n"
	   "    and bootloader, matching the stock Samsung kernel driver.\n"
	   "    Download mode leaves IMEM untouched, exactly like stock.\n"
	   "m55xq_reboot_mode\n"
	   "    Show the current SDAM reason and IMEM cookie without writing.");
#endif

#if defined(CONFIG_M55XQ_POWEROFF)
/*
 * Power off the phone the same way the stock Linux kernel does.
 *
 * PSCI SYSTEM_OFF does not reach the PMIC on this platform: the secure
 * firmware either rejects it or resets the SoC, so the phone boots again.
 * The stock poweroff path instead configures the PMK8350 PON block so that
 * releasing PS_HOLD means "shutdown", then asks the Qualcomm SCM to
 * deassert PS_HOLD (SMC 0xC2000902).  That call is expected never to
 * return; if it does, print the result and let the menu come back.
 *
 * PMK8350 PON registers, from the stock pon_hlos@1300 node:
 *   0x1305  PON_PERPH_SUBTYPE
 *   GEN3:     0x1352 PS_HOLD_RST_CTL, 0x1353 PS_HOLD_RST_CTL2
 *   legacy:   0x135a PS_HOLD_RST_CTL, 0x135b PS_HOLD_RST_CTL2
 */
#define M55XQ_PON_BASE			0x1300
#define M55XQ_PON_PERPH_SUBTYPE		(M55XQ_PON_BASE + 0x05)
#define M55XQ_PON_PS_HOLD_RST_CTL_GEN3	(M55XQ_PON_BASE + 0x52)
#define M55XQ_PON_PS_HOLD_RST_CTL2_GEN3	(M55XQ_PON_BASE + 0x53)
#define M55XQ_PON_PS_HOLD_RST_CTL_OLD	(M55XQ_PON_BASE + 0x5a)
#define M55XQ_PON_PS_HOLD_RST_CTL2_OLD	(M55XQ_PON_BASE + 0x5b)

#define M55XQ_PON_GEN3_PBS		0x08
#define M55XQ_PON_GEN3_HLOS		0x09
#define M55XQ_PON_RESET_EN		0x80
#define M55XQ_PON_POWER_OFF_MASK	0x0f
#define M55XQ_PON_POWER_OFF_SHUTDOWN	0x04

/* QCOM_SCM_SVC_PWR / QCOM_SCM_PWR_DEASSERT_PS_HOLD, SIP fast call, SMC64. */
#define M55XQ_SCM_PWR_DEASSERT_PS_HOLD	0xc2000902UL

static int m55xq_pmic_update_bits(struct udevice *pmic, uint reg,
				  uint mask, uint value)
{
	int old;

	old = pmic_reg_read(pmic, reg);
	if (old < 0)
		return old;

	return pmic_reg_write(pmic, reg, (old & ~mask) | (value & mask));
}

static int m55xq_poweroff(void)
{
	struct arm_smccc_res res;
	struct udevice *pmic;
	u32 ctl, ctl2;
	int subtype, ctl_val, ctl2_val, ret;

	/*
	 * Leave a normal-boot reason behind first.  If the PS_HOLD release
	 * turns into a reset instead of a shutdown, ABL must boot Android
	 * rather than recovery.
	 */
	ret = m55xq_set_restart_reason(0);
	if (ret)
		return ret;

	ret = m55xq_get_pmic(&pmic);
	if (ret)
		return ret;

	subtype = pmic_reg_read(pmic, M55XQ_PON_PERPH_SUBTYPE);
	if (subtype < 0) {
		printf("m55xq: PON subtype read failed: %d\n", subtype);
		return subtype;
	}

	if ((subtype & 0x0f) == M55XQ_PON_GEN3_PBS ||
	    (subtype & 0x0f) == M55XQ_PON_GEN3_HLOS) {
		ctl = M55XQ_PON_PS_HOLD_RST_CTL_GEN3;
		ctl2 = M55XQ_PON_PS_HOLD_RST_CTL2_GEN3;
	} else {
		ctl = M55XQ_PON_PS_HOLD_RST_CTL_OLD;
		ctl2 = M55XQ_PON_PS_HOLD_RST_CTL2_OLD;
	}

	printf("m55xq: PON subtype %#04x, power off via %#06x/%#06x\n",
	       subtype, ctl, ctl2);

	/* 1. Disable the PS_HOLD reset path while reconfiguring it. */
	ret = m55xq_pmic_update_bits(pmic, ctl2, M55XQ_PON_RESET_EN, 0);
	if (ret) {
		printf("m55xq: PON reset-disable failed: %d\n", ret);
		return ret;
	}

	/* 2. The PMIC needs 10 sleep-clock cycles (500 us) to settle. */
	udelay(500);

	/* 3. Select shutdown (0x04) in the low nibble of PS_HOLD_RST_CTL. */
	ret = m55xq_pmic_update_bits(pmic, ctl, M55XQ_PON_POWER_OFF_MASK,
				     M55XQ_PON_POWER_OFF_SHUTDOWN);
	if (ret) {
		printf("m55xq: PON shutdown-type write failed: %d\n", ret);
		return ret;
	}

	/* 4. Re-enable the PS_HOLD reset path. */
	ret = m55xq_pmic_update_bits(pmic, ctl2, M55XQ_PON_RESET_EN,
				     M55XQ_PON_RESET_EN);
	if (ret) {
		printf("m55xq: PON reset-enable failed: %d\n", ret);
		return ret;
	}

	ctl_val = pmic_reg_read(pmic, ctl);
	ctl2_val = pmic_reg_read(pmic, ctl2);
	printf("m55xq: PON %#06x = %#04x, %#06x = %#04x; deasserting PS_HOLD\n",
	       ctl, ctl_val, ctl2, ctl2_val);

	/*
	 * 5. Ask the secure monitor to deassert PS_HOLD.  This is the same
	 *    call the stock kernel makes from deassert_ps_hold().
	 */
	arm_smccc_smc(M55XQ_SCM_PWR_DEASSERT_PS_HOLD, 1, 0, 0, 0, 0, 0, 0,
		      &res);
	printf("m55xq: PS_HOLD SCM returned: a0=%#lx a1=%#lx a2=%#lx a3=%#lx\n",
	       res.a0, res.a1, res.a2, res.a3);

	return -EIO;
}

static int do_m55xq_poweroff(struct cmd_tbl *cmdtp, int flag, int argc,
			     char *const argv[])
{
	if (argc != 1)
		return CMD_RET_USAGE;

	return m55xq_poweroff() ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(m55xq_poweroff, 1, 0, do_m55xq_poweroff,
	   "power off the Samsung m55xq",
	   "\n"
	   "    Configure the PMK8350 PS_HOLD reset type for shutdown and\n"
	   "    deassert PS_HOLD through the Qualcomm SCM, matching the\n"
	   "    stock Linux poweroff path.  Does not return on success.");
#endif

#if defined(CONFIG_M55XQ_FASTBOOT)
/*
 * U-Boot fastboot gadget support for the Samsung m55xq.
 *
 * The boot menu uses the DWC3 controller as a USB host, while fastboot needs
 * the same controller as a peripheral.  The DTB fixes dr_mode = "host", so
 * switch the controller at run time through the glue wrapper.  U-Boot has no
 * PM7250B TCPM driver either, so force the PM7250B Type-C role through its
 * SPMI registers as the Linux qcom_pmic_typec driver would.
 *
 * PM7250B Type-C registers live in SPMI peripheral 0x15.  The offsets below
 * are from drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c:
 *   0x09 attach state, 0x0a state-machine status, 0x0b misc status,
 *   0x44 mode config, 0x52 source-current config.
 * pmic_reg_*() expect the peripheral ID in the high byte, hence 0x15xx.
 */
#define M55XQ_PM7250B_TYPEC_BASE	0x1500
#define M55XQ_TYPEC_ATTACH_STATE	(M55XQ_PM7250B_TYPEC_BASE + 0x09)
#define M55XQ_TYPEC_SM_STATUS		(M55XQ_PM7250B_TYPEC_BASE + 0x0a)
#define M55XQ_TYPEC_MISC_STATUS		(M55XQ_PM7250B_TYPEC_BASE + 0x0b)
#define M55XQ_TYPEC_MODE_CFG		(M55XQ_PM7250B_TYPEC_BASE + 0x44)
#define M55XQ_TYPEC_CURRSRC_CFG		(M55XQ_PM7250B_TYPEC_BASE + 0x52)

#define M55XQ_TYPEC_DISABLE_CMD		BIT(0)
#define M55XQ_TYPEC_EN_SNK_ONLY		BIT(1)
#define M55XQ_TYPEC_EN_SRC_ONLY		BIT(2)

#define M55XQ_TYPEC_MISC_CC_ATTACHED	BIT(0)
#define M55XQ_TYPEC_MISC_CC_ORIENTATION	BIT(1)
#define M55XQ_TYPEC_MISC_VBUS_DETECT	BIT(5)
#define M55XQ_TYPEC_MISC_SNK_SRC_MODE	BIT(6)

#define M55XQ_VBUS_REGULATOR		"usb-vbus-regulator@1100"
#define M55XQ_USB_GLUE_NAME		"usb@a600000"

static int m55xq_get_pm7250b(struct udevice **pmic)
{
	int ret;

	ret = pmic_get("pmic@8", pmic);
	if (ret)
		printf("m55xq: cannot get PMIC pmic@8: %d\n", ret);

	return ret;
}

static int m55xq_get_usb_glue(struct udevice **glue)
{
	struct uclass *uc;
	struct udevice *dev;
	int ret;

	ret = uclass_get_device_by_name(UCLASS_NOP, M55XQ_USB_GLUE_NAME, glue);
	if (!ret)
		return 0;

	/* Fall back to the compatible string if DM named the node differently. */
	ret = uclass_get(UCLASS_NOP, &uc);
	if (ret)
		return ret;

	uclass_foreach_dev(dev, uc) {
		if (!device_is_compatible(dev, "qcom,snps-dwc3"))
			continue;

		ret = device_probe(dev);
		if (ret)
			return ret;

		*glue = dev;
		return 0;
	}

	printf("m55xq: cannot find the DWC3 glue device: %d\n", ret);

	return -ENODEV;
}

static int m55xq_typec_set_mode(u8 mode)
{
	struct udevice *pmic;
	int ret;

	ret = m55xq_get_pm7250b(&pmic);
	if (ret)
		return ret;

	/* Disable the port first so the state machine restarts cleanly. */
	ret = pmic_reg_write(pmic, M55XQ_TYPEC_MODE_CFG,
			     M55XQ_TYPEC_DISABLE_CMD);
	if (ret) {
		printf("m55xq: Type-C disable failed: %d\n", ret);
		return ret;
	}

	mdelay(20);

	ret = pmic_reg_write(pmic, M55XQ_TYPEC_MODE_CFG, mode);
	if (ret) {
		printf("m55xq: Type-C mode write failed: %d\n", ret);
		return ret;
	}

	/* Advertise default USB source current (80 uA Rp) in host mode. */
	if (mode == M55XQ_TYPEC_EN_SRC_ONLY)
		ret = pmic_reg_write(pmic, M55XQ_TYPEC_CURRSRC_CFG, 0);

	return ret;
}

static int m55xq_usb_mode_show(void)
{
	struct udevice *glue, *child = NULL, *pmic;
	int attach, sm, misc, mode, ret;

	ret = m55xq_get_usb_glue(&glue);
	if (!ret) {
		device_find_first_child(glue, &child);
		printf("m55xq: DWC3 child %s (%s)\n",
		       child ? child->name : "none",
		       child && device_active(child) ? "active" : "inactive");
	}

	ret = m55xq_get_pm7250b(&pmic);
	if (ret)
		return ret;

	attach = pmic_reg_read(pmic, M55XQ_TYPEC_ATTACH_STATE);
	sm = pmic_reg_read(pmic, M55XQ_TYPEC_SM_STATUS);
	misc = pmic_reg_read(pmic, M55XQ_TYPEC_MISC_STATUS);
	mode = pmic_reg_read(pmic, M55XQ_TYPEC_MODE_CFG);
	if (attach < 0 || sm < 0 || misc < 0 || mode < 0) {
		printf("m55xq: PM7250B Type-C read failed\n");
		return -EIO;
	}

	printf("m55xq: PM7250B attach=%#04x sm=%#04x misc=%#04x mode=%#04x\n",
	       attach, sm, misc, mode);
	printf("m55xq: PM7250B attached=%d orient=%d vbus=%d role=%s\n",
	       !!(misc & M55XQ_TYPEC_MISC_CC_ATTACHED),
	       !!(misc & M55XQ_TYPEC_MISC_CC_ORIENTATION),
	       !!(misc & M55XQ_TYPEC_MISC_VBUS_DETECT),
	       (misc & M55XQ_TYPEC_MISC_SNK_SRC_MODE) ? "source" : "sink");

	return 0;
}

/*
 * Fastboot is allowed to touch exactly one GPT partition.  The same hook
 * also gates getvar partition-size/partition-type, so the PC can only
 * inspect the recovery partition.
 */
bool fastboot_block_partition_allowed(const char *part_name)
{
	return !strcmp(part_name, "recovery");
}

static int do_m55xq_usb_mode(struct cmd_tbl *cmdtp, int flag, int argc,
			     char *const argv[])
{
	struct udevice *glue, *vbus;
	bool host;
	int ret, vbus_ret;

	if (argc == 1)
		return m55xq_usb_mode_show() ? CMD_RET_FAILURE :
					       CMD_RET_SUCCESS;

	if (argc != 2)
		return CMD_RET_USAGE;

	if (!strcmp(argv[1], "host"))
		host = true;
	else if (!strcmp(argv[1], "peripheral"))
		host = false;
	else
		return CMD_RET_USAGE;

	ret = m55xq_get_usb_glue(&glue);
	if (ret)
		return CMD_RET_FAILURE;

	vbus_ret = regulator_get_by_devname(M55XQ_VBUS_REGULATOR, &vbus);
	if (vbus_ret)
		printf("m55xq: VBUS regulator %s unavailable: %d\n",
		       M55XQ_VBUS_REGULATOR, vbus_ret);

	if (!host && !vbus_ret) {
		printf("m55xq: disabling VBUS\n");
		regulator_set_enable(vbus, false);
	}

	printf("m55xq: forcing Type-C %s\n", host ? "source" : "sink");
	ret = m55xq_typec_set_mode(host ? M55XQ_TYPEC_EN_SRC_ONLY :
					 M55XQ_TYPEC_EN_SNK_ONLY);
	if (ret)
		return CMD_RET_FAILURE;

	/* Let the CC debounce and state machine settle. */
	mdelay(50);

	printf("m55xq: switching DWC3 to %s\n", host ? "host" : "peripheral");
	ret = dwc3_glue_set_mode(glue, host ? USB_DR_MODE_HOST :
					      USB_DR_MODE_PERIPHERAL);
	if (ret) {
		printf("m55xq: DWC3 mode switch failed: %d\n", ret);
		return CMD_RET_FAILURE;
	}

	if (host && !vbus_ret) {
		printf("m55xq: enabling VBUS\n");
		regulator_set_enable(vbus, true);
	}

	return m55xq_usb_mode_show() ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(m55xq_usb_mode, 2, 0, do_m55xq_usb_mode,
	   "switch or show the Samsung m55xq USB role",
	   "[host|peripheral]\n"
	   "    Without an argument, print the DWC3 child state and the\n"
	   "    PM7250B Type-C registers.  With 'host' or 'peripheral',\n"
	   "    force the PM7250B Type-C role, switch the DWC3 glue\n"
	   "    between host and peripheral mode, and enable or disable\n"
	   "    the PM7250B VBUS source as appropriate.");
#endif

#if CONFIG_IS_ENABLED(SYSRESET_PSCI)
static void show_psci_version(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(ARM_PSCI_0_2_FN_PSCI_VERSION, 0, 0, 0, 0, 0, 0, 0, &res);

	/* Some older SoCs like MSM8916 don't always support PSCI */
	if ((int)res.a0 == PSCI_RET_NOT_SUPPORTED)
		return;

	debug("PSCI:  v%ld.%ld\n",
	      PSCI_VERSION_MAJOR(res.a0),
	      PSCI_VERSION_MINOR(res.a0));
}

/**
 * Most MSM8916 devices in the wild shipped without PSCI support, but the
 * upstream DTs pretend that PSCI exists. If that situation is detected here,
 * the /psci node is deleted. This is done very early to ensure the PSCI
 * firmware driver doesn't bind (which then binds a sysreset driver that won't
 * work).
 */
static void qcom_psci_fixup(void *fdt)
{
	int offset, ret;
	struct arm_smccc_res res;

	arm_smccc_smc(ARM_PSCI_0_2_FN_PSCI_VERSION, 0, 0, 0, 0, 0, 0, 0, &res);

	if ((int)res.a0 != PSCI_RET_NOT_SUPPORTED)
		return;

	offset = fdt_path_offset(fdt, "/psci");
	if (offset < 0)
		return;

	debug("Found /psci DT node on device with no PSCI. Deleting.\n");
	ret = fdt_del_node(fdt, offset);
	if (ret)
		log_err("Failed to delete /psci node: %d\n", ret);
}
#endif

/* We support booting U-Boot with an internal DT when running as a first-stage bootloader
 * or for supporting quirky devices where it's easier to leave the downstream DT in place
 * to improve ABL compatibility. Otherwise, we use the DT provided by ABL.
 */
#if defined(CONFIG_M55XQ_MAINLINE_BOOT)
/*
 * The project appends a FIT (mainline Image + Alpine initramfs + SM7450 DTB)
 * to the U-Boot binary inside the Android boot image kernel payload.  ABL
 * loads the whole payload at a run-time address, so the address of that FIT
 * is only known after entry.  __image_copy_start is linked at zero; the
 * PC-relative adrp/add pair yields the address ABL actually loaded U-Boot at.
 */
#define M55XQ_FIT_OFFSET	0x00800000UL
#define M55XQ_FIT_MAX_SIZE	0x02000000UL
/*
 * ABL loads the base-DTB section at 0x80000000 + 0x01f00000 = 0x81f00000.
 * The section is about 1.3 MiB, so reserve 2 MiB and only reject a FIT that
 * actually overlaps it.  The old absolute "end must be below the slot" test
 * wrongly rejected a valid high ABL load base (for example 0xa8000000).
 */
#define M55XQ_DTB_SLOT		0x81f00000UL
#define M55XQ_DTB_SLOT_SIZE	0x00200000UL
#define M55XQ_PAYLOAD_LIMIT	0x01e80000UL
#define M55XQ_KERNEL_LOAD	0xaa000000UL
#define M55XQ_RAMDISK_LOAD	0xac000000UL
#define M55XQ_FDT_LOAD		0xad000000UL
/*
 * Conservative destination reservations.  bootm reads the FIT while it
 * copies these images, so the FIT must stay outside all three ranges.
 */
#define M55XQ_KERNEL_RESERVE	0x02000000UL
#define M55XQ_RAMDISK_RESERVE	0x01000000UL
#define M55XQ_FDT_RESERVE	0x00200000UL
#define M55XQ_MAINLINE_BOOTARGS \
	"earlycon console=ttyMSM0,115200n8 console=tty0 loglevel=7 " \
	"log_buf_len=4M panic=10 consoleblank=0 m55xq.boot=v8r41"

static ulong m55xq_load_base __section(".data");

static ulong m55xq_image_copy_start(void)
{
	ulong addr;

	asm volatile("adrp %0, __image_copy_start\n"
		     "add  %0, %0, :lo12:__image_copy_start\n"
		     : "=r"(addr));

	return addr;
}

static bool m55xq_ranges_overlap(ulong a, ulong alen, ulong b, ulong blen)
{
	return a < b + blen && b < a + alen;
}

static int m55xq_check_load_overlap(ulong src, ulong size)
{
	static const struct {
		const char *name;
		ulong addr;
		ulong size;
	} loads[] = {
		{ "kernel", M55XQ_KERNEL_LOAD, M55XQ_KERNEL_RESERVE },
		{ "ramdisk", M55XQ_RAMDISK_LOAD, M55XQ_RAMDISK_RESERVE },
		{ "dtb", M55XQ_FDT_LOAD, M55XQ_FDT_RESERVE },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(loads); i++) {
		if (m55xq_ranges_overlap(src, size, loads[i].addr,
					 loads[i].size)) {
			printf("m55xq: FIT [%#lx, %#lx) overlaps the %s load range [%#lx, %#lx)\n",
			       src, src + size, loads[i].name, loads[i].addr,
			       loads[i].addr + loads[i].size);
			return CMD_RET_FAILURE;
		}
	}

	return CMD_RET_SUCCESS;
}

static int do_m55xq_bootmainline(struct cmd_tbl *cmdtp, int flag, int argc,
				 char *const argv[])
{
	const struct fdt_header *fit;
	const char *env_bootargs;
	const char *fit_conf = argc == 2 ? argv[1] : NULL;
	char bootargs[256];
	ulong src, size;
	int ret;

	/*
	 * The optional argument selects a FIT configuration, e.g.
	 * "m55xq_bootmainline conf-mdss-off".  With no argument, bootm uses
	 * the FIT's default configuration, which is the normal display DTB.
	 */
	if (argc > 2)
		return CMD_RET_USAGE;

	if (!m55xq_load_base) {
		printf("m55xq: U-Boot load address was not captured\n");
		return CMD_RET_FAILURE;
	}

	src = m55xq_load_base + M55XQ_FIT_OFFSET;
	fit = (const struct fdt_header *)src;

	if (fdt_check_header(fit)) {
		printf("m55xq: no FIT at %#lx (U-Boot loaded at %#lx)\n",
		       src, m55xq_load_base);
		return CMD_RET_FAILURE;
	}

	size = fdt_totalsize(fit);
	printf("m55xq: U-Boot loaded at %#lx, FIT at %#lx (%#lx bytes)\n",
	       m55xq_load_base, src, size);

	if (size < sizeof(*fit) || size > M55XQ_FIT_MAX_SIZE) {
		printf("m55xq: FIT size %#lx is out of range\n", size);
		return CMD_RET_FAILURE;
	}
	if (M55XQ_FIT_OFFSET + size > M55XQ_PAYLOAD_LIMIT) {
		printf("m55xq: FIT offset + size is %#lx, past the payload limit %#lx\n",
		       (ulong)M55XQ_FIT_OFFSET + size,
		       (ulong)M55XQ_PAYLOAD_LIMIT);
		return CMD_RET_FAILURE;
	}
	if (m55xq_ranges_overlap(src, size, M55XQ_DTB_SLOT,
				 M55XQ_DTB_SLOT_SIZE)) {
		printf("m55xq: FIT [%#lx, %#lx) overlaps the ABL base-DTB slot [%#lx, %#lx)\n",
		       src, src + size, (ulong)M55XQ_DTB_SLOT,
		       (ulong)(M55XQ_DTB_SLOT + M55XQ_DTB_SLOT_SIZE));
		return CMD_RET_FAILURE;
	}
	if (m55xq_check_load_overlap(src, size))
		return CMD_RET_FAILURE;

	env_bootargs = env_get("mainline_bootargs");
	strncpy(bootargs, env_bootargs ? env_bootargs : M55XQ_MAINLINE_BOOTARGS,
		sizeof(bootargs) - 1);
	bootargs[sizeof(bootargs) - 1] = '\0';
	env_set("bootargs", bootargs);
	env_set("fdt_high", "0xffffffffffffffff");
	env_set("initrd_high", "0xffffffffffffffff");

	printf("m55xq: booting mainline Linux (kernel %#lx, ramdisk %#lx, dtb %#lx, config %s)\n",
	       (ulong)M55XQ_KERNEL_LOAD, (ulong)M55XQ_RAMDISK_LOAD,
	       (ulong)M55XQ_FDT_LOAD, fit_conf ? fit_conf : "default");

	if (fit_conf)
		ret = run_commandf("bootm %#lx#%s", src, fit_conf);
	else
		ret = run_commandf("bootm %#lx", src);
	if (ret)
		printf("m55xq: bootm returned %d\n", ret);

	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(m55xq_bootmainline, 2, 0, do_m55xq_bootmainline,
	   "boot the mainline Linux FIT appended to U-Boot",
	   "[config]\n"
	   "    Verify the FIT appended to this U-Boot image and boot it\n"
	   "    in place with bootm.  The FIT holds the mainline arm64\n"
	   "    Image, the Alpine initramfs and the SM7450 DTB.  It is\n"
	   "    booted from its ABL load address, so any run-time U-Boot\n"
	   "    base works.  A 'mainline_bootargs' environment variable\n"
	   "    overrides the built-in command line.  The optional config\n"
	   "    name selects a FIT configuration (for example\n"
	   "    'conf-mdss-off'); without it, bootm uses the default.");
#endif

int board_fdt_blob_setup(void **fdtp)
{
	struct fdt_header *external_fdt, *internal_fdt;
	bool internal_valid, external_valid;
	int ret = -ENODATA;

#if defined(CONFIG_M55XQ_MAINLINE_BOOT)
	/*
	 * Record ABL's U-Boot load address while the image still runs from
	 * it.  The value lives in .data and is copied by relocation.
	 */
	m55xq_load_base = m55xq_image_copy_start();
#endif

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/*
	 * Marker 1: this runs from board_init_f, before relocation and with
	 * the MMU off.  Clearing the panel proves U-Boot was entered at the
	 * right address and reached FDT setup; the first square then marks
	 * this stage while the rest of the panel stays black.
	 *
	 * Do not touch the APSS watchdog here.  The previous image hung
	 * between this marker and the memory-map marker, and the watchdog
	 * write is one of the two operations in that window.  It is not
	 * needed for this test: the phone already survives for minutes
	 * without it.
	 */
	m55xq_diag_clear();
	m55xq_diag_stage(0, 0);
#endif

	internal_fdt = (struct fdt_header *)*fdtp;
	external_fdt = (struct fdt_header *)get_prev_bl_fdt_addr();

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 2: both FDT pointers are available. */
	m55xq_diag_stage(0, 1);
#endif

	external_valid = external_fdt && !fdt_check_header(external_fdt);
	internal_valid = !fdt_check_header(internal_fdt);

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 3: both FDT headers were checked. */
	m55xq_diag_stage(0, 2);
#endif

	/*
	 * There is no point returning an error here, U-Boot can't do anything useful in this situation.
	 * Bail out while we can still print a useful error message.
	 */
	if (!internal_valid && !external_valid)
		panic("Internal FDT is invalid and no external FDT was provided! (fdt=%#llx)\n",
		      (phys_addr_t)external_fdt);

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 4: the internal-FDT memory parse is next. */
	m55xq_diag_stage(0, 3);
#endif

	/* Prefer memory information from internal DT if it's present */
	if (internal_valid)
		ret = qcom_parse_memory(internal_fdt, true);

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 5: the external-FDT memory parse is next. */
	m55xq_diag_stage(0, 4);
#endif

	if (ret < 0 && external_valid) {
		/* No internal FDT or it lacks a proper /memory node.
		 * The previous bootloader handed us something, let's try that.
		 */
		if (internal_valid)
			debug("No memory info in internal FDT, falling back to external\n");

		ret = qcom_parse_memory(external_fdt, false);
	}

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 6: both memory parse attempts returned. */
	m55xq_diag_stage(0, 5);
#endif

	if (ret < 0)
		panic("No valid memory ranges found!\n");

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 7: the memory map was accepted. */
	m55xq_diag_stage(0, 6);
#endif

	/* If we have an external FDT, it can only have come from the Android bootloader. */
	if (external_valid)
		qcom_boot_source = QCOM_BOOT_SOURCE_ANDROID;
	else
		qcom_boot_source = QCOM_BOOT_SOURCE_XBL;

	debug("ram_base = %#011lx, ram_size = %#011llx\n",
	      gd->ram_base, gd->ram_size);

	if (internal_valid) {
		debug("Using built in FDT\n");
		ret = -EEXIST;
	} else {
		debug("Using external FDT\n");
		*fdtp = external_fdt;
		ret = 0;
	}

#if CONFIG_IS_ENABLED(SYSRESET_PSCI)
	qcom_psci_fixup(*fdtp);
#endif

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Marker 8: pre-relocation FDT setup is complete. */
	m55xq_diag_stage(0, 7);
#endif

	return ret;
}

/*
 * Some boards still need board specific init code, they can implement that by
 * overriding this function.
 *
 * FIXME: get rid of board specific init code
 */
void __weak qcom_board_init(void)
{
}

int board_init(void)
{
#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/*
	 * Late marker 2: initr_dm has already run, so this proves
	 * relocation, DM scanning and the autoprobe completed.  It is also
	 * the first marker written after the MMU and caches are on.
	 */
	m55xq_diag_stage(1, 1);
#endif
#if CONFIG_IS_ENABLED(SYSRESET_PSCI)
	show_psci_version();
#endif
	qcom_board_init();
	return 0;
}

/**
 * out_len includes the trailing null space
 */
static int get_cmdline_option(const char *cmdline, const char *key, char *out, int out_len)
{
	const char *p, *p_end;
	int len;

	p = strstr(cmdline, key);
	if (!p)
		return -ENOENT;

	p += strlen(key);

	p_end = strchr(p, ' ');
	len = p_end ? p_end - p : strlen(p);
	if (len >= out_len)
		len = out_len - 1;

	memcpy(out, p, len);
	out[len] = '\0';

	return 0;
}

/* The bootargs are populated by the previous stage bootloader */
static const char *get_cmdline(void)
{
	ofnode node;
	static const char *cmdline = NULL;

	if (cmdline)
		return cmdline;

	node = ofnode_path("/chosen");
	if (!ofnode_valid(node))
		return NULL;

	cmdline = ofnode_read_string(node, "bootargs");

	return cmdline;
}

void qcom_set_serialno(void)
{
	const char *cmdline;
	char serial[32];

	if (env_get("serial#"))
		return;

	if (!qcom_socinfo_init())
		return;

	cmdline = get_cmdline();

	if (!cmdline) {
		log_debug("Failed to get bootargs\n");
		return;
	}

	if (get_cmdline_option(cmdline, "androidboot.serialno=", serial, sizeof(serial)))
		return;

	if (serial[0] != '\0')
		env_set("serial#", serial);
}

/* Sets up the "board", and "soc" environment variables as well as constructing the devicetree
 * path, with a few quirks to handle non-standard dtb filenames. This is not meant to be a
 * comprehensive solution to automatically picking the DTB, but aims to be correct for the
 * majority case. For most devices it should be possible to make this algorithm work by
 * adjusting the root compatible property in the U-Boot DTS. Handling devices with multiple
 * variants that are all supported by a single U-Boot image will require implementing device-
 * specific detection.
 */
static void configure_env(void)
{
	const char *first_compat, *last_compat;
	char *tmp;
	char buf[128] = { 0 };
	int len = 0;
	/*
	 * Most DTB filenames follow the scheme: qcom/<soc>-[vendor]-<board>.dtb
	 * The vendor is skipped when it's a Qualcomm reference board, or the
	 * db845c.
	 */
	char dt_path[256] = { 0 };
	int compat_count, ret;
	ofnode root;

	root = ofnode_root();
	/* This is almost always 2, but be explicit that we want the first and last compatibles
	 * not the first and second.
	 */
	compat_count = ofnode_read_string_count(root, "compatible");
	if (compat_count < 2) {
		log_warning("%s: only one root compatible bailing!\n", __func__);
		return;
	}

	/* The most specific device compatible (e.g. "thundercomm,db845c") */
	ret = ofnode_read_string_index(root, "compatible", 0, &first_compat);
	if (ret < 0) {
		log_warning("Can't read first compatible\n");
		return;
	}

	/* A safety check to avoid silent failure due to name truncation */
	len = strlcpy(buf, first_compat, sizeof(buf) - 1);
	if (len > sizeof(buf) - 1)
		log_warning("compatible '%s' got truncated, fdtfile name too long\n",
			    first_compat);
	tmp = buf;

	/* The Qualcomm reference boards (RBx, HDK, etc)  */
	if (!strncmp("qcom", buf, strlen("qcom"))) {
		char *soc;

		/*
		 * They all have the first compatible as "qcom,<soc>-<board>"
		 * (e.g. "qcom,qrb5165-rb5"). We extract just the part after
		 * the dash.
		 */
		if (!strsep(&tmp, ",")) {
			log_warning("compatible '%s' has no ','\n", buf);
			return;
		}
		soc = strsep(&tmp, "-");
		if (!soc) {
			log_warning("compatible '%s' has no '-'\n", buf);
			return;
		}

		env_set("soc", soc);
		env_set("board", tmp);
	} else {
		if (!strsep(&tmp, ",")) {
			log_warning("compatible '%s' has no ','\n", buf);
			return;
		}
		/*
		 * For thundercomm we just want the bit after the comma
		 * (e.g. "db845c"), for all other boards we replace the comma
		 * with a '-' and take both (e.g. "oneplus-enchilada")
		 */
		if (!strncmp("thundercomm", buf, strlen("thundercomm"))) {
			env_set("board", tmp);
		} else {
			*(tmp - 1) = '-';
			env_set("board", buf);
		}

		/* The last compatible is always the SoC compatible */
		ret = ofnode_read_string_index(root, "compatible",
					       compat_count - 1, &last_compat);
		if (ret < 0) {
			log_warning("Can't read second compatible\n");
			return;
		}

		/* Copy the last compat (e.g. "qcom,sdm845") into buf */
		memset(buf, 0, sizeof(buf));

		/* check for name truncation */
		len = strlcpy(buf, last_compat, sizeof(buf) - 1);
		if (len > sizeof(buf) - 1)
			log_warning("compatible '%s' got truncated, fdtfile name too long\n",
				    last_compat);
		tmp = buf;

		/* strsep() is destructive, it replaces the comma with a \0 */
		if (!strsep(&tmp, ",")) {
			log_warning("second compatible '%s' has no ','\n", buf);
			return;
		}

		/* tmp now points to just the "sdm845" part of the string */
		env_set("soc", tmp);
	}

	/* Now build the full path name */
	snprintf(dt_path, sizeof(dt_path), "qcom/%s-%s.dtb",
		 env_get("soc"), env_get("board"));
	env_set("fdtfile", dt_path);

	qcom_set_serialno();
}

static void qcom_show_boot_context(void)
{
	const char *boot_source = "UNKNOWN";
	const char *memmap_source = "UNKNOWN";

	switch (qcom_boot_source) {
	case QCOM_BOOT_SOURCE_ANDROID:
		boot_source = "ABL";
		break;
	case QCOM_BOOT_SOURCE_XBL:
		boot_source = "XBL";
		break;
	}

	log_info("U-Boot loaded from %s\n", boot_source);
	env_set("boot_source", boot_source);

	switch (qcom_memmap_source) {
	case QCOM_MEMMAP_SOURCE_INTERNAL_FDT:
		memmap_source = "INTERNAL_FDT";
		break;
	case QCOM_MEMMAP_SOURCE_EXTERNAL_FDT:
		memmap_source = "EXTERNAL_FDT";
		break;
	case QCOM_MEMMAP_SOURCE_SMEM:
		memmap_source = "SMEM";
		break;
	}

	log_info("Memory map loaded from %s\n", memmap_source);
	env_set("memmap_source", memmap_source);
}

void __weak qcom_late_init(void)
{
}

#define KERNEL_COMP_SIZE	SZ_64M
#ifdef CONFIG_FASTBOOT_BUF_SIZE
#define FASTBOOT_BUF_SIZE CONFIG_FASTBOOT_BUF_SIZE
#else
#define FASTBOOT_BUF_SIZE 0
#endif

#define lmb_alloc(size, addr) lmb_alloc_mem(LMB_MEM_ALLOC_ANY, SZ_2M, addr, size, LMB_NONE)

/* Stolen from arch/arm/mach-apple/board.c */
int board_late_init(void)
{
	u32 status = 0, fdt_status = 0;
	phys_addr_t addr;
	struct fdt_header *fdt_blob = (struct fdt_header *)gd->fdt_blob;
	int ret;

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Late marker 4: console_init_r() and the device init sequence ran. */
	m55xq_diag_stage(1, 3);
#endif

	/* We need to be fairly conservative here as we support boards with just 1G of TOTAL RAM */
	status |= !lmb_alloc(SZ_128M, &addr) ?
		env_set_hex("loadaddr", addr) : 1;
	status |= env_set_hex("kernel_addr_r", addr);
	status |= !lmb_alloc(SZ_128M, &addr) ?
		env_set_hex("ramdisk_addr_r", addr) : 1;
	status |= !lmb_alloc(KERNEL_COMP_SIZE, &addr) ?
		env_set_hex("kernel_comp_addr_r", addr) : 1;
	status |= env_set_hex("kernel_comp_size", KERNEL_COMP_SIZE);
	status |= !lmb_alloc(SZ_4M, &addr) ?
		env_set_hex("scriptaddr", addr) : 1;
	status |= !lmb_alloc(SZ_4M, &addr) ?
		env_set_hex("pxefile_addr_r", addr) : 1;

	if (IS_ENABLED(CONFIG_FASTBOOT)) {
		status |= !lmb_alloc(FASTBOOT_BUF_SIZE, &addr) ?
			env_set_hex("fastboot_addr_r", addr) : 1;
		/*
		 * Override loadaddr for memory rich soc since ${loadaddr} and
		 * ${kernel_addr_r} need to be different for the Android boot image
		 * flow. It's typically safe for ${loadaddr} to be the same address
		 * as the fastboot buffer.
		 */
		status |= env_set_hex("loadaddr", addr);
	}

	fdt_status |= !lmb_alloc(SZ_2M, &addr) ?
		env_set_hex("fdt_addr_r", addr) : 1;

	if (IS_ENABLED(CONFIG_OF_LIBFDT_OVERLAY)) {
		status |= !lmb_alloc(SZ_1M, &addr) ?
			env_set_hex("fdtoverlay_addr_r", addr) : 1;
	}

	if (status || fdt_status)
		log_warning("%s: Failed to set run time variables\n", __func__);

	/* By default copy U-Boots FDT, it will be used as a fallback */
	if (fdt_status)
		log_warning("%s: Failed to reserve memory for copying FDT\n",
			    __func__);
	else
		memcpy((void *)addr, (void *)gd->fdt_blob,
		       fdt32_to_cpu(fdt_blob->totalsize));

	/* Initialise SMEM if it wasn't done already and ensure it's memory is mapped */
	qcom_smem_init();

	configure_env();
	qcom_late_init();

	qcom_show_boot_context();

	if (IS_ENABLED(CONFIG_SCSI)) {
		/* Scan for SCSI devices */
		ret = scsi_scan_new(false);
		if (ret)
			debug("Failed to scan SCSI devices: %d\n", ret);
	}

	/* Configure the dfu_string for capsule updates */
	if (!IS_ENABLED(CONFIG_M55XQ_SKIP_CAPSULE_UPDATE))
		qcom_configure_capsule_updates();

#if defined(CONFIG_M55XQ_UBOOT_DIAG)
	/* Late marker 5: the whole board init sequence finished. */
	m55xq_diag_stage(1, 4);
#endif

	return 0;
}
