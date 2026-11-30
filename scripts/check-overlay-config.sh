#!/bin/bash
# check-overlay-config.sh — fail when a board's overlay runs a program whose
# package its defconfig does not build.
#
# A rootfs overlay script can name a tool the image never gets: S35wifi on
# the Sophgo boards starts `dhcpcd` for the STA link, and three defconfigs
# shipped without BR2_PACKAGE_DHCPCD, so the STA associated and stayed
# without an address (2026-11-30, LicheeRV Nano). gen-defconfigs.sh --check
# only says the defconfig matches its delta; this checks the delta against
# the scripts the board installs.
#
# Usage: scripts/check-overlay-config.sh        (run from build.sh; no args)
#
# To watch another tool, add a line to the table below.

set -u

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"

# tool name (as typed in a script) | Buildroot symbol that must be set |
# symbol whose presence makes the rule apply (empty: always)
#
# dhcpcd is the STA link's DHCP client, so the rule applies to a board that
# builds the station (wpa_supplicant). A board without a radio installs the
# same S35wifi, which then never reaches the call.
TABLE="
dhcpcd|BR2_PACKAGE_DHCPCD|BR2_PACKAGE_WPA_SUPPLICANT
"

bad=0
for defcfg in "$ROOT"/configs/rnsbox_*_defconfig; do
    name="$(basename "$defcfg" _defconfig)"
    overlays="$(sed -n 's/^BR2_ROOTFS_OVERLAY="\(.*\)"$/\1/p' "$defcfg")"
    [ -n "$overlays" ] || continue
    while IFS='|' read -r tool symbol needs; do
        [ -n "$tool" ] || continue
        if [ -n "$needs" ] && ! grep -q "^${needs}=y" "$defcfg"; then continue; fi
        grep -q "^${symbol}=y" "$defcfg" && continue
        for ov in $overlays; do
            dir="$ROOT/${ov#*\$(BR2_EXTERNAL_RNSBOX_PATH)/}"
            [ -d "$dir/etc" ] || continue
            # A call, not a mention: the tool as a command word on a line
            # that is not a comment.
            hit="$(grep -rnE "(^|[[:space:];|(])${tool}([[:space:]]|$)" \
                        "$dir"/etc/init.d 2>/dev/null | grep -v ':[[:space:]]*#' | head -n 1)"
            if [ -n "$hit" ]; then
                where="$(printf '%s' "$hit" | cut -d: -f1,2)"
                echo "ERROR: $name: ${where##*/} runs '$tool', but $symbol is not set in $(basename "$defcfg")" >&2
                bad=1
            fi
        done
    done <<EOF
$TABLE
EOF
done

[ "$bad" = 0 ] && exit 0
echo "fix: add the missing symbol to configs/boards/<board>.config and run scripts/gen-defconfigs.sh" >&2
exit 1
