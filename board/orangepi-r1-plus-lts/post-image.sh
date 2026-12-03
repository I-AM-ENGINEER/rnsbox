#!/bin/bash
# RNSBox post-image for the Orange Pi R1 Plus LTS.
#
#  1. ship the /boot FAT flag files (hostname stamp; no usb.* gadget flags -
#     the Type-C port carries power only, there is no USB device controller
#     on a connector),
#  2. assemble idbloader.img (32K) + u-boot.itb (8M) + boot.vfat (16M) +
#     the GPT SD image with genimage,
#  3. tag the result as the board/variant image build.sh reports.
#
# The kernel Image + DTB are NOT on the FAT: U-Boot's distro boot scans the
# rootfs ext4 and loads /boot/Image via extlinux.conf (installed into the
# rootfs by post-build.sh, R2S layout).
set -e

BOARD_DIR="$(dirname "$0")"
: "${BINARIES_DIR:?}"
: "${TARGET_DIR:?}"
: "${BUILD_DIR:?}"

echo "rnsbox"       > "${BINARIES_DIR}/hostname"
date -u +%Y-%m-%dT%H:%M:%SZ > "${BINARIES_DIR}/ver"

GENIMAGE_TMP="${BUILD_DIR}/genimage.tmp"
rm -rf "${GENIMAGE_TMP}"

genimage \
	--rootpath "${TARGET_DIR}" \
	--tmppath "${GENIMAGE_TMP}" \
	--inputpath "${BINARIES_DIR}" \
	--outputpath "${BINARIES_DIR}" \
	--config "${BOARD_DIR}/genimage.cfg"

# build.sh exports RNSBOX_BOARD for the external-tree boards.

TAGGED="${BINARIES_DIR}/rnsbox-${RNSBOX_BOARD:-orangepi-r1-plus-lts}.img"
cp -f "${BINARIES_DIR}/sdcard.img" "${TAGGED}"
echo "post-image: ${TAGGED} ($(stat -c%s "${TAGGED}") bytes)"
