# Milk-V Duo 256M (SG2002) — Linux 7.3

Linux v7.3.6 carries `sg2002-milkv-duo256m.dts` (SD + USB).  This
board has no WiFi and no Ethernet jack; the image is the headless router
with the SD rootfs and the USB CDC-NCM gadget.  `linux-patches/0001-*`
switches the DWC2 controller to peripheral mode and enables saradc; the
upstream user LED (`porte 2`, heartbeat) is activated by the kernel
config.

The shared `board/common/linux-patches/` directory adds the CV18xx
watchdog and thermal sensor and fixes the SDHCI card-clock order.

Boot chain: vendor `fip.bin` (Sipeed LicheeRV-Nano-Build, board
`sg2002_duo_sd`, sha256 pinned), our FIT with the DTB, ext4
rootfs on p2.

## Header pins

The portal's **Pins tab** routes the 40-pin header (how it works: the
LicheeRV Nano README, `board/sg2002/README.md`). `linux-patches/0002-*`
enables UART1 and `linux-patches/0003-*` the other controllers the pin
map can reach (UART2/UART3, I2C0/1/2/3, SPI2), all without pinctrl
states - `S30pinmux` programs the pad mux for the saved assignment.
Pin map: `package/rnsbox-portal/src/pinout/duo256m.json`. The board has
no on-board radio, so nothing on the header is shared with Wi-Fi; SPI2
(`/dev/spidev2.0`) sits on pins 9-12. None of this has run on a board yet.
