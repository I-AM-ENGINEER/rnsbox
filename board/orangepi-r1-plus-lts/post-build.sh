#!/bin/sh
# RNSBox post-build for the Orange Pi R1 Plus LTS: install the extlinux
# config U-Boot's distro boot scans for (rootfs /boot, R2S layout; the
# kernel Image + DTB land there too via BR2_LINUX_KERNEL_INSTALL_TARGET),
# keep every overlay init script executable (the git checkout does not
# preserve the +x bit; busybox rc and the portal's execve() reject
# non-executable S* scripts) and narrow the permissions of the shipped
# secrets.
set -e

BOARD_DIR="$(dirname "$0")"
mkdir -p "${TARGET_DIR}/boot" "${TARGET_DIR}/var/lock"
install -m 0644 -D "${BOARD_DIR}/extlinux.conf" \
	"${TARGET_DIR}/boot/extlinux/extlinux.conf"

if [ -d "${TARGET_DIR}/etc/init.d" ]; then
	chmod 0755 "${TARGET_DIR}"/etc/init.d/S* \
	           "${TARGET_DIR}/etc/init.d/rcS" "${TARGET_DIR}/etc/init.d/rcK" 2>/dev/null || true
fi

for f in etc/rnsbox/wifi.conf etc/rnsbox/rnsh.conf etc/reticulum/config; do
	if [ -f "${TARGET_DIR}/${f}" ]; then
		chmod 0600 "${TARGET_DIR}/${f}"
	fi
done
