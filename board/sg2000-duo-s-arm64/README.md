# Milk-V Duo S (SG2000) — Linux 7.3

Linux v7.3.6 already supports the Duo S on both cores: internal EPHY Ethernet,
eMMC (`&emmc`), SD, the AIC8800D80 on SDIO1 with a GPIOA15 pwrseq, and
USB.  This target adds only the USB gadget role (CDC-NCM portal) through
`linux-patches/0001-*`.

Boot chain: the vendor ARM64 `fip.bin` (built from the Sipeed LicheeRV-Nano-Build
tree, board `sg2000_duo01evb_arm64_sd`, sha256 in `fip.bin.sha256`), our FIT
(arm64 `Image` + `sg2000-milkv-duo-s.dtb`), then the ext4 rootfs on p2.
The WiFi module is the same AIC8800D80 as on the EVB; use the shared
`board/sg2000/rootfs-overlay` bring-up (WL_REG_ON = GPIOA15).

## Header pins

Same pin map and the same mechanism as the rv64 build
(`board/sg2000-duo-s/README.md`): `linux-patches/0002-*` enables UART1,
`linux-patches/0003-*` the other controllers of the pin map. The kernel
fragment turns `STRICT_DEVMEM` off so `/dev/mem` reaches the pad-mux
registers `S30pinmux` writes. None of this has run on a board yet.
