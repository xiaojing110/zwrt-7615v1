// SPDX-License-Identifier: GPL-2.0
/*
 * ZTE ZX279132 (G7615 V1) downlink FTTR Pango SRAM FPGA configuration driver.
 *
 * Pinout & sequence verified against stock fpga_download.ko and upstream
 * CT VID 105 on-hardware prototype (docs/development/g7615-v1-fttr.md):
 *   PROG_B = p4-7 (<&gpio3 15> in ZWRT's gpio-ranges, active-low)
 *   DIN    = p1-7 (<&gpio1 6>, GPIO1 bit 6 = 0x40)
 *   CCLK   = p1-9 (<&gpio1 8>, GPIO1 bit 8 = 0x100)
 *   (p1-8 is left untouched as network LED; p2-3 belongs to upstream pon_ben
 *    and must never be requested as FPGA DONE.)
 *
 * Serial configuration is GPIO bit-banged MSB-first (stock SendDataByGpio
 * branch with DIN mask 0x40 and CCLK mask 0x100), NOT SSP1 SPI.
 *
 * Post-configuration register port is SSP0 CS0 (14f05000, spi1.0) via
 * zte-g7615-periph.ko /dev/peripheral ioctls 0x35/0x36.
 */

#include <crypto/sha2.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

/* ZX279132 GPIO banks (physical MMIO) and register offsets (gpio-zx279133.c) */
#define GPIO1_BASE		0x10d10040
#define GPIO3_BASE		0x10d100c0
#define GPIO_DIR		0x00
#define GPIO_SET		0x18
#define GPIO_CLEAR		0x1c

#define DIN_MASK		0x0040	/* GPIO1 offset 6 -> pinctrl pin 22 (p1-7) */
#define CCLK_MASK		0x0100	/* GPIO1 offset 8 -> pinctrl pin 24 (p1-9) */
#define PROG_MASK		0x8000	/* GPIO3 offset 15 -> pinctrl pin 63 (p4-7) */

/* Pinmux words at pinctrl base 0x10e20000 (110-pinctrl-zx279133.patch):
 * pin 22 (DIN): reg+0x04 shift 21 width 3, GPIO mux = 3 -> 3<<21 = 0x00600000
 * pin 24 (CCLK): reg+0x04 shift 26 width 2, GPIO mux = 2 -> 2<<26 = 0x08000000
 *   combined mask 0x0CE00000, value 0x08600000
 * pin 63 (PROG): reg+0x10 shift 9 width 2, GPIO mux = 1 -> 1<<9 = 0x200
 *   mask 0x600, value 0x200
 */
#define PM_WORD1_OFF		0x04
#define PM_WORD1_MASK		0x0CE00000U
#define PM_WORD1_VAL		0x08600000U
#define PM_WORD4_OFF		0x10
#define PM_WORD4_MASK		0x600U
#define PM_WORD4_VAL		0x200U

#define FTTR_FPGA_FW_DEFAULT	"zte/g7615-v1-fpga/fpga_firmware_zg.bin"
#define FTTR_FPGA_MAX_SIZE	(8 * 1024 * 1024)
/* Stock G7615 V1 Pango bitstream (same image/digest as upstream g7615-fpga.c) */
#define FTTR_FPGA_ZG_SIZE	3789476
static const u8 fttr_fpga_zg_digest[SHA256_DIGEST_SIZE] = {
	0xfc, 0xf0, 0x18, 0xaf, 0x25, 0x82, 0xe8, 0x3d,
	0x19, 0xa5, 0x6c, 0x21, 0x07, 0xa3, 0x20, 0xd3,
	0xcc, 0x4a, 0x98, 0x97, 0x49, 0x13, 0x57, 0xb8,
	0x30, 0xa9, 0x56, 0xee, 0x4a, 0xc1, 0x14, 0xd1,
};

static bool fttr_fpga_verify = true;
module_param_named(verify, fttr_fpga_verify, bool, 0644);
MODULE_PARM_DESC(verify, "Verify FPGA bitstream size and SHA-256 (default: on)");

static char fw_name_param[128] = "";
module_param_string(fw_name, fw_name_param, sizeof(fw_name_param), 0644);
MODULE_PARM_DESC(fw_name, "FPGA bitstream firmware path under /lib/firmware");

