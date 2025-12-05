// SPDX-License-Identifier: GPL-2.0+

#include <asm/io.h>
#include <clk-uclass.h>
#include <div64.h>
#include <dm.h>
#include <regmap.h>
#include <syscon.h>
#include <linux/bitfield.h>

#define GCK_ENA         BIT(0)
#define GCK_SRC_SEL     GENMASK(9, 8)
#define GCK_PRESCALER   GENMASK(23, 16)

struct lan966x_soc_clk_gate_desc {
	const char *name;
	int bit_idx;
};

static const struct lan966x_soc_clk_gate_desc lan966x_clk_gate_desc[] = {
	{ "uhphs", 11 },
	{ "udphs", 10 },
	{ "mcramc", 9 },
	{ "hmatrix", 8 },
	{ }
};

static const struct lan966x_soc_clk_gate_desc lan969x_clk_gate_desc[] = {
	{ "usb_drd", 10 },
	{ "mcramc", 9 },
	{ "hmatrix", 8 },
	{ }
};

/* Generated clock names in clock ID order. */
static const char *const lan966x_gck_names[] = {
	"qspi0", "qspi1", "qspi2", "sdmmc0", "pi", "mcan0", "mcan1",
	"flexcom0", "flexcom1", "flexcom2", "flexcom3", "flexcom4",
	"timer", "usb_refclk",
};

static const char *const lan969x_gck_names[] = {
	"qspi0", "qspi2", "sdmmc0", "sdmmc1", "mcan0", "mcan1",
	"flexcom0", "flexcom1", "flexcom2", "flexcom3", "timer", "usb_refclk",
};

struct lan966x_clk {
	void *base;
	void *gate;
	int clk_cnt;
	int clk_gate_cnt;
	const char *const *gck_names;
	const struct lan966x_soc_clk_gate_desc *clk_gate_desc;
	ulong parent_rate;
};

struct lan966x_driver_data {
	int clk_cnt;
	int clk_gate_cnt;
	const char *const *gck_names;
	const struct lan966x_soc_clk_gate_desc *clk_gate_desc;
	ulong parent_rate;
};

static struct lan966x_driver_data lan966x_data = {
	.clk_cnt = ARRAY_SIZE(lan966x_gck_names),
	.clk_gate_cnt = 4,
	.gck_names = lan966x_gck_names,
	.clk_gate_desc = lan966x_clk_gate_desc,
	.parent_rate = 600000000,
};

static struct lan966x_driver_data lan969x_data = {
	.clk_cnt = ARRAY_SIZE(lan969x_gck_names),
	.clk_gate_cnt = 3,
	.gck_names = lan969x_gck_names,
	.clk_gate_desc = lan969x_clk_gate_desc,
	.parent_rate = 1000000000,
};

static void *lan966x_clk_ctlreg(struct lan966x_clk *gck, u8 id)
{
	return gck->base + (id * sizeof(u32));
}

static ulong lan966x_clk_set_rate(struct clk *clk, ulong rate)
{
	struct lan966x_clk *gck = dev_get_priv(clk->dev);
	unsigned long parent_rate = gck->parent_rate;
	u32 div;

	if (clk->id >= gck->clk_cnt)
		return -ENODEV;

	if (rate == 0)
		return -EINVAL;

	/* Calc divisor */
	div = DIV_ROUND_CLOSEST(parent_rate, rate);

	/* Set src, prescaler */
	clrsetbits_le32(lan966x_clk_ctlreg(gck, clk->id),
			GCK_SRC_SEL | GCK_PRESCALER,
			/* Select CPU_CLK as source always */
			FIELD_PREP(GCK_SRC_SEL, 0x0) |
			/* Divisor - 1 */
			FIELD_PREP(GCK_PRESCALER, (div - 1)));

	return 0;
}

static ulong lan966x_gck_rate(struct lan966x_clk *gck, u32 val)
{
	return gck->parent_rate / (1 + FIELD_GET(GCK_PRESCALER, val));
}

static ulong lan966x_clk_get_rate(struct clk *clk)
{
	struct lan966x_clk *gck = dev_get_priv(clk->dev);

	if (clk->id >= gck->clk_cnt)
		return -ENODEV;

	return lan966x_gck_rate(gck, readl(lan966x_clk_ctlreg(gck, clk->id)));
}

