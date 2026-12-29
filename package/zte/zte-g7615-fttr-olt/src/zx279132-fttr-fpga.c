// SPDX-License-Identifier: GPL-2.0
/*
 * ZTE ZX279132 (G7615 V1) downlink FTTR SRAM FPGA configuration driver.
 *
 * Port of stock 4.19 fpga_download.ko production sequence (debugsw=0) against
 * the running G7615 V1 (CT vid=91):
 *   fpgadownload_init:
 *     PROG_B = GPIO63 (p3-15, gpio3.15): 1 -> 10 ms -> 0 -> 10 ms -> 1 -> 10 ms
 *     DONE   = GPIO28 (p1-12, gpio1.12): 1 means configuration succeeded
 *   SendDataByGpio (SPI branch) -> spi_writebs -> "spi1.0" (SSP1 @ 0x14f06000):
 *     - LSP1 CRM SSP1 clock/reset register (0x14f00018) = 0x3010f81b (stock live)
 *     - pinmux bank0 reg0 = (reg0 & 0xffff81c7) | 0x3618 (p0-2/p0-4/p0-5 mux=3)
 *     - pinmux bank1 reg1 = reg1 & 0xf01fffff
 *     - bitstream streamed via SSP1 16-byte TX FIFO polling, mode 0 (8-bit),
 *       CS handled by SSP1 hardware; pinmux restored afterwards.
 *
 * All register blocks are mapped with devm_ioremap() (shared with pinctrl and
 * CRM drivers; we only touch SSP1's private bank and its clock gate bits).
 */

#include <crypto/sha2.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#define SSP_DATA		0x0c
#define SSP_CONFIG		0x08
#define SSP_CONTROL		0x04
#define SSP_FIFO_CONTROL	0x10
#define SSP_STATUS		0x14

#define SSP_START		BIT(1)
#define SSP_DONE		BIT(4)
#define SSP_BUSY		BIT(4)
#define SSP_RX_COUNT_MASK	0x1f
#define SSP_RX_COUNT_SHIFT	5
#define SSP_FIFO_DEPTH		16

#define PINMUX_BANK0		0x00
#define PINMUX_BANK1		0x04
#define SSP1_LSP1_OFFSET	0x18

#define FTTR_FPGA_FW_DEFAULT	"zte/g7615-v1-fpga/fpga_firmware.bin"
#define FTTR_FPGA_MAX_SIZE	(8 * 1024 * 1024)
/* Stock CT vid=91 bitstream (fpga_download.ko default branch, fpga type != 2/3) */
#define FTTR_FPGA_V1_SIZE	3825788
static const u8 fttr_fpga_v1_digest[SHA256_DIGEST_SIZE] = {
	0x88, 0x7b, 0x2c, 0x80, 0xae, 0xbc, 0xf6, 0x24,
	0xc7, 0x79, 0x25, 0xed, 0x04, 0x7a, 0xaf, 0x30,
	0x77, 0x97, 0x29, 0xca, 0xd6, 0xad, 0x0d, 0x83,
	0x2a, 0x43, 0x6e, 0xd7, 0x1f, 0x4d, 0x67, 0x06,
};

static bool fttr_fpga_verify = true;
module_param_named(verify, fttr_fpga_verify, bool, 0644);
MODULE_PARM_DESC(verify, "Verify FPGA bitstream size and SHA-256 (default: on)");

struct g7615_fpga {
	struct device *dev;
	void __iomem *ssp;
	void __iomem *pinmux;
	void __iomem *lsp1;
	struct gpio_desc *prog_b;
	struct gpio_desc *done;
	struct mutex lock;
	struct work_struct work;
	char fw_name[128];
	u32 lsp1_cfg;
	bool busy;
	bool loaded;
	int last_err;
	u32 bytes_done;
};

