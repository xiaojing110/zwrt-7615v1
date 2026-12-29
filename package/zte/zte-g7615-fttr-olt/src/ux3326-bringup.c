// SPDX-License-Identifier: GPL-2.0
/*
 * Standalone UX3326 BoB static calibration bring-up for G7615 V1 downlink FTTR.
 * Programs registers 0x00..0x27 from the 1344-byte factory bob_ux3326.bin at
 * 1 ms/byte with readback verification (same sequence as UX3326.ko / ux3326.c).
 *
 * Subcommands:
 *   (none)            load calibration, program 0x00..0x27, verify readback
 *   status | status-json
 *                     read live DDM registers 0x2e..0x35 and print JSON:
 *                     calibrated / cal_file / cal_crc32 / tx_dbm / bias_ma /
 *                     temp_c / vcc_v  (used by luci-app-zte-fttr on boards
 *                     without zte-fttrd, i.e. the G7615 V1 FPGA+UX3326 path)
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define UX3326_ADDR	0x60
#define CAL_SIZE	1344

#define CAL_BIAS_SLOPE	0x4d8
#define CAL_BIAS_OFF	0x4e0
#define CAL_TEMP_SLOPE	0x4e8
#define CAL_TEMP_OFF	0x4f0
#define CAL_VOLT_SLOPE	0x4f8
#define CAL_VOLT_OFF	0x500
#define CAL_TXP_SLOPE	0x508
#define CAL_TXP_OFF	0x510
#define CAL_CRC_OFF	0x53c

static const char *const ux3326_cal_cands[] = {
	"/tagparam/bob_ux3326.bin",
	"/etc/zte/bob_ux3326.bin",
	"/lib/firmware/zte/bob_ux3326.bin",
};

static void msleep(unsigned int ms)
{
	struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

static int i2c_read_reg(int fd, uint8_t reg, uint8_t *val)
{
	struct i2c_msg msgs[2] = {
		{ .addr = UX3326_ADDR, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = UX3326_ADDR, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	struct i2c_rdwr_ioctl_data data = { .msgs = msgs, .nmsgs = 2 };

	return ioctl(fd, I2C_RDWR, &data) < 0 ? -1 : 0;
}

static int i2c_write_reg(int fd, uint8_t reg, uint8_t val)
{
	uint8_t buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr = UX3326_ADDR, .flags = 0, .len = 2, .buf = buf
	};
	struct i2c_rdwr_ioctl_data data = { .msgs = &msg, .nmsgs = 1 };

	return ioctl(fd, I2C_RDWR, &data) < 0 ? -1 : 0;
}

static int i2c_read_be16(int fd, uint8_t reg, uint16_t *out)
{
	uint8_t hi, lo;

	if (i2c_read_reg(fd, reg, &hi) != 0 || i2c_read_reg(fd, (uint8_t)(reg + 1), &lo) != 0)
		return -1;
	*out = ((uint16_t)hi << 8) | lo;
	return 0;
}

static double read_le_double(const uint8_t *p)
{
	double v;

	memcpy(&v, p, sizeof(v));
	return v;
}

/* Reflected IEEE 802.3 CRC32 (same as ux3326_crc32_le in zte-fttrd/ux3326.c) */
static uint32_t ux3326_crc32_le(const uint8_t *buf, size_t len)
{
	uint32_t crc = 0xffffffffU;

	for (size_t i = 0; i < len; i++) {
		crc ^= buf[i];
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
	}
	return ~crc;
}

static int find_ux3326_bus(void)
{
	DIR *d = opendir("/sys/bus/i2c/devices");
	struct dirent *de;
	int bus = -1;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL) {
		unsigned int n;
		char p[256];
		struct stat st;

		if (sscanf(de->d_name, "i2c-%u", &n) != 1)
			continue;
		snprintf(p, sizeof(p), "/sys/bus/i2c/devices/%u-%04x", n, UX3326_ADDR);
		if (stat(p, &st) == 0) {
			bus = (int)n;
			break;
		}
	}
	closedir(d);
	return bus;
}

/*
 * Calibration lookup order: explicit argv[1] file, this unit's /tagparam copy
 * from flash, then the bundled /etc/zte copy. Returns 0 and fills cal/path on
 * success.
 */
