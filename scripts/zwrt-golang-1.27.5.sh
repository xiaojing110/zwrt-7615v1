#!/bin/sh
# Bump the pinned feeds/packages golang1.27 package to Go 1.27.5 and make 1.27
# the default Go version (xray-core 26.12.22 requires go >= 1.27).
# The ZWRT (immortalwrt openwrt-25.12) core cannot use a newer packages feed
# pin: feeds after 2026-11-27 include $(INCLUDE_DIR)/rust-package.mk, which
# this core does not have, breaking 30+ rust packages in `feeds install -a`.
# So we patch the pinned feed copy after `./scripts/feeds update -a`.
set -e
cd "$(dirname "$0")/.."
GL=feeds/packages/lang/golang
[ -f "$GL/golang1.27/Makefile" ] || { echo "feeds/packages missing; run ./scripts/feeds update -a first"; exit 1; }
# reset previous edits so the script is idempotent
git -C feeds/packages checkout -- lang/golang/golang1.27/Makefile lang/golang/golang-values.mk 2>/dev/null || true
sed -i 's/^GO_VERSION_PATCH:=.*/GO_VERSION_PATCH:=5/' "$GL/golang1.27/Makefile"
sed -i 's/^PKG_HASH:=.*/PKG_HASH:=72b8bac669666b1a72706f0703babf8936f316183afd4cdc479adb2a59b34779/' "$GL/golang1.27/Makefile"
sed -i 's/^GO_DEFAULT_VERSION:=.*/GO_DEFAULT_VERSION:=1.27/' "$GL/golang-values.mk"
echo "golang1.27: $(grep -E '^GO_VERSION_(MAJOR_MINOR|PATCH):=' $GL/golang1.27/Makefile | tr '\n' ' ')"
echo "GO_DEFAULT_VERSION: $(grep -E '^GO_DEFAULT_VERSION:=' $GL/golang-values.mk)"