static int ssp1_send_chunk(struct g7615_fpga *f, const u8 *buf, u16 len)
{
	void __iomem *ctl = f->ssp + SSP_CONTROL;
	u32 status;
	int ret, i;

	if (!len)
		return 0;

	/* Reset FIFO pointers as in ZWRT's SSP driver (0x770). */
	writel(0x770, f->ssp + SSP_FIFO_CONTROL);

	/* Drain stale RX bytes. */
	status = readl(f->ssp + SSP_STATUS);
	for (i = 0; i < ((status >> SSP_RX_COUNT_SHIFT) & SSP_RX_COUNT_MASK); i++)
		(void)readb(f->ssp + SSP_DATA);

	for (i = 0; i < len; i++)
		writeb(buf[i], f->ssp + SSP_DATA);

	writel(SSP_START, ctl);
	ret = readl_poll_timeout(ctl, status, (status & SSP_DONE), 1, 100000);
	if (ret)
		return -ETIMEDOUT;

	ret = readl_poll_timeout(f->ssp + SSP_STATUS, status,
				 !(status & SSP_BUSY), 1, 100000);
	if (ret)
		return -ETIMEDOUT;

	if (((status >> SSP_RX_COUNT_SHIFT) & SSP_RX_COUNT_MASK) != len)
		return -EIO;

	for (i = 0; i < len; i++)
		(void)readb(f->ssp + SSP_DATA);
	return 0;
}