static int load_cal(const char *arg, uint8_t *cal, char *path, size_t pathlen)
{
	const char *cands[5];
	int n = 0;

	if (arg && arg[0] && strcmp(arg, "status") && strcmp(arg, "status-json"))
		cands[n++] = arg;
	for (size_t i = 0; i < sizeof(ux3326_cal_cands) / sizeof(ux3326_cal_cands[0]); i++)
		cands[n++] = ux3326_cal_cands[i];

	for (int i = 0; i < n; i++) {
		FILE *f = fopen(cands[i], "rb");

		if (!f)
			continue;
		if (fread(cal, 1, CAL_SIZE, f) != CAL_SIZE) {
			fprintf(stderr, "ux3326-bringup: short read on %s\n", cands[i]);
			fclose(f);
			continue;
		}
		fclose(f);
		if (path && pathlen)
			snprintf(path, pathlen, "%s", cands[i]);
		return 0;
	}
	return -1;
}

static void json_dbm_or_null(double dbm, int ok)
{
	if (ok)
		printf("%.2f", dbm);
	else
		printf("null");
}

static int status_json(void)
{
	uint8_t cal[CAL_SIZE];
	char cal_path[256] = "";
	int have_cal, bus, fd, id_ok = 0;
	uint8_t id = 0xff;
	uint16_t raw_t = 0, raw_v = 0, raw_b = 0, raw_p = 0;
	int ok_t = 0, ok_v = 0, ok_b = 0, ok_p = 0;
	double temp_c = 0, vcc_v = 0, bias_ma = 0, txp_01uw = 0, tx_dbm = 0;
	uint32_t crc = 0, crc_stored = 0;

	memset(cal, 0, sizeof(cal));
	have_cal = (load_cal(NULL, cal, cal_path, sizeof(cal_path)) == 0);
	if (have_cal) {
		crc = ux3326_crc32_le(cal, CAL_CRC_OFF);
		crc_stored = (uint32_t)cal[CAL_CRC_OFF] |
			     ((uint32_t)cal[CAL_CRC_OFF + 1] << 8) |
			     ((uint32_t)cal[CAL_CRC_OFF + 2] << 16) |
			     ((uint32_t)cal[CAL_CRC_OFF + 3] << 24);
	}

	bus = find_ux3326_bus();
	if (bus < 0)
		bus = 1;
	{
		char devpath[32];
		snprintf(devpath, sizeof(devpath), "/dev/i2c-%d", bus);
		fd = open(devpath, O_RDWR | O_CLOEXEC);
	}
	if (fd >= 0 && i2c_read_reg(fd, 0x00, &id) == 0 && id != 0xff)
		id_ok = 1;

	if (fd >= 0 && id_ok) {
		if (i2c_read_be16(fd, 0x2e, &raw_t) == 0 && raw_t != 0 && raw_t != 0xffff) {
			double slope = have_cal ? read_le_double(cal + CAL_TEMP_SLOPE) : 1.906392536;
			double off = have_cal ? read_le_double(cal + CAL_TEMP_OFF) : -28981.266;
			temp_c = ((double)raw_t * slope + off) / 256.0;
			ok_t = (temp_c > -128.0 && temp_c < 128.0);
		}
		if (i2c_read_be16(fd, 0x30, &raw_v) == 0 && raw_v != 0 && raw_v != 0xffff) {
			double slope = have_cal ? read_le_double(cal + CAL_VOLT_SLOPE) : 0.917;
			double off = have_cal ? read_le_double(cal + CAL_VOLT_OFF) : 168.0;
			vcc_v = ((double)raw_v * slope + off) / 10000.0;
			ok_v = (vcc_v > 0.0 && vcc_v < 6.0);
		}
		if (i2c_read_be16(fd, 0x32, &raw_b) == 0 && raw_b != 0xffff) {
			double slope = have_cal ? read_le_double(cal + CAL_BIAS_SLOPE) : 1.278;
			double off = have_cal ? read_le_double(cal + CAL_BIAS_OFF) : 0.0;
			bias_ma = ((double)raw_b * slope + off) / 500.0;
			ok_b = (bias_ma >= 0.0 && bias_ma < 200.0);
		}
		if (i2c_read_be16(fd, 0x34, &raw_p) == 0 && raw_p != 0xffff) {
			double slope = have_cal ? read_le_double(cal + CAL_TXP_SLOPE) : 0.95;
			double off = have_cal ? read_le_double(cal + CAL_TXP_OFF) : 0.0;
			txp_01uw = (double)raw_p * slope + off;
			if (txp_01uw > 0.0) {
				tx_dbm = 10.0 * log10(txp_01uw * 1e-4);
				ok_p = (tx_dbm > -40.0 && tx_dbm < 10.0);
			}
		}
	}
	if (fd >= 0)
		close(fd);

	printf("{\"present\":%s,\"bob_chip\":\"UX3326\",\"bob_id\":%u,\"bob_id_ok\":%s,"
	       "\"calibrated\":%s,\"cal_file\":\"%s\",\"cal_crc32\":\"0x%08x\","
	       "\"cal_crc_ok\":%s,\"tx_dbm\":",
	       id_ok ? "true" : "false", (unsigned)id, id_ok ? "true" : "false",
	       have_cal ? "true" : "false", cal_path[0] ? cal_path : "",
	       (unsigned)crc, (have_cal && crc == crc_stored) ? "true" : "false");
	json_dbm_or_null(tx_dbm, ok_p);
	printf(",\"bias_ma\":");
	if (ok_b)
		printf("%.2f", bias_ma);
	else
		printf("null");
	printf(",\"temp_c\":");
	if (ok_t)
		printf("%.1f", temp_c);
	else
		printf("null");
	printf(",\"vcc_v\":");
	if (ok_v)
		printf("%.3f", vcc_v);
	else
		printf("null");
	printf("}\n");
	return 0;
}

