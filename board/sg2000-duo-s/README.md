# Milk-V Duo S (SG2000) — Linux 7.3

Linux v7.3.6 already supports the Duo S: internal EPHY Ethernet,
eMMC (`&emmc`), SD, the AIC8800D80 on SDIO1 with a GPIOA15 pwrseq, and
USB.  This target adds the USB gadget role (CDC-NCM portal) through
`linux-patches/0001-*`.

The shared `board/common/linux-patches/` directory adds the CV18xx
watchdog and thermal sensor to the SoC dtsi and corrects the SDHCI
"core" clock to the real card clock (CLK_SD0/SD1/EMMC), so microSD and
SDIO run at the requested rate instead of one third of it.

Boot chain: vendor `fip.bin` (built from the Sipeed LicheeRV-Nano-Build
tree, board `sg2000_duo_sd`, sha256 in `fip.bin.sha256`), our FIT
(`Image.gz` + `sg2000-milkv-duo-s.dtb`), then the ext4 rootfs on p2.
The WiFi module is the same AIC8800D80 as on the EVB; use the shared
`board/sg2000/rootfs-overlay` bring-up (WL_REG_ON = GPIOA15).

## Header pins

The portal's **Pins tab** routes the J3 header (how it works: the
LicheeRV Nano README, `board/sg2002/README.md`). `linux-patches/0002-*`
enables UART1 and `linux-patches/0003-*` the other controllers the pin
map can reach (UART2/UART3, I2C1/2/3/4, SPI3), without pinctrl states -
`S30pinmux` programs the pad mux for the saved assignment. Pin map:
`package/rnsbox-portal/src/pinout/duo-s.json`, shared with the ARM64
build. UART1's RX pad does not reach the header (pin 26 carries TX
only), so the pin map routes UART1 to A19/A18. J4 is a 1.8 V connector.
None of this has run on a board yet.
