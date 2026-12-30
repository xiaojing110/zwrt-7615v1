// SPDX-License-Identifier: GPL-2.0-only
/*
 * fttr-ctl - G7615 V1 downlink FTTR control helper.
 *
 * Interfaces recovered from the stock firmware:
 *  1) /dev/peripheral (zte-g7615-periph.ko) FPGA register access:
 *       ioctl 0x35: 16-byte request, B[2]=addr_hi&0x7f, B[3]=addr_lo,
 *                   result at offset 12 (BE32 of the 7-byte SPI frame)
 *       ioctl 0x36: 16-byte request, B[2]=(addr_hi&0x7f)|0x80, B[3]=addr_lo,
 *                   B[4..7]=value big-endian (7-byte SPI frame)
 *     FPGA word 0x4400 (dtx_tx_cfg): bit0 pondis_soft, bit1 txen,
 *       bit2 scren, bit3 fecen, bit4 aesen, bit5 tx_bit_order.
 *       Stock init value 0x05 disables TX; 0x02 enables 1490nm TX.
 *  2) xpondrv OLT engine UDP command socket on 127.0.0.1:34567:
 *       request : u32 msg_id, u32 in_len, payload
 *       reply   : u32 msg_id, u32 out_len, payload
 *     msg 0x0e (set_dnopt_enable): payload {u16 link_id, u16 pad, u32 tx_dis}
 *       -> oltPonLinkSetOpticalInfo -> configLinkTransceiverOperate
 *       -> xpdrv_IOCtrl(0, 0x61) -> Drv_SetPonTxDis: 0 = TX on, 1 = TX off
 *     msg 0x0f (set_subonu_enable): payload {u32 op, u8 sn[8]}
 *       -> ponLinkOperationSn: 0 disable SN, 1 enable SN, 2 enable all SN,
 *          3 disable all SN
 *     msg 0x05 (get_onu_state): in_len=8 (all-zero SN = list all), reply
 *       0x58c bytes: u32 status, u32 count, u32 working, then count records
 *       of 0x2c bytes: record[0..7] = SN, record[8] = OLT MAC state,
 *       record[0x0c] = online/working flag, record[0x18] = mapped state.
 *     msg 0x01 (get_onu_optical_info): in_len=8 (SN), reply 0x18 bytes
 *       (u32 status + 5 u32 values from the OMCI optical-info query).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PPH_DEV		"/dev/peripheral"
#define PPH_IOC_SPI_READ	0x35UL
#define PPH_IOC_SPI_WRITE	0x36UL
#define XPONDRV_PORT	34567

struct pph_reg_op {
	uint8_t b[12];
	uint32_t result;
} __attribute__((packed));

static int udp_socket(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return fd;
}

static int xpondrv_cmd(uint32_t id, const void *in, uint32_t in_len,
		       void *out, uint32_t out_size, uint32_t *out_len)
{
	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(XPONDRV_PORT),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	uint8_t buf[2048];
	int fd, n;

	if (in_len > sizeof(buf) - 8)
		return -1;
	memcpy(buf, &id, 4);
	memcpy(buf + 4, &in_len, 4);
	if (in_len)
		memcpy(buf + 8, in, in_len);

	fd = udp_socket();
	if (fd < 0)
		return -1;
	n = sendto(fd, buf, 8 + in_len, 0, (struct sockaddr *)&sa, sizeof(sa));
	if (n < 0) {
		close(fd);
		return -1;
	}
	n = recvfrom(fd, buf, sizeof(buf), 0, NULL, NULL);
	close(fd);
	if (n < 8)
		return -1;
	memcpy(&id, buf, 4);
	memcpy(&in_len, buf + 4, 4);
	if ((uint32_t)n < 8 + in_len)
		return -1;
	if (out && out_size) {
		uint32_t copy = in_len < out_size ? in_len : out_size;
		memcpy(out, buf + 8, copy);
	}
	if (out_len)
		*out_len = in_len;
	return (int)id;
}

static int cmd_tx(int on)
{
	uint8_t req[8] = { 0 };
	uint8_t rsp[64];
	uint32_t rsp_len = 0;
	uint32_t val = on ? 0 : 1;	/* Drv_SetPonTxDis: 0 = TX on, 1 = TX off */
	int rc;

	memcpy(req + 4, &val, 4);
	rc = xpondrv_cmd(0x0e, req, sizeof(req), rsp, sizeof(rsp), &rsp_len);
	if (rc < 0) {
		fprintf(stderr, "xpondrv msg 0x0e failed: %s\n", strerror(errno));
		return 1;
	}
	printf("tx %s: msg=0x%02x out_len=%u status=%d\n", on ? "on" : "off",
	       rc, rsp_len, rsp_len >= 4 ? (int32_t)*(uint32_t *)rsp : -1);
	return (rsp_len >= 4 && *(uint32_t *)rsp == 0) ? 0 : 1;
}

