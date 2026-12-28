// SPDX-License-Identifier: GPL-2.0
/*
 * Standalone UX3326 BoB static calibration bring-up for G7615 V1 downlink FTTR.
 * Programs registers 0x00..0x27 from the 1344-byte factory bob_ux3326.bin at
 * 1 ms/byte with readback verification (same sequence as UX3326.ko / ux3326.c).
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define UX3326_ADDR	0x60
#define CAL_SIZE	1344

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

int main(int argc, char **argv)
{
	/* Prefer the calibration blob read from THIS unit's flash; the bundled
	 * /etc/zte copy is only a fallback for units whose tagparam is empty. */
	const char *cands[4] = { NULL, "/tagparam/bob_ux3326.bin", "/etc/zte/bob_ux3326.bin", NULL };
	uint8_t cal[CAL_SIZE];
	uint8_t id = 0xff;
	char devpath[32];
	int bus, fd = -1, n, r;
	FILE *f = NULL;
	const char *cal_path = NULL;

	if (argc > 1)
		cands[0] = argv[1];

	memset(cal, 0, sizeof(cal));
	for (int c = 0; c < 3 && cands[c]; c++) {
		f = fopen(cands[c], "rb");
		if (!f)
			continue;
		if (fread(cal, 1, CAL_SIZE, f) != CAL_SIZE) {
			fprintf(stderr, "ux3326-bringup: short read on %s\n", cands[c]);
			fclose(f);
			f = NULL;
			continue;
		}
		fclose(f);
		cal_path = cands[c];
		break;
	}
	if (!cal_path) {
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
