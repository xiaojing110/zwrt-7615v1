// SPDX-License-Identifier: GPL-2.0
/*
 * /dev/peripheral compatibility driver for G7615 V1 downlink FTTR.
 *
 * ABI recovered from stock peripheral.ko pph_drv_ioctl and libminiolt.so:
 *  - ioctl 0x35 (FPGA reg read via spi0.0 / SSP0):
 *      struct 16B: u32 result at offset 12, command starts at offset 2
 *                  ([addr_hi & 0x7f, addr_lo, 0]) -> spi_write_then_read(3, 4),
 *                  result assembled big-endian from the 4 read bytes.
 *  - ioctl 0x36 (FPGA reg write via spi0.0):
 *      struct 16B: 7-byte SPI frame at offset 2 ([addr_hi|0x80, addr_lo, v3..v0, 0])
 *  - ioctl 0x17 / 0x18 (i2c1 byte read/write loop):
 *      struct 0x103 B: u8 slave, u8 reg, u8 len, u8 data[len] at +3
 *  - ioctl 0x12 / 0x13 (i2c0 byte read/write):
 *      struct 12B: u8 slave, u8 reg, u8 len_or_val
 *  - ioctl 0x20 / 0x21: MDIO (returned -EOPNOTSUPP if no mdio bus bound here)
 *
 * 32-bit ARM userspace (xpondrvARM32.bin, libminiolt.so) is ABI-identical for
 * these byte-packed structs, so .unlocked_ioctl and .compat_ioctl share code.
 */

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>

#define PPH_IOC_SPI_READ	0x35UL
#define PPH_IOC_SPI_WRITE	0x36UL
#define PPH_IOC_I2C1_READ	0x17UL
#define PPH_IOC_I2C1_WRITE	0x18UL
#define PPH_IOC_I2C0_READ	0x12UL
#define PPH_IOC_I2C0_WRITE	0x13UL
#define PPH_IOC_MDIO_READ	0x20UL
#define PPH_IOC_MDIO_WRITE	0x21UL

struct pph_reg_op {
	u8 bus;		/* 0 */
	u8 dev;		/* 1 */
	u8 a0;		/* 2: addr_hi */
	u8 a1;		/* 3: addr_lo */
	u8 b4, b5, b6, b7, b8, b9, b10, b11;
	u32 result;	/* 12 */
};
static_assert(sizeof(struct pph_reg_op) == 16);
static_assert(offsetof(struct pph_reg_op, result) == 12);

struct pph_i2c1_op {
	u8 slave;
	u8 reg;
	u8 len;
	u8 data[256];
};
static_assert(sizeof(struct pph_i2c1_op) == 0x103);

static struct spi_device *fpga_spi;
static struct mutex pph_lock;
static struct cdev pph_cdev;
static struct class *pph_class;
static dev_t pph_devt;

static int i2c_read_bytes(int adap_nr, u8 slave, u8 reg, u8 *buf, u8 len)
{
	struct i2c_adapter *adap;
	struct i2c_msg msgs[2];
	u8 i, val = 0;
	int ret = 0;

	adap = i2c_get_adapter(adap_nr);
	if (!adap)
		return -ENODEV;

	for (i = 0; i < len; i++) {
		u8 r = reg + i;

		msgs[0].addr = slave; msgs[0].flags = 0;
		msgs[0].len = 1; msgs[0].buf = &r;
		msgs[1].addr = slave; msgs[1].flags = I2C_M_RD;
		msgs[1].len = 1; msgs[1].buf = &val;
		if (i2c_transfer(adap, msgs, 2) != 2) {
			ret = -EIO;
			break;
		}
		buf[i] = val;
	}
	i2c_put_adapter(adap);
	return ret;
}

static int i2c_write_byte(int adap_nr, u8 slave, u8 reg, u8 val)
{
	struct i2c_adapter *adap;
	struct i2c_msg msg;
	u8 buf[2] = { reg, val };
	int ret;

	adap = i2c_get_adapter(adap_nr);
	if (!adap)
		return -ENODEV;
	msg.addr = slave;
	msg.flags = 0;
	msg.len = 2;
	msg.buf = buf;
	ret = (i2c_transfer(adap, &msg, 1) == 1) ? 0 : -EIO;
	i2c_put_adapter(adap);
	return ret;
}

