#!/bin/bash
# build.sh — RNSBox images, one external Buildroot flow for every board.
#
# The repository is the BR2_EXTERNAL tree: board files under board/,
# defconfigs under configs/, shared packages under package/. One pinned
# upstream Buildroot clone is shared by every board; each board adds its
# defconfig and its post-image script. CVITEK first-stage blobs (fip.bin)
# are inputs to the board's post-image, not a second build system.
#
#   ./build.sh [board]     (default: rpi-universal)
#   ./build.sh all         — every board sequentially
#
# Boards: rpi-universal pc-x86_64 orangepi-r1 orangepi-r1-plus-lts
#         milkv-duo-cv1800b-rv64 sg2000-duo-s-arm64 sg2000-duomodule01-rv64
#         sg2002-licheerv-nano-rv64 sg2002-duo256m-rv64
#         sg2000-duo-s-rv64
#
# Env overrides: UPSTREAM_URL, UPSTREAM_COMMIT, UPSTREAM_BASE, ODIR,
# BR2_DL_DIR. One image per board (one NCM gadget; no clients disc).
#
# RNS version policy: the shipped `rns` (Reticulum) is the LATEST release at
# build time — build.sh asks PyPI, re-pins package/python-rns and verifies
# the download. RNSBOX_RNS_VERSION forces a version; offline builds fall
# back to the pinned default.
set -e

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"

# ---- image version stamp (read by rnsbox-sysupdate for update decisions) ----
# Same formula as the CI release job's tag: r<UTC date>-<short sha>. On CI,
# GITHUB_SHA is set by Actions and the release tag is created from the same
# value, so the stamped image matches its release tag (same-UTC-day builds,
# the normal case). Local builds get dev-<date>; the updater treats an
# unknown/unstamped running version as manual-apply-only.
if [ -n "${GITHUB_SHA:-}" ]; then
	export RNSBOX_BUILD_VER="r$(date -u +%Y.%m.%d)-${GITHUB_SHA:0:7}"
else
	export RNSBOX_BUILD_VER="dev-$(date -u +%Y.%m.%d)"
fi
export RNSBOX_BUILD_VER
# shown on the dashboard (System card) with the version: when and from what
RNSBOX_BUILD_DATE="$(date -u +%Y-%m-%d\ %H:%M\ UTC)"
RNSBOX_BUILD_COMMIT="$(git -C "$HERE" rev-parse --short HEAD 2>/dev/null || echo unknown)"
[ -z "$(git -C "$HERE" status --porcelain 2>/dev/null)" ] || RNSBOX_BUILD_COMMIT="$RNSBOX_BUILD_COMMIT-dirty"
export RNSBOX_BUILD_DATE RNSBOX_BUILD_COMMIT

BOARD=""
for a in "$@"; do
    BOARD="$a"
done
BOARD="${BOARD:-rpi-universal}"

BOARDS="rpi-universal pc-x86_64 orangepi-r1 orangepi-r1-plus-lts milkv-duo-cv1800b-rv64 sg2002-licheerv-nano-arm64 sg2000-duomodule01-arm64 sg2000-duo-s-arm64 sg2000-duomodule01-rv64 sg2002-licheerv-nano-rv64 sg2002-duo256m-rv64 sg2000-duo-s-rv64"

if [ "$BOARD" = all ]; then
    for b in $BOARDS; do
        "$0" "$b" || exit 1
    done
    exit 0
fi

case " $BOARDS " in
    *" $BOARD "*) ;;
    *) echo "unknown board '$BOARD' — expected one of: all $BOARDS" >&2; exit 1 ;;
esac

