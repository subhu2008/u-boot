// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm PMIC GPIO button driver
 *
 * Some Qualcomm PMICs route a key to a PMIC GPIO instead of the PON block.
 * On the SM7450 m55xq boards the volume-up key is PM7325 GPIO6, configured
 * by the stock kernel DT as an active-low digital input with a 30 uA
 * pull-up on VIN1.
 *
 * U-Boot's qcom_pmic_gpio driver does not know the pm7325-gpio compatible,
 * and its generic input path programs "no pull", which would leave the
 * active-low line floating.  This small driver configures the pad once and
 * only polls the read-only status register afterwards.
 */

#include <button.h>
#include <dm.h>
#include <linux/bitops.h>
#include <power/pmic.h>

/* Register offsets inside one PMIC GPIO block. */
#define PMIC_GPIO_RT_STATUS		0x10
#define PMIC_GPIO_MODE_CTL		0x40
#define PMIC_GPIO_DIG_VIN_CTL		0x41
#define PMIC_GPIO_DIG_PULL_CTL		0x42
#define PMIC_GPIO_DIG_IN_CTL		0x43
#define PMIC_GPIO_DIG_OUT_CTL		0x45
#define PMIC_GPIO_EN_CTL		0x46

#define PMIC_GPIO_MODE_DIGITAL_INPUT	0x00
#define PMIC_GPIO_PULL_UP_30		0x00
#define PMIC_GPIO_ENABLE		0x80
#define PMIC_GPIO_DEFAULT_VIN		1

struct qcom_pmic_gpio_btn_priv {
	u32 base;
	u32 vin;
	int code;
	bool active_low;
};

static enum button_state_t qcom_pmic_gpio_btn_get_state(struct udevice *dev)
{
	struct qcom_pmic_gpio_btn_priv *priv = dev_get_priv(dev);
	int val;

	val = pmic_reg_read(dev_get_parent(dev),
			    priv->base + PMIC_GPIO_RT_STATUS);
	if (val < 0)
		return val;

	val = !!(val & BIT(0));
	if (priv->active_low)
		val = !val;

	return val ? BUTTON_ON : BUTTON_OFF;
}

static int qcom_pmic_gpio_btn_get_code(struct udevice *dev)
{
	struct qcom_pmic_gpio_btn_priv *priv = dev_get_priv(dev);

	return priv->code;
}

static int qcom_pmic_gpio_btn_bind(struct udevice *dev)
{
	struct button_uc_plat *uc_plat = dev_get_uclass_plat(dev);
	const char *label;

	label = dev_read_string(dev, "label");
	if (!label)
		label = ofnode_get_name(dev_ofnode(dev));
	uc_plat->label = label;

	return 0;
}

static int qcom_pmic_gpio_btn_probe(struct udevice *dev)
{
	struct qcom_pmic_gpio_btn_priv *priv = dev_get_priv(dev);
	struct udevice *pmic = dev_get_parent(dev);
	fdt_addr_t base;
	u32 code;
	int ret;

	if (device_get_uclass_id(pmic) != UCLASS_PMIC)
		return -ENODEV;

	base = dev_read_addr(dev);
	if (base == FDT_ADDR_T_NONE)
		return -EINVAL;
	priv->base = base;

	ret = dev_read_u32(dev, "linux,code", &code);
	if (ret)
		return ret;
	priv->code = code;

	priv->active_low = dev_read_bool(dev, "active-low");
	priv->vin = PMIC_GPIO_DEFAULT_VIN;
	dev_read_u32(dev, "qcom,power-source", &priv->vin);

	/*
	 * Reproduce the stock pin configuration: digital input, VIN1,
	 * 30 uA pull-up, pad enabled.  Keep the write order so the pull-up
	 * is in place before the input buffer is enabled.
	 */
	ret = pmic_reg_write(pmic, priv->base + PMIC_GPIO_DIG_VIN_CTL,
			     priv->vin);
	if (ret)
		return ret;

	ret = pmic_reg_write(pmic, priv->base + PMIC_GPIO_DIG_PULL_CTL,
			     PMIC_GPIO_PULL_UP_30);
	if (ret)
		return ret;

	ret = pmic_reg_write(pmic, priv->base + PMIC_GPIO_DIG_OUT_CTL, 0);
	if (ret)
		return ret;

	ret = pmic_reg_write(pmic, priv->base + PMIC_GPIO_DIG_IN_CTL, 0);
	if (ret)
		return ret;

	ret = pmic_reg_write(pmic, priv->base + PMIC_GPIO_MODE_CTL,
			     PMIC_GPIO_MODE_DIGITAL_INPUT);
	if (ret)
		return ret;

	return pmic_reg_write(pmic, priv->base + PMIC_GPIO_EN_CTL,
			      PMIC_GPIO_ENABLE);
}

static const struct button_ops qcom_pmic_gpio_btn_ops = {
	.get_state	= qcom_pmic_gpio_btn_get_state,
	.get_code	= qcom_pmic_gpio_btn_get_code,
};

static const struct udevice_id qcom_pmic_gpio_btn_ids[] = {
	{ .compatible = "qcom,pm7325-key" },
	{ }
};

U_BOOT_DRIVER(qcom_pmic_gpio_btn) = {
	.name		= "qcom_pmic_gpio_btn",
	.id		= UCLASS_BUTTON,
	.of_match	= qcom_pmic_gpio_btn_ids,
	.bind		= qcom_pmic_gpio_btn_bind,
	.probe		= qcom_pmic_gpio_btn_probe,
	.ops		= &qcom_pmic_gpio_btn_ops,
	.priv_auto	= sizeof(struct qcom_pmic_gpio_btn_priv),
};
