# LicheeRV Nano B (SG2002) — Linux 7.3

Target for the Sipeed LicheeRV Nano B / E / WE (SG2002, C906).  The
v7.3.6 tree already carries the board DTS
`arch/riscv/boot/dts/sophgo/sg2002-licheerv-nano-b.dts`; this board dir
adds the RNSBox build glue and the one missing hardware enablement.

## Ethernet (and what TMI7003C really is)

The E/WE edition has a 100M RJ45 jack wired to the **SG2002 internal
EPHY**: the SoC's `EPHY_TX_P/N` and `EPHY_RX_P/N` pairs go through AC
coupling capacitors straight to the magjack.  There is no external
MAC/PHY on the board.

The `TMI7003C` (U4) on the schematic is the **3-channel DCDC + LDO
power regulator**, section "3CH DCDC + LDO": pins VIN1/2/3, SW1/2/3,
FB1/2, outputs VDD3V3_SYS / VDD1V35_DRAM / VDD0V9_CPU.  Its EN1/2/3
straps are tied to VSYS and it has no I2C/GPIO control interface, so it
needs no Linux driver.  It is not an Ethernet device.

What *was* missing in the kernel was in the DTS: `gmac0` and the MDIO mux
were left disabled.  `linux-patches/0001-*` enables both, exactly as the
Milk-V Duo S DTS does for the same internal EPHY on SG2000:

    &gmac0 { status = "okay"; };
    &mdio  { status = "okay"; };

`../sophgo/linux-rv64.config` already contains the needed driver stack:
`CONFIG_STMMAC_ETH`, `CONFIG_DWMAC_GENERIC`, `CONFIG_DWMAC_SOPHGO`,
`CONFIG_PHYLIB`, `CONFIG_MDIO_BUS_MUX_MMIOREG`.

The same EPHY path was verified live on the Duo Module 01 EVB under 7.3:

    stmmaceth 4070000.ethernet eth0: PHY [mdio_mux-0.0:01] driver [Generic PHY]
    stmmaceth 4070000.ethernet eth0: Link is Up - 100Mbps/Full

## Files

    linux-patches/0001-...   Ethernet, SDIO Wi-Fi, USB gadget, user LED/button, saradc
    linux-patches/0002-...   UART1 enabled (the SLIP modem port)
    linux-patches/0003-...   header buses for the Pins tab: UART2/UART3, I2C0/1/3, SPI2
    linux-patches/0004-...   SD card: PIO and 25 MHz, the settings proven on the EVB
    ../sophgo/linux-rv64.config Linux 7.3.6 kernel config, shared by the rv64 family
    boot.its                 FIT: Image.gz + sg2002-licheerv-nano-b.dtb
    uEnv.txt                 u-boot env override: loglevel=7 while in bring-up
    genimage.cfg             p1 FAT (fip.bin + boot.sd + gadget flags) + p2 ext4
    post-image.sh            FIT, flags, fip check, genimage
    fip.bin / .sha256        bootloader blob, provenance below
    rootfs-overlay/          Wi-Fi bring-up script, SLIP defaults

The shared `board/common/linux-patches/` directory (prepended to
`BR2_LINUX_KERNEL_PATCH`) adds the CV18xx watchdog and thermal sensor
nodes plus the SDHCI card-clock fix for every CV1800B/SG2000/SG2002
board in this tree.  It also carries the SoC-level fixes proven on the
Duo Module 01 EVB: the T-Head C9xx PTE memory types (without them the
C906 hangs silently right after `start_kernel`), the dwc2 PHY mode
hand-off the USB gadget needs, and the bypass-mux reparent fix that
`assigned-clock-parents` relies on.  The same directory switches
`clk_cam0_200`, the parent of every `clk_uart0..4`, from the 25 MHz
crystal to disppll, which is what lets the UARTs run 2 Mbaud.  The
OpenSBI region needs no DT node: the firmware reserves it itself
(`mmode_resv0@80000000`), an extra node only draws an OVERLAP warning.

The SD card runs in PIO at 25 MHz (`linux-patches/0004-*`), as on the
EVB: no board of this family has proven SD DMA or the 50 MHz
high-speed re-init with this kernel and vendor u-boot yet.

## User I/O, sensors and watchdog

The board DTS exposes the on-board blue user LED (`GPIOA14`,
`/sys/class/leds/licheerv-nano:blue:user`), the user button (`GPIOA30`,
active low, `KEY_DISPLAYTOGGLE`) and `saradc`.  The kernel config enables
`NEW_LEDS`/`LEDS_GPIO` and `INPUT_EVDEV`/`KEYBOARD_GPIO` for them.

