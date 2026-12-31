# SPDX-License-Identifier: GPL-2.0-only
#
# G7615 V1 (CT vid=91 / vid=141) downlink FTTR mini-OLT support package:
#   - out-of-tree kernel modules (no kernel Kconfig/Makefile patches needed):
#       zx279132-fttr-fpga.ko  - SRAM FPGA bitstream loader (stock GPIO sequence)
#       zte-g7615-periph.ko    - /dev/peripheral ioctl ABI on SSP0 FPGA regs
#   - ux3326-bringup           - UX3326 BoB @ i2c1 0x60 static calibration loader
#   - bundled stock OLT engine (xpondrvARM32.bin, 32-bit ARM glibc, run via
#     bundled glibc 2.26 ld-linux loader + libctsgw; CONFIG_COMPAT=y is already
#     enabled in the target kernel)
#   - FPGA bitstream + UX3326 calibration blob from this machine's stock flash

include $(TOPDIR)/rules.mk

PKG_NAME:=zte-g7615-fttr-olt
PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=ZWRT Engineering

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk
include $(INCLUDE_DIR)/kernel.mk

define Package/zte-g7615-fttr-olt
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=PON & Optical
  TITLE:=ZTE G7615 V1 FTTR downlink OLT (FPGA + UX3326 + stock OLT engine)
  DEPENDS:=@TARGET_zte_zx279132 +kmod-i2c-core +kmod-spi-zx279133-ssp +kmod-dummy +ip-full
endef

define Package/zte-g7615-fttr-olt/description
 Enables the ZTE G7615 V1 (vid=91/141) downstream GPON FTTR optical port used
 to connect a slave ONU. Bundles the FPGA configuration bitstream, the UX3326
 BoB calibration blob, the stock xpondrvARM32.bin OLT engine with its 32-bit
 glibc runtime, and native out-of-tree kernel drivers for FPGA configuration
 and the /dev/peripheral ioctl interface.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/*.c ./src/Makefile $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(MAKE) -C "$(LINUX_DIR)" M="$(PKG_BUILD_DIR)" ARCH="$(LINUX_KARCH)" \
		CROSS_COMPILE="$(TARGET_CROSS)" modules
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -O2 -Wall \
		-o $(PKG_BUILD_DIR)/ux3326-bringup $(PKG_BUILD_DIR)/ux3326-bringup.c -lm
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -O2 -Wall \
		-o $(PKG_BUILD_DIR)/fttr-ctl $(PKG_BUILD_DIR)/fttr-ctl.c
endef

KMOD_DIR:=/lib/modules/g7615-fttr
OLT_DIR:=/usr/libexec/zte-g7615-fttr

define Package/zte-g7615-fttr-olt/install
	$(INSTALL_DIR) $(1)$(KMOD_DIR) $(1)$(OLT_DIR)/lib $(1)/etc/init.d \
		$(1)/etc/zte $(1)/lib/firmware/zte/g7615-v1-fpga $(1)/usr/sbin
	$(INSTALL_BIN) ./files/tso $(1)/usr/sbin/tso

	$(INSTALL_DATA) $(PKG_BUILD_DIR)/zx279132-fttr-fpga.ko $(1)$(KMOD_DIR)/
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/zte-g7615-periph.ko $(1)$(KMOD_DIR)/

	$(INSTALL_BIN) $(PKG_BUILD_DIR)/ux3326-bringup $(1)$(OLT_DIR)/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/fttr-ctl $(1)$(OLT_DIR)/
	$(INSTALL_BIN) ./files/blobs/xpondrvARM32.bin $(1)$(OLT_DIR)/
	$(INSTALL_DATA) ./files/blobs/libctsgw.so $(1)$(OLT_DIR)/lib/
	$(CP) ./files/lib/* $(1)$(OLT_DIR)/lib/
	chmod 0755 $(1)$(OLT_DIR)/lib/*.so*

	(cd $(1)$(OLT_DIR)/lib && \
		ln -sf ld-2.26.so ld-linux.so.3 && \
		ln -sf libc-2.26.so libc.so.6 && \
		ln -sf libm-2.26.so libm.so.6 && \
		ln -sf libpthread-2.26.so libpthread.so.0 && \
		ln -sf libdl-2.26.so libdl.so.2 && \
		ln -sf librt-2.26.so librt.so.1)

	$(INSTALL_DATA) ./files/blobs/fpga_firmware.bin $(1)/lib/firmware/zte/g7615-v1-fpga/fpga_firmware.bin
	$(INSTALL_DATA) ./files/blobs/bob_ux3326.bin $(1)/etc/zte/bob_ux3326.bin
	$(INSTALL_BIN) ./files/zte-g7615-fttr.init $(1)/etc/init.d/zte-g7615-fttr
	$(INSTALL_BIN) ./files/fttr-watchdog.sh $(1)$(OLT_DIR)/fttr-watchdog.sh
endef

$(eval $(call BuildPackage,zte-g7615-fttr-olt))