struct g7615_fpga {
	struct device *dev;
	void __iomem *pinmux;
	void __iomem *gpio1;
	void __iomem *gpio3;
	struct mutex lock;
	struct work_struct work;
	char fw_name[128];
	bool busy;
	bool loaded;
	int last_err;
	u32 bytes_done;
};

static void fpga_bitbang_stream(struct g7615_fpga *f, const u8 *data, u32 size)
{
	void __iomem *g1 = f->gpio1;
	void __iomem *din_set = g1 + GPIO_SET;
	void __iomem *din_clr = g1 + GPIO_CLEAR;
	u32 i;
	u8 b;
	u8 mask;

	for (i = 0; i < size; i++) {
		b = data[i];
		for (mask = 0x80; mask; mask >>= 1) {
			if (b & mask)
				writew(DIN_MASK, din_set);
			else
				writew(DIN_MASK, din_clr);
			writew(CCLK_MASK, g1 + GPIO_SET);
			writew(CCLK_MASK, g1 + GPIO_CLEAR);
		}
		if (!(i & 0xfff))
			cond_resched();
	}
}

static int fttr_fpga_load(struct g7615_fpga *f)
{
	const struct firmware *fw = NULL;
	u32 saved_pm1, saved_pm4, pm1, pm4, dir;
	int ret;

	mutex_lock(&f->lock);
	f->busy = true;
	f->loaded = false;
	f->bytes_done = 0;

	ret = request_firmware(&fw, f->fw_name, f->dev);
	if (ret || !fw || fw->size == 0 || fw->size > FTTR_FPGA_MAX_SIZE) {
		ret = ret ? ret : -EFBIG;
		dev_err(f->dev, "request_firmware %s failed: %d\n", f->fw_name, ret);
		goto out;
	}
	if (fttr_fpga_verify) {
		u8 digest[SHA256_DIGEST_SIZE];

		if (fw->size != FTTR_FPGA_ZG_SIZE) {
			dev_err(f->dev, "%s: unexpected size %zu (expected %d)\n",
				f->fw_name, fw->size, FTTR_FPGA_ZG_SIZE);
			ret = -EBADMSG;
			goto out;
		}
		sha256(fw->data, fw->size, digest);
		if (memcmp(digest, fttr_fpga_zg_digest, sizeof(digest))) {
			dev_err(f->dev, "%s: SHA-256 mismatch, refusing to configure FPGA\n",
				f->fw_name);
			ret = -EBADMSG;
			goto out;
		}
	}

	/* Save and switch DIN/CCLK/PROG pins to GPIO mux (GPIO3/PROG may already be
	 * claimed as GPIO by gpiochip or unclaimed; direct pinmux write bypasses
	 * strict pinctrl ownership just as stock fpga_download.ko did). */
	saved_pm1 = readl(f->pinmux + PM_WORD1_OFF);
	saved_pm4 = readl(f->pinmux + PM_WORD4_OFF);
	pm1 = (saved_pm1 & ~PM_WORD1_MASK) | PM_WORD1_VAL;
	pm4 = (saved_pm4 & ~PM_WORD4_MASK) | PM_WORD4_VAL;
	writel(pm1, f->pinmux + PM_WORD1_OFF);
	writel(pm4, f->pinmux + PM_WORD4_OFF);
	wmb();

	/* Set initial levels before enabling output drivers */
	writew(DIN_MASK, f->gpio1 + GPIO_SET);	/* DIN = 1 */
	writew(CCLK_MASK, f->gpio1 + GPIO_CLEAR);	/* CCLK = 0 */
	dir = readw(f->gpio1 + GPIO_DIR);
	writew(dir | DIN_MASK | CCLK_MASK, f->gpio1 + GPIO_DIR);

	writew(PROG_MASK, f->gpio3 + GPIO_CLEAR);	/* PROG_B assert (phys 0) */
	dir = readw(f->gpio3 + GPIO_DIR);
	writew(dir | PROG_MASK, f->gpio3 + GPIO_DIR);

	msleep(10);
	writew(PROG_MASK, f->gpio3 + GPIO_SET);	/* release PROG_B (phys 1) */
	msleep(100);

	fpga_bitbang_stream(f, fw->data, fw->size);
	f->bytes_done = fw->size;

	/* End levels: CCLK low, DIN high, PROG_B high */
	writew(CCLK_MASK, f->gpio1 + GPIO_CLEAR);
	writew(DIN_MASK, f->gpio1 + GPIO_SET);
	msleep(50);

	/* Restore pinmux words */
	writel(saved_pm1, f->pinmux + PM_WORD1_OFF);
	writel(saved_pm4, f->pinmux + PM_WORD4_OFF);
	wmb();

	f->loaded = true;
	f->last_err = 0;
	dev_info(f->dev, "FPGA bitstream %s (%u bytes) bit-banged via DIN/CCLK/PROG\n",
		 f->fw_name, f->bytes_done);
	ret = 0;

out:
	if (fw)
		release_firmware(fw);
	f->last_err = ret;
	f->busy = false;
	mutex_unlock(&f->lock);
	return ret;
}