The common SoC patch adds `snps,dw-wdt` at `0x3010000`
(`/dev/watchdog0` with `CONFIG_DW_WATCHDOG`) and the TEMPSEN sensor at
`0x30e0000` with a `soc-thermal` zone (passive 85 C, hot 95 C, critical
110 C).  The sensor needs the companion `CV1800_THERMAL` driver patch.
On this board `GPIOA15` is the bit-banged I2C bus, so it is deliberately
not used for the speaker enable or Wi-Fi power.

## Header pins: the Pins tab

The portal's **Pins tab** routes the header. Each role - the HaLow SLIP
link, an RNode over UART, a LoRa chip over SPI, an I2C bus, a spare serial
port - takes one of the routes of the board's pin map
(`package/rnsbox-portal/src/pinout/licheerv-nano.json`); the tab shows the
wiring and the parameters of every interface and resolves conflicts (one
pad wanted by two roles, or by the Wi-Fi SDIO bus) before anything is
applied. The assignment lives in `/etc/rnsbox/pins.conf`, and
`/etc/init.d/S30pinmux` (`rnsbox-portal pins-apply --boot`) programs the
pad-mux registers for it through `/dev/mem` before `S31slip` starts; the
portal applies a change the same way. `/run/rnsbox-pins.status` holds what
is in effect.

The board DTS enables every controller a route can reach, without pinctrl
states (`linux-patches/0003-*`): the pad mux belongs to the portal at run
time. Aliases fix the names: `/dev/ttyS1`, `/dev/ttyS2`, `/dev/ttyS3`,
`/dev/i2c-0`, `/dev/i2c-1`, `/dev/i2c-3`, `/dev/spidev2.0`.

Pin names are Sipeed's (`GPIOA n`); the pad functions are those of the
vendor pin table that `pinmux` prints.  Every `clk_uart0..4` takes its
baud clock from `clk_cam0_200`, which the common clock patch switches to
disppll (1188 MHz): base_baud 74250000, so 2 Mbaud is divisor 37
(2.0068 Mbaud, 0.34 percent high) on all of them.

| pins | shipped default | mux | other uses of the same pads |
|---|---|---|---|
| GPIOA16 TX / GPIOA17 RX | UART0, console | 0 | PWM4/PWM5, UART1 (4) |
| GPIOA19 TX / GPIOA18 RX | UART1, the SLIP modem | 6 | JTAG, PWM7/PWM6, UART1 RTS/CTS (4) |
| GPIOA28 TX / GPIOA29 RX | free | - | UART2 (2), I2C0 (0), UART1 (1) |
| GPIOB3 | ADC channel 1 | 0 | GPIO B3 (3) |
| GPIOA22-25, GPIOA27 | GPIO | 3 | eMMC (no driver) |
| GPIOA26 | Wi-Fi power (`WL_REG_ON`) | - | fixed |
| P18-P23 (SD1) | Wi-Fi SDIO | 0 | UART3 (5), I2C1 (1), I2C3 (2), SPI2 (1) |

* **SLIP**: `/etc/rnsbox/slip.conf` ships `enabled=yes` on `/dev/ttyS1`
  at 2000000. Moving the HaLow role on the Pins tab moves the port with it.
* **Two UARTs without touching the Wi-Fi pads**: UART1 on GPIOA19/A18 and
  UART2 on GPIOA28/29 (function 2) - enough for the HaLow modem and an
  RNode at the same time. I2C0 shares GPIOA28/29 (function 0).
* **The SD1 pads** (P18-P23) are the Wi-Fi module's SDIO bus. Routing
  UART3, I2C1, I2C3 or SPI2 there turns Wi-Fi off until the route is
  released; both take effect at the next boot (`S35wifi` reads the status
  file before it loads the driver).
* **LoRa over SPI**: SPI2 is the only generic SPI master on the header,
  `/dev/spidev2.0` on P23 SCK / P22 MOSI / P21 MISO / P18 CS (header pins
  11 / 10 / 9 / 7), up to 10 MHz. Reticulum has no SPI radio interface: a
  bare SX127x/SX126x needs a KISS bridge or an MCU running RNode firmware.
* **"SPI1" (GPIOA22-25) is not an SPI master**: those pads belong to the
  SoC's flash controller (eMMC, SPI NOR or SPI NAND lines, functions 0-2),
  which has no mainline driver on SG2002 and could not do the byte
  transfers a radio needs anyway. Use them as GPIO. PWM is not available
  either: mainline has no CV18xx PWM node.