static int lan966x_clk_enable(struct clk *clk)
{
	struct lan966x_clk *gck = dev_get_priv(clk->dev);

	if (clk->id >= gck->clk_cnt) {
		/* If there are no gate clock then this is not allowed */
		if (!gck->gate)
			return -ENODEV;

		if (clk->id >= gck->clk_cnt + gck->clk_gate_cnt)
			return -ENODEV;

		setbits_le32(gck->gate,
			     BIT(gck->clk_gate_desc[clk->id - gck->clk_cnt].bit_idx));

		return 0;
	}

	setbits_le32(lan966x_clk_ctlreg(gck, clk->id), GCK_ENA);

	return 0;
}

static int lan966x_clk_disable(struct clk *clk)
{
	struct lan966x_clk *gck = dev_get_priv(clk->dev);

	if (clk->id >= gck->clk_cnt) {
		/* If there are no gate clock then this is not allowed */
		if (!gck->gate)
			return -ENODEV;

		if (clk->id >= gck->clk_cnt + gck->clk_gate_cnt)
			return -ENODEV;

		clrbits_le32(gck->gate, BIT(gck->clk_gate_desc[clk->id - gck->clk_cnt].bit_idx));

		return 0;
	}

	clrbits_le32(lan966x_clk_ctlreg(gck, clk->id), GCK_ENA);

	return 0;
}

static int lan966x_clk_probe(struct udevice *dev)
{
	struct lan966x_clk *priv = dev_get_priv(dev);
	const struct lan966x_driver_data *data;

	priv->base = dev_remap_addr(dev);
	if (IS_ERR(priv->base))
		return PTR_ERR(priv->base);

	priv->gate = dev_remap_addr_index(dev, 1);

	/* Get clock count for target device */
	data = (const struct lan966x_driver_data *)dev_get_driver_data(dev);
	priv->clk_cnt = data->clk_cnt;
	priv->clk_gate_cnt = data->clk_gate_cnt;
	priv->gck_names = data->gck_names;
	priv->clk_gate_desc = data->clk_gate_desc;
	priv->parent_rate = data->parent_rate;

	return 0;
}

static void lan966x_clk_dump(struct udevice *dev)
{
	struct lan966x_clk *gck = dev_get_priv(dev);
	u32 val, src;
	int i;

	printf(" ID  %-12s %12s  %s\n", "Name", "Rate (Hz)", "Enabled");
	for (i = 0; i < gck->clk_cnt; i++) {
		val = readl(lan966x_clk_ctlreg(gck, i));
		src = FIELD_GET(GCK_SRC_SEL, val);
		printf(" %2d  %-12s ", i, gck->gck_names[i]);
		if (!src)
			printf("%12lu", lan966x_gck_rate(gck, val));
		else
			printf("%12s", "-");
		printf("  %s\n", val & GCK_ENA ? "yes" : "no");
	}

	if (!gck->gate)
		return;

	val = readl(gck->gate);
	for (i = 0; i < gck->clk_gate_cnt; i++) {
		const struct lan966x_soc_clk_gate_desc *gate = &gck->clk_gate_desc[i];

		printf(" %2d  %-12s %12s  %s\n", gck->clk_cnt + i, gate->name, "-",
		       val & BIT(gate->bit_idx) ? "yes" : "no");
	}
}

static struct clk_ops lan966x_clk_ops = {
	.disable	= lan966x_clk_disable,
	.enable		= lan966x_clk_enable,
	.get_rate	= lan966x_clk_get_rate,
	.set_rate	= lan966x_clk_set_rate,
	.dump		= lan966x_clk_dump,
};

static const struct udevice_id lan966x_clk_ids[] = {
	{ .compatible = "microchip,lan966x-gck", .data = (unsigned long)&lan966x_data },
	{ .compatible = "microchip,lan9691-gck", .data = (unsigned long)&lan969x_data },
	{ }
};

U_BOOT_DRIVER(lan966x_clk) = {
	.name		= "lan966x_clk",
	.id		= UCLASS_CLK,
	.of_match	= lan966x_clk_ids,
	.priv_auto	= sizeof(struct lan966x_clk),
	.ops		= &lan966x_clk_ops,
	.probe		= lan966x_clk_probe,
};