# Every remaining board is the same external flow: a defconfig + a board
# post-image script. No vendor BSP, no packer, no per-board shell pipeline.
case "$BOARD" in
    rpi-universal)             DEFCONFIG=rnsbox_rpi_universal_defconfig ;;
    pc-x86_64)                 DEFCONFIG=rnsbox_pc_x86_64_defconfig ;;
    orangepi-r1)               DEFCONFIG=rnsbox_orangepi_r1_defconfig ;;
    orangepi-r1-plus-lts)      DEFCONFIG=rnsbox_orangepi_r1_plus_lts_defconfig ;;
    milkv-duo-cv1800b-rv64)    DEFCONFIG=rnsbox_milkv_duo_cv1800b_defconfig ;;
    sg2000-duo-s-arm64)        DEFCONFIG=rnsbox_duo_s_arm64_defconfig ;;
    sg2002-licheerv-nano-arm64) DEFCONFIG=rnsbox_sg2002_licheerv_nano_arm64_defconfig ;;
    sg2000-duomodule01-arm64)  DEFCONFIG=rnsbox_sg2000_duomodule01_arm64_defconfig ;;
    sg2000-duomodule01-rv64)   DEFCONFIG=rnsbox_sg2000_duomodule01_defconfig ;;
    sg2002-licheerv-nano-rv64) DEFCONFIG=rnsbox_licheerv_nano_defconfig ;;
    sg2002-duo256m-rv64)       DEFCONFIG=rnsbox_duo256m_defconfig ;;
    sg2000-duo-s-rv64)         DEFCONFIG=rnsbox_duo_s_defconfig ;;
esac
BUILD_STYLE=external
UPSTREAM_URL="${UPSTREAM_URL:-https://github.com/buildroot/buildroot.git}"
UPSTREAM_COMMIT="${UPSTREAM_COMMIT:-679b9ead7620bbf193620d1ebf56f53c1764d37a}"  # 2026.02.3
export RNSBOX_BOARD="$BOARD"

# ---- rns latest-tracking ----------------------------------------------------
# <tree-root> is the external tree; it keeps python-rns at
# package/python-rns. [dl-dir] overrides the cache guess.
rnsbox_track_latest_rns() {
    local pkgdir=""
    for cand in "$1/package/python-rns" "$1/buildroot/package/python-rns"; do
        [ -f "$cand/python-rns.mk" ] && pkgdir="$cand" && break
    done
    if [ -z "$pkgdir" ]; then
        echo ">> python-rns package not present, skipping latest-rns tracking"
        return 0
    fi
    local mk="$pkgdir/python-rns.mk"
    local hashf="$pkgdir/python-rns.hash"
    local dl="${2:-$(cd "$pkgdir/../.." && pwd)/dl}"
    local want="${RNSBOX_RNS_VERSION:-}"
    if [ -z "$want" ]; then
        want="$(curl -fsSL --max-time 30 https://pypi.org/pypi/rns/json 2>/dev/null | jq -r '.info.version')" || want=""
    fi
    if [ -z "$want" ] || [ "$want" = "null" ]; then
        echo ">> PyPI unreachable and RNSBOX_RNS_VERSION unset — keeping the pinned $(sed -n 's/^PYTHON_RNS_VERSION ?*= //p' "$mk")"
        return 0
    fi

    local base sha url
    base="$(curl -fsSL --max-time 30 "https://pypi.org/pypi/rns/$want/json")" || base=""
    sha="$(printf '%s' "$base" | jq -r '.urls[] | select(.packagetype=="sdist") | .digests.sha256' | head -1)"
    url="$(printf '%s' "$base" | jq -r '.urls[] | select(.packagetype=="sdist") | .url' | head -1)"
    if [ -z "$sha" ] || [ "$sha" = "null" ] || [ -z "$url" ] || [ "$url" = "null" ]; then
        echo ">> could not fetch the rns $want sdist digest — keeping the pinned version" >&2
        return 0
    fi

    local site="${url%/*}"
    sed -i "s/^PYTHON_RNS_VERSION ?*= .*/PYTHON_RNS_VERSION ?= $want/" "$mk"
    # The sdist lives under a per-file directory on pythonhosted, so the
    # pinned SITE must move with the version -- otherwise a build with an
    # empty dl/ cache asks the old directory for the new file and 404s.
    sed -i "s#^PYTHON_RNS_SITE = .*#PYTHON_RNS_SITE = $site#" "$mk"
    { echo "# fetched from PyPI by build.sh at $(date -u +%Y-%m-%dT%H:%M:%SZ)"; \
      echo "sha256  $sha  rns-$want.tar.gz"; } > "$hashf"

    if [ ! -s "$dl/python-rns/rns-$want.tar.gz" ]; then
        mkdir -p "$dl/python-rns"
        local tmp="$dl/python-rns/.rns-$want.download"
        if curl -fsSL --retry 3 --max-time 300 -o "$tmp" "$url" \
           && [ "$(sha256sum "$tmp" | cut -d' ' -f1)" = "$sha" ]; then
            mv "$tmp" "$dl/python-rns/rns-$want.tar.gz"
        else
            rm -f "$tmp"
            echo ">> WARNING: could not pre-seed rns $want into the dl cache; the pinned-URL fallback may fail" >&2
        fi
    fi
    echo ">> rns (Reticulum) version: $want (latest from PyPI, sha256-verified)"
}