static long pph_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	long ret = 0;

	mutex_lock(&pph_lock);
	switch (cmd) {
	case PPH_IOC_SPI_READ: {
		struct pph_reg_op p;
		struct spi_transfer t = { };
		struct spi_message m;
		u8 tx[7] = { 0 };
		u8 rx[7] = { 0 };

		if (copy_from_user(&p, uarg, sizeof(p))) {
			ret = -EFAULT;
			break;
		}
		if (!fpga_spi) {
			ret = -ENODEV;
			break;
		}
		/* Single 7-byte frame keeps CS asserted across addr + data (upstream
		 * g7615_read uses 7-byte transfer; result is rx[3..6] BE32, stored
		 * little-endian at offset 12 as stock spi_readbs produced). */
		memcpy(tx, &p.a0, 3);
		t.tx_buf = tx;
		t.rx_buf = rx;
		t.len = 7;
		t.speed_hz = 1000000;
		spi_message_init(&m);
		spi_message_add_tail(&t, &m);
		if (spi_sync(fpga_spi, &m)) {
			ret = -EIO;
			break;
		}
		p.result = ((u32)rx[3] << 24) | ((u32)rx[4] << 16) |
			   ((u32)rx[5] << 8) | rx[6];
		if (copy_to_user(uarg, &p, sizeof(p)))
			ret = -EFAULT;
		break;
	}
	case PPH_IOC_SPI_WRITE: {
		struct pph_reg_op p;
		struct spi_transfer t = { };
		struct spi_message m;

		if (copy_from_user(&p, uarg, sizeof(p))) {
			ret = -EFAULT;
			break;
		}
		if (!fpga_spi) {
			ret = -ENODEV;
			break;
		}
		t.tx_buf = &p.a0;
		t.len = 7;
		spi_message_init(&m);
		spi_message_add_tail(&t, &m);
		ret = spi_sync(fpga_spi, &m);
		break;
	}
	case PPH_IOC_I2C1_READ: {
		struct pph_i2c1_op p;

		if (copy_from_user(&p, uarg, sizeof(p))) {
			ret = -EFAULT;
			break;
		}
		p.len = min_t(u8, p.len, (u8)255);
		if (p.len == 0) {
			ret = -EINVAL;
			break;
		}
		ret = i2c_read_bytes(1, p.slave, p.reg, p.data, p.len);
		if (ret)
			break;
		if (copy_to_user(uarg, &p, sizeof(p)))
			ret = -EFAULT;
		break;
	}
	case PPH_IOC_I2C1_WRITE: {
		struct pph_i2c1_op p;
		u8 i;

		if (copy_from_user(&p, uarg, sizeof(p))) {
			ret = -EFAULT;
			break;
		}
		p.len = min_t(u8, p.len, (u8)255);
		for (i = 0; i < p.len; i++) {
			ret = i2c_write_byte(1, p.slave, p.reg + i, p.data[i]);
			if (ret)
				break;
		}
		break;
	}
	case PPH_IOC_I2C0_READ: {
		u8 b[12];

		if (copy_from_user(b, uarg, 12)) {
			ret = -EFAULT;
			break;
		}
		if (b[2] == 0 || b[2] > 9) {
			ret = -EINVAL;
			break;
		}
		ret = i2c_read_bytes(0, b[0], b[1], &b[3], b[2]);
		if (!ret && copy_to_user(uarg, b, 12))
			ret = -EFAULT;
		break;
	}
	case PPH_IOC_I2C0_WRITE: {
		u8 b[12];

		if (copy_from_user(b, uarg, 12))
			ret = -EFAULT;
		else
			ret = i2c_write_byte(0, b[0], b[1], b[2]);
		break;
	}
	case PPH_IOC_MDIO_READ:
	case PPH_IOC_MDIO_WRITE:
	default:
		ret = -EOPNOTSUPP;
		break;
	}
	mutex_unlock(&pph_lock);
	return ret;
}

static int pph_open(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations pph_fops = {
	.owner = THIS_MODULE,
	.open = pph_open,
	.unlocked_ioctl = pph_ioctl,
	.compat_ioctl = pph_ioctl,
};

static int fttr_periph_spi_probe(struct spi_device *spi)
{
	int ret;

	fpga_spi = spi;
	ret = alloc_chrdev_region(&pph_devt, 0, 1, "peripheral");
	if (ret)
		return ret;
	cdev_init(&pph_cdev, &pph_fops);
	pph_cdev.owner = THIS_MODULE;
	ret = cdev_add(&pph_cdev, pph_devt, 1);
	if (ret)
		goto err_cdev;
	pph_class = class_create("peripheral");
	if (IS_ERR(pph_class)) {
		ret = PTR_ERR(pph_class);
		goto err_class;
	}
	device_create(pph_class, NULL, pph_devt, NULL, "peripheral");
	mutex_init(&pph_lock);
	dev_info(&spi->dev, "g7615-fttr-periph: /dev/peripheral registered on %pOF (bus %u, %u Hz)\n",
		 spi->dev.of_node, spi->controller->bus_num, spi->max_speed_hz);
	return 0;

err_class:
	cdev_del(&pph_cdev);
err_cdev:
	unregister_chrdev_region(pph_devt, 1);
	fpga_spi = NULL;
	return ret;
}

static void fttr_periph_spi_remove(struct spi_device *spi)
{
	device_destroy(pph_class, pph_devt);
	class_destroy(pph_class);
	cdev_del(&pph_cdev);
	unregister_chrdev_region(pph_devt, 1);
	fpga_spi = NULL;
}

static const struct of_device_id fttr_periph_of_match[] = {
	{ .compatible = "zte,g7615-fttr-fpga-regs" },
	{ }
};
MODULE_DEVICE_TABLE(of, fttr_periph_of_match);

static const struct spi_device_id fttr_periph_ids[] = {
	{ "g7615-fttr-fpga-regs", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, fttr_periph_ids);

static struct spi_driver fttr_periph_driver = {
	.probe = fttr_periph_spi_probe,
	.remove = fttr_periph_spi_remove,
	.driver = {
		.name = "zte-g7615-fttr-periph",
		.of_match_table = fttr_periph_of_match,
	},
	.id_table = fttr_periph_ids,
};
module_spi_driver(fttr_periph_driver);

MODULE_DESCRIPTION("G7615 V1 FTTR /dev/peripheral ioctl compatibility");
MODULE_LICENSE("GPL");