* **pinmux** (vendor tool, `package/cvi-pinmux`): `pinmux -l` lists every
  pad with the selected function, `pinmux -r JTAG_CPU_TMS` reads one,
  `pinmux -w <pad>/<function>` sets one. It works through `/dev/mem`, root
  only (`sudo pinmux`), and bypasses the Pins tab: the next boot or Apply
  programs the saved assignment again.
* **GPIO**: `gpioinfo`, `gpioset`, `gpioget` (libgpiod); port A is
  `gpiochip0`, port B `gpiochip1`.  The pinctrl driver does not mux on
  request, so select the pad's GPIO function first, e.g.
  `sudo pinmux -w EMMC_CLK/XGPIOA_22`.
* **ADC**: `iio:device0` (`sophgo-cv1800b-adc`); GPIOB3 is channel 1,
  `in_voltage1_raw`.


## Build

The target is a normal buildroot external-tree board:

    make O=out/licheerv-nano \
         BR2_EXTERNAL=$PWD rnsbox_licheerv_nano_defconfig
    make O=out/licheerv-nano

Output: `out/licheerv-nano/images/rnsbox-sg2002-licheerv-nano-rv64.img`.
(boot FAT at sector 1, ext4 rootfs at sector 32769, root=/dev/mmcblk0p2 is
baked into the vendor u-boot bootargs).

## fip.bin provenance

`fip.bin` (440832 bytes, sha256 in `fip.bin.sha256`) is the vendor
bootloader built from the Sipeed LicheeRV-Nano-Build tree
(`build/boards/sg200x/sg2002_licheervnano_sd`, u-boot 2021.10 + OpenSBI +
FSBL) by the same local SDK build that produced the working vendor
LicheeRV Nano image.  It is the only closed-board blob in this target;
the kernel, DTB and rootfs are built from source.

What its u-boot bakes in (read from the blob, `CONFIG_ENV_IS_NOWHERE`):

  - `bootcmd` first imports `uEnv.txt` from the boot FAT when present,
    then runs `fatload mmc 0 0x81800000 boot.sd; bootm
    0x81800000#config-sg2002_licheervnano_sd`;
  - bootargs: `root=/dev/mmcblk0p2 rootwait rw console=ttyS0,115200
    earlycon=sbi riscv.fwsz=0x80000 release loglevel=0`.  With
    `loglevel=0` a booting kernel prints nothing until `S02klog` raises
    the console level.

`uEnv.txt` (shipped in the boot FAT) overrides `othbootargs` with
`loglevel=7` so a boot can be followed from the first kernel line while
the board is in bring-up; `S02klog` lowers it again once userspace is
up.  Drop the file once first boots are confirmed.  Its trailing NUL is
u-boot's `env import` terminator - keep it.

## Wi-Fi / BT (B/WE variants)

The same AIC8800D80 as on the EVB sits on SDIO1 (`0x4320000`).  The DTS
now enables `sdhci1` with the real card clock (`CLK_SD1`, 375 MHz parent,
25 MHz cap), the SD1 pin group (`PIN_SD1_*`, function 0 as the vendor
u-boot programs it), and an `mmc-pwrseq-simple` on **GPIOA26** - the pin
the vendor `cvi_board_init` drives as WL_REG_ON.  GPIOA15 is the
bit-banged I2C bus on this board, which is why the EVB bring-up cannot
be used unchanged.

The AIC BSP takes two board knobs: `wlregon_pin=26` and
`sd1_pads_config=0` (the DT pinctrl owns the SD1 pads).  Firmware, the
LPO/RTC fix, the chip_reset sequence and the SDIO function-2 BT path are
shared with the EVB; `rootfs-overlay/root/wifi.sh` and `S99wifi7310`
carry the LicheeRV values.

## Still to do

* The Pins tab has not been exercised on hardware: the first boot of a
  Nano on 2026-11-26 confirmed the kernel (the shared PTE memory-type
  patch fixed the silent hang after `Starting kernel`), console, SD,
  Wi-Fi, USB LAN and the ADC, but no modem has been on UART1 at 2 Mbaud
  yet, and the pad-mux writes, UART2/UART3, the I2C buses and SPI2 (with
  its Wi-Fi trade-off) have not run on a board.
* The LAN AutoInterface does not peer over the USB-C link on a Windows
  host: that host's IPv6 frames never reach `usb0` (its IPv4 frames do)
  while IPv6 on `br-lan` itself is fine.  The box's TCP interface,
  `10.42.0.1:4242`, works on that link.
