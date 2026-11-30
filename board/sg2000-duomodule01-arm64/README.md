# Milk-V Duo Module 01 EVB (SG2000) — ARM64 (Cortex-A53), Linux 7.3

Second-build variant of `board/sg2000/` for the same hardware, used to
compare RISC-V and ARM64 performance on one board. The rv64 image boots the
C906; this one boots the Cortex-A53 with the identical userspace.

Boot chain: the vendor ARM64 `fip.bin` from the SG2000 vendor BSP (Sipeed
LicheeRV-Nano-Build tree, board `sg2000_duo01evb_arm64_sd` — the Duo Module
01 EVB; sha256 in `fip.bin.sha256`). The blob is the same one the Duo S
ARM64 variant ships; `fsbl`/u-boot are identical across the two EVBs here,
only our FIT differs (`sg2000-milkv-duo-module-01-evb.dtb`). The FIT's u-boot config
name stays `config-sg2000_duo01evb_arm64_sd`: the vendor blob looks for its
board-dir name, not ours.

`linux.config` + `linux-sbc.fragment` are shared verbatim with
`board/sg2000-duo-s-arm64` (same SoC, same mainline 7.3 arm64 flow);
`linux-patches` are this board's own; the rv64-specific pieces stay in
`board/sg2000/`.

## Header pins

The portal's **Pins tab** routes the J3 header (how it works: the
LicheeRV Nano README, `board/sg2002/README.md`). `linux-patches/0001-*`
enables UART1 and `linux-patches/0003-*` the other controllers the pin
map can reach (UART2 keeps its pinctrl state, UART3, I2C1/2/3/4, SPI3).
Pin map: `package/rnsbox-portal/src/pinout/duomodule01-evb.json`, shared
with the rv64 build; same J3 header as the Milk-V Duo S. The kernel
fragment turns `STRICT_DEVMEM` off so `/dev/mem` reaches the pad-mux
registers `S30pinmux` writes. None of this has run on a board yet.