# Bundle the latest STABLE RNode HaLow firmware in the image, so the flasher
# tab can install/repair a modem with no network. GitHub's /releases/latest
# excludes prereleases by definition. A failed fetch keeps the pinned file
# committed in package/rnsbox-portal/src/firmware/ (same offline-first rule as
# the rns fallback above).
rnsbox_track_latest_halow() {
    local tree="$1" dir api tag asset url want_tag cur_tag tmp sum
    local fw="halow-fw.tar" ver="VERSION"
    dir="$tree/package/rnsbox-portal/src/firmware"
    [ -d "$tree/package/rnsbox-portal" ] || return 0
    mkdir -p "$dir"

    cur_tag=$(sed -n 's/^tag=//p' "$dir/$ver" 2>/dev/null | tail -1)
    api=$(curl -fsSL --max-time 30 \
        https://api.github.com/repos/I-AM-ENGINEER/RNode_Halow_Firmware/releases/latest \
        2>/dev/null) || api=""
    if [ -z "$api" ]; then
        echo ">> GitHub unreachable — keeping the bundled HaLow firmware ${cur_tag:-unknown}"
        return 0
    fi
    tag=$(printf '%s' "$api" | jq -r '.tag_name // empty')
    asset=$(printf '%s' "$api" | jq -r '[.assets[] | select(.name|test("\\.(tar|bin)$"))][0].name // empty')
    url=$(printf '%s' "$api" | jq -r '[.assets[] | select(.name|test("\\.(tar|bin)$"))][0].browser_download_url // empty')
    if [ -z "$tag" ] || [ -z "$url" ]; then
        echo ">> HaLow release has no firmware asset — keeping ${cur_tag:-none}"
        return 0
    fi
    if [ "$tag" = "$cur_tag" ] && [ -s "$dir/$fw" ]; then
        echo ">> RNode HaLow firmware: $tag (bundled)"
        return 0
    fi

    echo ">> fetching RNode HaLow firmware $tag ($asset)"
    tmp="$dir/.halow-fw.download"
    rm -f "$tmp"
    if ! curl -fsSL --retry 3 --max-time 300 -o "$tmp" "$url"; then
        rm -f "$tmp"
        echo ">> WARNING: could not download $tag — keeping the bundled ${cur_tag:-file}" >&2
        return 0
    fi
    sum=$(sha256sum "$tmp" | cut -d' ' -f1)
    mv -f "$tmp" "$dir/$fw"
    printf 'tag=%s\nasset=%s\nsha256=%s\n' "$tag" "$asset" "$sum" > "$dir/$ver"
    echo ">> RNode HaLow firmware: $tag bundled (sha256 $sum)"
}

