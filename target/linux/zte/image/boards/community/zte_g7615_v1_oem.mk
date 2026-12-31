# SPDX-License-Identifier: GPL-2.0-only
#
# ZTE ZXHN G7615 V1 (CT, vid=91 / vid=141) - stock/OEM SPI-NAND layout profile.
#
# Hardware read from the running stock unit (SoftwareVer=V2.0.0P1N50,
# U-Boot 2016.01-rc3, Linux 4.19.136):
#  - CT product_vid 0x5b (vid=91) and 0x8d (vid=141), same stock partition map
#  - ZX279132 (4x Cortex-A53), 512 MiB DDR (patch=9ef80000, mem=512M)
#  - 256 MiB SPI-NAND, stock /proc/mtd map:
#      u-boot 3M | others 2M | parameter tags 4M | wlan 4M | usercfg 8M |
#      dbus 2M | kernel1 48M @0x0170000 | kernel2 48M @0x04700000 |
#      framework 16M | framework1 16M | plugin_data 104M | (1M tail)
#  - ZWRT plan: kernel 48M @0x01700000 raw 64-bit FIT (conf@132SG, fit-64bit,
#      MTD label "kernel" for platform.sh kernel+ubi nand_do_upgrade) +
#      ubi 184M @0x04700000 (kernel2+framework+framework1+plugin_data
#      reclaimed as one linux,ubi volume; rootfs + rootfs_data via
#      sysupgrade-tar).
#  - Stock U-Boot verifies the ZTE 0x99999999 signature: boot ZWRT through
#      BootWeb / RAM loader, or install a bootable loader (Syzygy M6.16-OPEN)
#      before expecting kernel1 to come up across reboots.
#  - 2.5G RTL8221B lan1 (XMAC1/UNI SerDes direct, MDIO0 PHY1), 3x 1G
#      lan2..lan4 (internal GE PHY 0xb..0xd), dual xHCI USB,
#      adaptive multi-BOSA PON on i2c0 (p0-7/p0-8).
#  - Downstream FTTR (slave ONU): UX3326 BoB on hardware i2c1 @0x60
#      (p0-9 SCL / p0-10 SDA), external FPGA (stock fpga_firmware*.bin,
#      fpga_download.ko) + SoC PON upmode (stock pondrv_upmode.ko);
#      no ZX279201 companion on this board.

define Device/zte_g7615_v1_oem
  $(Device/zte-xgpon-onu-nand-ubi)
  BOARD_NAME := zte_g7615-v1-oem
  DEVICE_VENDOR := ZTE
  DEVICE_MODEL := ZXHN G7615 V1 (stock layout)
  DEVICE_DTS := zx279132-zte-g7615-v1-oem
  DEVICE_DTS_CONFIG := conf@132SG
  KERNEL_SIZE := 49152k
  KERNEL_INITRAMFS = kernel-bin | gzip | fit-64bit gzip $$(KDIR)/image-$$(firstword $$(DEVICE_DTS)).dtb with-initrd
  KERNEL = kernel-bin | gzip | fit-64bit gzip $$(KDIR)/image-$$(firstword $$(DEVICE_DTS)).dtb
	DEVICE_PACKAGES += \
	kmod-mt7915e \
	kmod-mt7916-firmware \
	kmod-zte-nnp-wed \
	zte-nnp-wed-diag \
	wpad-openssl \
	zte-wlan-caldata \
	$(ZTE_WIFI_MESH_PACKAGES) \
	luci-app-zte-fttr \
	zte-g7615-fttr-olt
  SUPPORTED_DEVICES := zte,g7615-v1-oem zte,g7615-ct
endef
TARGET_DEVICES += zte_g7615_v1_oem