int main(int argc, char **argv)
{
	uint8_t cal[CAL_SIZE];
	char cal_path[256] = "";
	uint8_t id = 0xff;
	char devpath[32];
	int bus, fd = -1, n, r;

	if (argc > 1 && (!strcmp(argv[1], "status") || !strcmp(argv[1], "status-json")))
		return status_json();

	/* Prefer the calibration blob read from THIS unit's flash; the bundled
	 * /etc/zte copy is only a fallback for units whose tagparam is empty. */
	if (load_cal(argc > 1 ? argv[1] : NULL, cal, cal_path, sizeof(cal_path)) != 0) {
		fprintf(stderr, "ux3326-bringup: no calibration blob\n");
		return 1;
	}
	printf("ux3326-bringup: calibration source %s\n", cal_path);

	bus = find_ux3326_bus();
	if (bus < 0)
		bus = 1;
	snprintf(devpath, sizeof(devpath), "/dev/i2c-%d", bus);
	fd = open(devpath, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "ux3326-bringup: cannot open %s: %s\n", devpath, strerror(errno));
		return 1;
	}

	if (i2c_read_reg(fd, 0x00, &id) != 0 || id == 0xff) {
		fprintf(stderr, "ux3326-bringup: UX3326 not responding at %s (id=0x%02x)\n", devpath, id);
		close(fd);
		return 1;
	}

	for (n = 0; n < 2; n++) {
		int ok = 1;

		for (r = 0; r < 0x28; r++) {
			if (i2c_write_reg(fd, (uint8_t)r, cal[r]) < 0) {
				fprintf(stderr, "ux3326-bringup: write reg 0x%02x failed\n", r);
				close(fd);
				return 1;
			}
			msleep(1);
		}
		for (r = 0; r < 0x28; r++) {
			uint8_t cur = 0;
			if (i2c_read_reg(fd, (uint8_t)r, &cur) != 0 || cur != cal[r]) {
				ok = 0;
				break;
			}
		}
		if (ok) {
			printf("ux3326-bringup: programmed 0x00..0x27 on %s (id=0x%02x, reg08=0x%02x)\n",
			       devpath, id, cal[0x08]);
			close(fd);
			return 0;
		}
	}
	fprintf(stderr, "ux3326-bringup: readback mismatch after 2 attempts\n");
	close(fd);
	return 1;
}