rnsbox_build_external() {
    export PATH=$(printf '%s' "$PATH" | tr ':' '
' | grep -v '^/mnt/[a-z]/' | paste -sd:)
    export PATH=/usr/sbin:/sbin:$PATH
    echo ">> configuring ($DEFCONFIG) + building (first run compiles everything; be patient)"
    make -C "$UPSTREAM" O="$ODIR" BR2_EXTERNAL="$EXT" "$DEFCONFIG"
    rnsbox_pin_dl
    # After the defconfig: the guards read the board's current configuration.
    rnsbox_drop_stale_kernel_config
    rnsbox_drop_stale_kernel_tree
    make -C "$UPSTREAM" O="$ODIR" BR2_EXTERNAL="$EXT"
}

# ---- external flow (every board) ---------------------------------------------------
if [ "${BUILD_STYLE:-external}" = external ]; then
    # configs/rnsbox_*_defconfig are generated from configs/base.config +
    # configs/boards/*.config. A stale copy silently builds the wrong
    # userspace, so fail before the expensive clone/build.
    "$HERE/scripts/gen-defconfigs.sh" --check
    # Same fail-early idea for the overlays: a byte-identical file copied
    # into two board overlays (instead of board/common/rootfs-overlay)
    # starts drifting the moment one copy is edited.
    "$HERE/scripts/check-overlap.sh"
    # And a board's overlay may run a tool its defconfig never builds
    # (S35wifi starts dhcpcd; three images shipped without the package).
    "$HERE/scripts/check-overlay-config.sh"

    SHORT=$(echo "$UPSTREAM_COMMIT" | cut -c1-8)
    UPSTREAM_BASE="${UPSTREAM_BASE:-$HOME/rnsbox-work/upstream}"
    UPSTREAM="$UPSTREAM_BASE/buildroot-$SHORT"
    mkdir -p "$UPSTREAM_BASE"

    # wget shim: buildroot's dl-wrapper passes no read-timeout and the
    # BR2_WGET default only retries 3 times, so a stalled mirror hangs
    # forever and one flaky mirror can fail a cold build. Flags come AFTER
    # "$@" on purpose — wget is last-wins, so these override the dl-wrapper
    # defaults instead of being overridden by them. An HTTP error is final
    # to wget unless it is listed: raw.githubusercontent.com answered
    # "503 Backend.max_conn reached" to the second Broadcom Bluetooth blob
    # on 2026-12-26, --tries never came into play, and the Raspberry Pi job
    # lost both its attempts to it.
    mkdir -p "$UPSTREAM_BASE/bin"
    printf '#!/bin/bash\nexec /usr/bin/wget "$@" --tries=5 --timeout=60 --read-timeout=30 --continue --retry-on-http-error=502,503,504 --waitretry=5\n' > "$UPSTREAM_BASE/bin/wget"
    chmod +x "$UPSTREAM_BASE/bin/wget"
    export PATH="$UPSTREAM_BASE/bin:$PATH"

    if [ ! -d "$UPSTREAM/.git" ]; then
        echo ">> cloning upstream base (shared by every external board): $UPSTREAM_URL @ $UPSTREAM_COMMIT"
        git clone "$UPSTREAM_URL" "$UPSTREAM"
        git -C "$UPSTREAM" checkout --detach "$UPSTREAM_COMMIT"
    else
        git -C "$UPSTREAM" checkout -q --detach "$UPSTREAM_COMMIT"
    fi
    [ -z "$(git -C "$UPSTREAM" status --porcelain)" ] || {
        echo ">> $UPSTREAM is dirty — refusing to build from a modified upstream" >&2; exit 1; }

    # The external tree must live on a fast filesystem: when the repo is
    # checked out under /mnt (WSL/drvfs), rsync it into the WSL fs.
    EXT="$HERE"
    case "$HERE" in
        /mnt/*)
            EXT="$UPSTREAM_BASE/rnsbox-ext"
            echo ">> syncing repo -> $EXT (drvfs is too slow for buildroot)"
            rsync -a --delete --exclude .git --exclude dl --exclude out "$HERE/" "$EXT/"
            # DrvFs reports every file as 0644, so rsync -a cannot carry the
            # executable bit recorded in the git index. Re-apply it for the
            # scripts that must stay runnable (init.d, helpers) — otherwise
            # the image ships a non-executable rcS and boots without services.
            ( cd "$HERE" && git ls-files -s ) | while read -r mode _ _ path; do
                [ "$mode" = 100755 ] || continue
                if [ -f "$EXT/$path" ]; then chmod 0755 "$EXT/$path"; fi
            done
            ;;
    esac

    DL="${BR2_DL_DIR:-$UPSTREAM_BASE/dl}"
    ODIR="${ODIR:-$UPSTREAM_BASE/out/$BOARD}"
    export BR2_DL_DIR="$DL"
    mkdir -p "$DL" "$ODIR"

    # Shared packages are SITE_METHOD=local: buildroot rsyncs them into
    # output/build/<pkg>-<ver> ONCE at extract time and never again, so an
    # incremental external build happily recompiles a STALE copy (this is
    # how a "fresh" RPi/EVB image shipped a week-old portal). Drop the
    # extracted copies and their stamps; the next make re-extracts them
    # from $EXT. aic8800 is the
    # out-of-tree WiFi driver source shipped in board/sg2000/.
    # hostapd: board/common/buildroot-patches/hostapd patches the nl80211
    # driver (monitor-less AP mgmt frames), which is only applied at extract.
    for p in rnsbox-update rnsbox-portal python-rns python-lxmf python-nomadnet python-ble-reticulum rnsbox-python-bluezero aic8800 hostapd wpa_supplicant; do
        rm -rf "$ODIR"/build/"$p"-* 2>/dev/null || :
    done

    # The env var only feeds the kconfig DEFAULT for BR2_DL_DIR — 2026.02
    # keeps "$(TOPDIR)/dl" in .config, silently pulling downloads into the
    # pristine upstream clone. Pin the shared cache into .config explicitly.
    rnsbox_pin_dl() {
        sed -i -e 's|^BR2_DL_DIR=.*|BR2_DL_DIR="'"$DL"'"|' "$ODIR/.config"
        grep -q '^BR2_DL_DIR=' "$ODIR/.config" || echo "BR2_DL_DIR=\"$DL\"" >> "$ODIR/.config"
        # Out-of-tree package patches (hostapd) live in board/common. Buildroot
        # only reads this list from .config, and the defconfig we just imported
        # does not know about the external tree's absolute path.
        local pdir="$EXT/board/common/buildroot-patches"
        if [ -d "$pdir" ]; then
            sed -i -e 's|^BR2_GLOBAL_PATCH_DIR=.*|BR2_GLOBAL_PATCH_DIR="'"$pdir"'"|' "$ODIR/.config"
            grep -q '^BR2_GLOBAL_PATCH_DIR=' "$ODIR/.config" || echo "BR2_GLOBAL_PATCH_DIR=\"$pdir\"" >> "$ODIR/.config"
        fi
        # Python picks its stdlib options at configure time and Buildroot does
        # not rebuild a package when the kconfig changes. A tree configured
        # before PYEXPAT was enabled ships without pyexpat/xml, and the BLE
        # stack (dbus/bluezero import xml.etree) then refuses to start. Drop
        # the stale tree so the option takes effect.
        if grep -q '^BR2_PACKAGE_PYTHON3_PYEXPAT=y' "$ODIR/.config"; then
            _py_xml=
            for _x in "$ODIR"/target/usr/lib/python3.*/xml; do
                [ -d "$_x" ] && { _py_xml=$_x; break; }
            done
            if [ -z "$_py_xml" ] && ls -d "$ODIR"/build/python3-3.* >/dev/null 2>&1; then
                echo ">> python3 was built without PYEXPAT (no xml/ in the target) - rebuilding it"
                rm -rf "$ODIR"/build/python3-3.*
            fi
        fi
        # The same for every package whose optional parts the config turns
        # on: e2fsprogs built before RESIZE2FS=y ships without resize2fs,
        # and S02resizefs then cannot grow the rootfs - it stayed at the
        # image's size on a 58 GB card (Duo Module 01 EVB, rv64 2026-12-01,
        # arm64 2026-12-03). A package whose promised file is missing is
        # built again; a tree that has not built it yet builds it right.
        rnsbox_promise() {    # <config symbol> <package> <file under target/ (glob ok)>
            grep -q "^$1=y" "$ODIR/.config" || return 0
            ls -d "$ODIR"/target/$3 >/dev/null 2>&1 && return 0
            ls -d "$ODIR"/build/"$2"-* >/dev/null 2>&1 || return 0
            echo ">> $2 was built without $3 ($1) - rebuilding it"
            rm -rf "$ODIR"/build/"$2-"*
        }
        rnsbox_promise BR2_PACKAGE_E2FSPROGS e2fsprogs sbin/e2fsck
        rnsbox_promise BR2_PACKAGE_E2FSPROGS_RESIZE2FS e2fsprogs sbin/resize2fs
        rnsbox_promise BR2_PACKAGE_DHCPCD dhcpcd sbin/dhcpcd
        rnsbox_promise BR2_PACKAGE_XZ xz usr/bin/xz
        # rns 1.6 keeps its tables in SQLite when the module is there and
        # silently uses the old files when it is not, so a warm python3 tree
        # from before this option would fall back without a word.
        rnsbox_promise BR2_PACKAGE_PYTHON3_SQLITE python3 'usr/lib/python3.*/lib-dynload/_sqlite3*.so'
        make -C "$UPSTREAM" O="$ODIR" BR2_EXTERNAL="$EXT" olddefconfig
    }

    rnsbox_track_latest_rns "$EXT" "$DL"
    rnsbox_track_latest_halow "$EXT"

    # Buildroot writes BR2_LINUX_KERNEL_CUSTOM_CONFIG_FILE into build/linux-*/
    # only when it configures the tree, so a hand-edited .config survives every
    # later build. That is how the Module 01 EVB once shipped a kernel with the
    # C906 errata/vector/extensions switched off: u-boot printed "Starting
    # kernel ..." and the board went silent. When the tree disagrees with the
    # board config on a user-selectable option, throw the tree away so the
    # board config wins again.
    rnsbox_drop_stale_kernel_config() {
        local kdir cfg opt want have stale kcfg
        kdir=$(ls -d "$ODIR"/build/linux-* 2>/dev/null | head -n1)
        [ -n "$kdir" ] && [ -f "$kdir/.config" ] || return 0
        kcfg=$(sed -n 's/^BR2_LINUX_KERNEL_CUSTOM_CONFIG_FILE="\(.*\)"/\1/p' "$ODIR/.config" | head -n1)
        kcfg=${kcfg//'$(BR2_EXTERNAL_RNSBOX_PATH)'/$EXT}
        [ -n "$kcfg" ] && [ -f "$kcfg" ] || return 0
        stale=""
        for opt in CONFIG_RISCV_ISA_V CONFIG_ERRATA_THEAD CONFIG_RISCV_DMA_NONCOHERENT \
                   CONFIG_RISCV_ISA_ZBC CONFIG_RISCV_NONSTANDARD_CACHE_OPS CONFIG_DEVMEM; do
            want=$(grep -E "^${opt}(=| is not set)" "$kcfg" | head -n1)
            [ -n "$want" ] || continue
            have=$(grep -E "^${opt}=" "$kdir/.config" | head -n1)
            [ -n "$have" ] || have="# ${opt} is not set"
            [ "$want" = "$have" ] || stale="$stale $opt"
        done
        if [ -n "$stale" ]; then
            echo ">> kernel .config disagrees with $(basename "$kcfg") on$stale" >&2
            echo ">> discarding $kdir so the board config is applied again" >&2
            rm -rf "$kdir"
        fi
    }

    # The same trap one step earlier: Buildroot applies the kernel patches
    # once, when it extracts the tree, and never looks at them again - a
    # warm tree builds yesterday's device tree with today's kernel config.
    # Remember the patch set of the last build; when it differs, or is not
    # known because the tree predates this check, the kernel tree goes.
    # Only patch files of the tree are followed; a patch given as a URL is
    # tracked by its address alone.
    rnsbox_drop_stale_kernel_tree() {
        local dirs d sum old tracked=no
        [ -n "$(ls -d "$ODIR"/build/linux-* 2>/dev/null)" ] || return 0
        dirs=$(sed -n 's/^BR2_LINUX_KERNEL_PATCH="\(.*\)"$/\1/p' "$ODIR/.config" | head -n1)
        dirs=${dirs//'$(BR2_EXTERNAL_RNSBOX_PATH)'/$EXT}
        for d in $dirs; do
            if [ -d "$d" ]; then tracked=yes; break; fi
        done
        sum=$({ echo "$dirs"; for d in $dirs; do
                    if [ -d "$d" ]; then
                        ls "$d"/*.patch 2>/dev/null | LC_ALL=C sort | xargs -r sha256sum
                    fi
                done; } | sha256sum | cut -d' ' -f1)
        # No record yet (a tree that never met this check) is the case
        # below, not an error that may stop the build under set -e.
        old=$(cat "$ODIR/.br-kernel-patches" 2>/dev/null || true)
        if [ -z "$old" ] && [ "$tracked" = yes ]; then
            echo ">> no record of the kernel patches this tree was built with - rebuilding the kernel once" >&2
            rm -rf "$ODIR"/build/linux-*
        elif [ -n "$old" ] && [ "$old" != "$sum" ]; then
            echo ">> the kernel patch set changed since the last build - discarding the kernel tree" >&2
            rm -rf "$ODIR"/build/linux-*
        fi
        echo "$sum" > "$ODIR/.br-kernel-patches"
    }

    rnsbox_build_external

    # The portal is built from the tree and installed into target/ in one
    # make, and once in a while the image carries the binary of the PREVIOUS
    # build while build/ holds the new one (seen twice locally: a fix was in
    # the sources, not in the image). Stripping changes the bytes but not the
    # strings (bar the compiler's .comment), so compare those; on a mismatch
    # put the fresh binary in and make the image again.
    rnsbox_portal_strings() { strings "$1" | sed '/^\.comment$/d;/^GCC: /d'; }
    rnsbox_fresh_portal() {
        local built
        built=$(ls -d "$ODIR"/build/rnsbox-portal-*/rnsbox-portal 2>/dev/null | head -n1)
        [ -n "$built" ] && [ -f "$ODIR/target/usr/sbin/rnsbox-portal" ] || return 0
        if ! cmp -s <(rnsbox_portal_strings "$built") <(rnsbox_portal_strings "$ODIR/target/usr/sbin/rnsbox-portal"); then
            echo ">> the portal in target/ is not the one just built - installing it and making the image again" >&2
            rm -f "$ODIR/target/usr/sbin/rnsbox-portal" "$ODIR/target/www/cgi-bin/portal"
            install -m 0755 "$built" "$ODIR/target/usr/sbin/rnsbox-portal"
            ln -f "$ODIR/target/usr/sbin/rnsbox-portal" "$ODIR/target/www/cgi-bin/portal"
            make -C "$UPSTREAM" O="$ODIR" BR2_EXTERNAL="$EXT" || return 1
        fi
    }
    rnsbox_fresh_portal

    echo ">> done — image(s) under $ODIR/images/"
    ls -lh "$ODIR/images/rnsbox-$BOARD.img" 2>/dev/null || true
    exit 0
fi