static void fttr_fpga_work(struct work_struct *ws)
{
	struct g7615_fpga *f = container_of(ws, struct g7615_fpga, work);

	(void)fttr_fpga_load(f);
}

static ssize_t status_show(struct device *dev,
			   struct device_attribute *attr, char *buf)
{
	struct g7615_fpga *f = dev_get_drvdata(dev);

	mutex_lock(&f->lock);
	mutex_unlock(&f->lock);
	return sysfs_emit(buf, "busy=%u loaded=%u done=%d bytes=%u err=%d\n",
			  f->busy, f->loaded, f->loaded ? 1 : 0, f->bytes_done,
			  f->last_err);
}
static DEVICE_ATTR_RO(status);

static ssize_t load_store(struct device *dev,
			  struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct g7615_fpga *f = dev_get_drvdata(dev);
	unsigned long val;

	if (kstrtoul(buf, 0, &val) || !val)
		return -EINVAL;
	schedule_work(&f->work);
	return count;
}
static DEVICE_ATTR_WO(load);

static struct attribute *fttr_fpga_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_load.attr,
	NULL,
};

static const struct attribute_group fttr_fpga_attr_group = {
	.attrs = fttr_fpga_attrs,
};

static int fttr_fpga_probe(struct platform_device *pdev)
{
	struct g7615_fpga *f;
	const char *fwname = fw_name_param;
	struct resource *res;
	int ret;

	f = devm_kzalloc(&pdev->dev, sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->dev = &pdev->dev;
	mutex_init(&f->lock);
	INIT_WORK(&f->work, fttr_fpga_work);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!res)
		return -ENODEV;
	f->pinmux = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!f->pinmux)
		return -ENOMEM;

	f->gpio1 = devm_ioremap(&pdev->dev, GPIO1_BASE, 0x40);
	if (!f->gpio1)
		return -ENOMEM;
	f->gpio3 = devm_ioremap(&pdev->dev, GPIO3_BASE, 0x40);
	if (!f->gpio3)
		return -ENOMEM;

	strscpy(f->fw_name, FTTR_FPGA_FW_DEFAULT, sizeof(f->fw_name));
	if (!device_property_read_string(&pdev->dev, "firmware-name", &fwname) && fwname)
		strscpy(f->fw_name, fwname, sizeof(f->fw_name));
	if (fw_name_param[0])
		strscpy(f->fw_name, fw_name_param, sizeof(f->fw_name));

	platform_set_drvdata(pdev, f);
	ret = sysfs_create_group(&pdev->dev.kobj, &fttr_fpga_attr_group);
	if (ret)
		return ret;

	/* Synchronous load so init script can proceed as soon as probe returns */
	(void)fttr_fpga_load(f);
	return 0;
}

static void fttr_fpga_remove(struct platform_device *pdev)
{
	struct g7615_fpga *f = platform_get_drvdata(pdev);

	cancel_work_sync(&f->work);
	sysfs_remove_group(&pdev->dev.kobj, &fttr_fpga_attr_group);
}

static const struct of_device_id fttr_fpga_of_match[] = {
	{ .compatible = "zte,g7615-v1-fttr-fpga" },
	{ }
};
MODULE_DEVICE_TABLE(of, fttr_fpga_of_match);

static struct platform_driver fttr_fpga_driver = {
	.probe = fttr_fpga_probe,
	.remove = fttr_fpga_remove,
	.driver = {
		.name = "g7615-fttr-fpga",
		.of_match_table = fttr_fpga_of_match,
	},
};
module_platform_driver(fttr_fpga_driver);

MODULE_DESCRIPTION("ZTE G7615 V1 downlink Pango FPGA GPIO bit-bang loader");
MODULE_LICENSE("GPL");
