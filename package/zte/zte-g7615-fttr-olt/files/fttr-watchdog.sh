#!/bin/sh
# ZTE G7615 V1 downlink FTTR: re-apply the stock xpondrv runtime state after
# every xpondrv (re)start.
#
# Stock xpondrv expects its management daemon (fttr/miniolt) to put it in
# line-card-in-service / auth-mode-all-SN / allow-temporary-ONU state and to
# enable TX + SN acquisition.  On this board that daemon does not exist, so
# this loop waits for a new xpondrv PID and applies the same state with the
# fixed (ET_EXEC) addresses plus fttr-ctl init (msg 0x0e / 0x0f).

BASE=/usr/libexec/zte-g7615-fttr

set_olt_flags() {
	local pid="$1"
	[ -n "$pid" ] || return 1
	[ -e /tmp/.fttr_one ] || printf '\001' > /tmp/.fttr_one
	dd if=/tmp/.fttr_one of="/proc/$pid/mem" bs=1 seek=$((0x7d8f48)) conv=notrunc 2>/dev/null
	dd if=/tmp/.fttr_one of="/proc/$pid/mem" bs=1 seek=$((0x7ef348)) conv=notrunc 2>/dev/null
	dd if=/tmp/.fttr_one of="/proc/$pid/mem" bs=1 seek=$((0x887565)) conv=notrunc 2>/dev/null
	return 0
}

last_pid=""
while true; do
	pid=""
	for p in /proc/[0-9]*; do
		[ -r "$p/cmdline" ] || continue
		c="$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)"
		case "$c" in
			*xpondrvARM32.bin*) pid="${p#/proc/}"; break ;;
		esac
	done
	if [ -n "$pid" ] && [ "$pid" != "$last_pid" ]; then
		set_olt_flags "$pid"
		"$BASE/fttr-ctl" init >/dev/null 2>&1
		last_pid="$pid"
	fi
	sleep 2
done