static int cmd_sn(int all, int enable)
{
	uint8_t req[12] = { 0 };
	uint8_t rsp[64];
	uint32_t rsp_len = 0;
	uint32_t op = enable ? (all ? 2 : 1) : (all ? 3 : 0);
	int rc;

	memcpy(req, &op, 4);
	rc = xpondrv_cmd(0x0f, req, sizeof(req), rsp, sizeof(rsp), &rsp_len);
	if (rc < 0) {
		fprintf(stderr, "xpondrv msg 0x0f failed: %s\n", strerror(errno));
		return 1;
	}
	printf("sn %s%s: msg=0x%02x out_len=%u status=%d\n",
	       enable ? "enable " : "disable ", all ? "all" : "one",
	       rc, rsp_len, rsp_len >= 4 ? (int32_t)*(uint32_t *)rsp : -1);
	return (rsp_len >= 4 && *(uint32_t *)rsp == 0) ? 0 : 1;
}

static int cmd_reg(int write, unsigned long addr, unsigned long val)
{
	struct pph_reg_op op;
	int fd, rc;

	memset(&op, 0, sizeof(op));
	if (write) {
		op.b[2] = ((addr >> 8) & 0x7f) | 0x80;
		op.b[3] = addr & 0xff;
		op.b[4] = (val >> 24) & 0xff;
		op.b[5] = (val >> 16) & 0xff;
		op.b[6] = (val >> 8) & 0xff;
		op.b[7] = val & 0xff;
	} else {
		op.b[2] = (addr >> 8) & 0x7f;
		op.b[3] = addr & 0xff;
	}
	fd = open(PPH_DEV, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", PPH_DEV, strerror(errno));
		return 1;
	}
	rc = ioctl(fd, write ? PPH_IOC_SPI_WRITE : PPH_IOC_SPI_READ, &op);
	close(fd);
	if (rc < 0) {
		fprintf(stderr, "ioctl 0x%lx: %s\n", write ? PPH_IOC_SPI_WRITE : PPH_IOC_SPI_READ,
			strerror(errno));
		return 1;
	}
	if (write)
		printf("reg[%04lx] = %08lx (ok)\n", addr, val);
	else
		printf("reg[%04lx] = %08x\n", addr, op.result);
	return 0;
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int parse_hex(const char *s, uint8_t *out, int max)
{
	int n = 0;

	while (*s && n < max) {
		int hi, lo;

		while (*s == ' ' || *s == ':' || *s == ',')
			s++;
		if (!*s)
			break;
		hi = hexval((unsigned char)*s++);
		lo = hexval((unsigned char)*s++);
		if (hi < 0 || lo < 0)
			return -1;
		out[n++] = (hi << 4) | lo;
	}
	return n;
}

static int cmd_query(uint32_t id, const char *hex)
{
	uint8_t req[1024];
	uint8_t rsp[4096];
	uint32_t rsp_len = 0;
	int in_len = 0, rc, i;

	if (hex)
		in_len = parse_hex(hex, req, sizeof(req));
	if (in_len < 0) {
		fprintf(stderr, "bad hex payload\n");
		return 1;
	}
	rc = xpondrv_cmd(id, req, in_len, rsp, sizeof(rsp), &rsp_len);
	if (rc < 0) {
		fprintf(stderr, "xpondrv msg 0x%x failed: %s\n", id, strerror(errno));
		return 1;
	}
	printf("msg=0x%02x out_len=%u\n", rc, rsp_len);
	for (i = 0; i < (int)rsp_len; i++) {
		printf("%02x ", rsp[i]);
		if ((i & 15) == 15)
			printf("\n");
	}
	if (rsp_len & 15)
		printf("\n");
	return 0;
}

static int cmd_onus(void)
{
	uint8_t req[8] = { 0 };
	uint8_t rsp[4096];
	uint32_t rsp_len = 0;
	uint32_t count, working;
	int rc, i;

	rc = xpondrv_cmd(0x05, req, sizeof(req), rsp, sizeof(rsp), &rsp_len);
	if (rc < 0 || rsp_len < 12) {
		fprintf(stderr, "xpondrv msg 0x05 failed: %s\n", strerror(errno));
		return 1;
	}
	count = *(uint32_t *)(rsp + 4);
	working = *(uint32_t *)(rsp + 8);
	printf("[");
	for (i = 0; i < (int)count; i++) {
		uint8_t *rec = rsp + 12 + i * 0x2c;
		int j;

		if ((uint32_t)(rec - rsp + 0x2c) > rsp_len)
			break;
		if (i)
			printf(",");
		printf("{\"onu_id\":%d,\"sn\":\"", i + 1);
		for (j = 0; j < 8; j++)
			printf("%02x", rec[j]);
		/* Record layout (0x2c bytes): [8] OLT MAC state,
		 * [0x0c] online/working flag, [0x18] mapped state. */
		printf("\",\"state\":%u,\"mac_state\":%u,\"online\":%s}",
		       *(uint32_t *)(rec + 0x18), rec[8],
		       *(uint32_t *)(rec + 0x0c) ? "true" : "false");
	}
	printf("]\n");
	fprintf(stderr, "count=%u working=%u\n", count, working);
	return 0;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: fttr-ctl tx on|off\n"
		"       fttr-ctl sn all|one on|off\n"
		"       fttr-ctl reg-read <hex_addr>\n"
		"       fttr-ctl reg-write <hex_addr> <hex_val>\n"
		"       fttr-ctl query <msg_id> [hex_payload]\n"
		"       fttr-ctl onus\n"
		"       fttr-ctl init\n");
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		usage();
		return 2;
	}
	if (!strcmp(argv[1], "tx") && argc >= 3) {
		if (!strcmp(argv[2], "on"))
			return cmd_tx(1);
		if (!strcmp(argv[2], "off"))
			return cmd_tx(0);
	} else if (!strcmp(argv[1], "sn") && argc >= 4) {
		int all = !strcmp(argv[2], "all");
		int on = !strcmp(argv[3], "on");
		return cmd_sn(all, on);
	} else if (!strcmp(argv[1], "reg-read") && argc >= 3) {
		return cmd_reg(0, strtoul(argv[2], NULL, 16), 0);
	} else if (!strcmp(argv[1], "reg-write") && argc >= 4) {
		return cmd_reg(1, strtoul(argv[2], NULL, 16), strtoul(argv[3], NULL, 16));
	} else if (!strcmp(argv[1], "query") && argc >= 3) {
		return cmd_query(strtoul(argv[2], NULL, 0), argc >= 4 ? argv[3] : NULL);
	} else if (!strcmp(argv[1], "onus")) {
		return cmd_onus();
	} else if (!strcmp(argv[1], "init")) {
		int i, rc = 1;

		for (i = 0; i < 30; i++) {
			rc = cmd_tx(1);
			if (!rc)
				break;
			sleep(1);
		}
		if (!rc)
			cmd_sn(1, 1);
		return rc;
	}
	usage();
	return 2;
}