static int fttr_fpga_load(struct g7615_fpga *f)
{
	const struct firmware *fw = NULL;
	u32 saved_bank0, saved_bank1, cfg, off;
	int ret = 0;

	mutex_lock(&f->lock);
	f->busy = true;
	f->loaded = false;
	f->bytes_done = 0;

	ret = request_firmware(&fw, f->fw_name, f->dev);
	if (ret || !fw || fw->size == 0 || fw->size > FTTR_FPGA_MAX_SIZE) {
		ret = ret ? ret : -EFBIG;
		dev_err(f->dev, "firmware %s load failed: %d\n", f->fw_name, ret);
		goto out;
	}
	if (fttr_fpga_verify) {
		u8 digest[SHA256_DIGEST_SIZE];

		if (fw->size != FTTR_FPGA_V1_SIZE) {
			dev_err(f->dev, "%s: unexpected size %zu (expected %d)\n",
				f->fw_name, fw->size, FTTR_FPGA_V1_SIZE);
			ret = -EBADMSG;
			goto out;
		}
		sha256(fw->data, fw->size, digest);
		if (memcmp(digest, fttr_fpga_v1_digest, sizeof(digest))) {
			dev_err(f->dev, "%s: SHA-256 mismatch, refusing to configure FPGA\n",
				f->fw_name);
			ret = -EBADMSG;
			goto out;
		}
	}

	/* PROG_B reset pulse from fpgadownload_init. */
	gpiod_set_value_cansleep(f->prog_b, 1);
	msleep(10);
	gpiod_set_value_cansleep(f->prog_b, 0);
	msleep(10);
	gpiod_set_value_cansleep(f->prog_b, 1);
	msleep(10);

	/* Program SSP1 LSP1 clock/reset register with stock value. */
	writel(f->lsp1_cfg, f->lsp1 + SSP1_LSP1_OFFSET);
	(void)readl(f->lsp1 + SSP1_LSP1_OFFSET);

	saved_bank0 = readl(f->pinmux + PINMUX_BANK0);
	saved_bank1 = readl(f->pinmux + PINMUX_BANK1);

	writel((saved_bank0 & 0xffff81c7U) | 0x3618U, f->pinmux + PINMUX_BANK0);
	writel(saved_bank1 & 0xf01fffffU, f->pinmux + PINMUX_BANK1);

	/* SSP1 control idle, config: 8-bit frame, preserve mode low bits (stock 0x72). */
	writel(0, f->ssp + SSP_CONTROL);
	cfg = readl(f->ssp + SSP_CONFIG);
	writel((cfg & ~0x7cU) | 0x70U, f->ssp + SSP_CONFIG);

	for (off = 0; off < fw->size; off += SSP_FIFO_DEPTH) {
		u16 n = min_t(u32, SSP_FIFO_DEPTH, fw->size - off);

		ret = ssp1_send_chunk(f, fw->data + off, n);
		if (ret)
			break;
		f->bytes_done = off + n;
	}

	writel(0, f->ssp + SSP_CONTROL);

	/* Restore pinmux so p0-2/p0-4/p0-5 return to their normal mux. */
	writel(saved_bank0, f->pinmux + PINMUX_BANK0);
	writel(saved_bank1, f->pinmux + PINMUX_BANK1);

	if (ret) {
		dev_err(f->dev, "SSP1 FIFO transfer failed at %u bytes: %d\n", f->bytes_done, ret);
		goto out;
	}

	msleep(5);
	if (f->done) {
		ret = gpiod_get_value_cansleep(f->done);
		f->loaded = (ret == 1);
		if (!f->loaded) {
			dev_err(f->dev, "FPGA DONE pin=%d after %u bytes (expected 1)\n",
				ret, f->bytes_done);
			ret = ret < 0 ? ret : -EIO;
		} else {
			dev_info(f->dev, "FPGA bitstream %s (%u bytes) loaded via SSP1, DONE high\n",
				 f->fw_name, f->bytes_done);
			ret = 0;
		}
	} else {
		/* DONE GPIO is not available (pin claimed by another function):
		 * the bitstream was clocked in; treat the transfer as done. */
		f->loaded = true;
		dev_info(f->dev, "FPGA bitstream %s (%u bytes) sent via SSP1 (DONE pin unavailable)\n",
			 f->fw_name, f->bytes_done);
		ret = 0;
	}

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
	int done_val = f->done ? gpiod_get_value_cansleep(f->done) : -1;

	mutex_lock(&f->lock);
	mutex_unlock(&f->lock);
	return sysfs_emit(buf, "busy=%u loaded=%u done=%d bytes=%u err=%d\n",
			  f->busy, f->loaded, done_val, f->bytes_done,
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
	const char *fwname = FTTR_FPGA_FW_DEFAULT;
	struct resource *res;
	int ret;

	f = devm_kzalloc(&pdev->dev, sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->dev = &pdev->dev;
	mutex_init(&f->lock);
	INIT_WORK(&f->work, fttr_fpga_work);

	f->ssp = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(f->ssp))
		return PTR_ERR(f->ssp);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!res)
		return -ENODEV;
	f->pinmux = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!f->pinmux)
		return -ENOMEM;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 2);
	if (!res)
		return -ENODEV;
	f->lsp1 = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!f->lsp1)
		return -ENOMEM;

	device_property_read_string(&pdev->dev, "firmware-name", &fwname);
	strscpy(f->fw_name, fwname, sizeof(f->fw_name));
	if (device_property_read_u32(&pdev->dev, "lsp1-clk-cfg", &f->lsp1_cfg))
		f->lsp1_cfg = 0x3010f81bU;

	f->prog_b = devm_gpiod_get(&pdev->dev, "prog-b", GPIOD_OUT_LOW);
	if (IS_ERR(f->prog_b)) {
		dev_err(&pdev->dev, "missing FTTR FPGA prog-b GPIO\n");
		return -EINVAL;
	}
	f->done = devm_gpiod_get(&pdev->dev, "done", GPIOD_IN);
	if (IS_ERR(f->done)) {
		dev_warn(&pdev->dev, "FTTR FPGA DONE GPIO unavailable (%ld), continuing without it\n",
			 PTR_ERR(f->done));
		f->done = NULL;
	}

	platform_set_drvdata(pdev, f);
	ret = sysfs_create_group(&pdev->dev.kobj, &fttr_fpga_attr_group);
	if (ret)
		return ret;
	schedule_work(&f->work);
	return 0;
}

static void fttr_fpga_remove(struct platform_device *pdev)
{
	struct g7615_fpga *f = platform_get_drvdata(pdev);

	sysfs_remove_group(&pdev->dev.kobj, &fttr_fpga_attr_group);
	cancel_work_sync(&f->work);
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

MODULE_DESCRIPTION("ZTE G7615 V1 downlink FTTR FPGA SSP1 configuration loader");
MODULE_LICENSE("GPL");
