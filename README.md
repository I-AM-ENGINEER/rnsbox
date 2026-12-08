# RNSBox

**[English](README.md) · [Русский](README.ru.md)**

RNSBox turns a cheap, USB-powered single-board computer into a
[Reticulum](https://reticulum.network/) router and transport node with an
OpenWrt-style web admin interface. Flash an image, plug the board into your
computer's USB port, open `http://10.42.0.1/` — that is the whole setup.

One repository builds every supported board on a pinned upstream Buildroot and
mainline Linux. The router software is shared; only the board files differ.

![Dashboard](docs/screenshots/dashboard.png)

## Highlights

- **A real Reticulum transport node** out of the box: `rnsd` with a TCP server
  on port 4242, AutoInterface on the LAN, and two public testnet uplinks
  preconfigured.
- **No screen, no keyboard needed.** Over USB the board is a network card
  (CDC-NCM); the admin UI, a full shell and the NomadNet TUI run in the
  browser. A WiFi hotspot is up by default as a second way in.
- **Radios of every kind:** USB and UART RNodes (LoRa), WiFi HaLow modems over
  a 3-wire serial link, Bluetooth LE (both roles at once, plus RNode over
  BLE for a phone), USB LTE modems, plain Ethernet and WiFi.
- **The Pins tab:** the board's header, pin by pin, with route pickers for
  HaLow, RNode, LoRa, I2C and serial, conflict checks before anything is
  applied, and a schematic drawing of the board.
- **Updates without pulling the SD card.** Settings → System update takes the
  same `.img.xz` that is written to an SD card; the box checks it and installs
  it on the next boot, keeping your settings.
- **A router's plumbing:** WAN over Ethernet, WiFi or a USB modem, NAT, port
  forwarding, an nftables firewall generated from one source of truth, DNS and
  DHCP on the LAN.
- **Nothing phones home.** The node map is drawn from data bundled in the
  image; the manual is bundled too; time comes from NTP or from your browser.

| | |
|---|---|
| [Reticulum status](docs/screenshots/reticulum.png) | [The board's header, pin by pin](docs/screenshots/pins-pi.png) |
| *rnsd, every interface, live* | *the Pins tab on a Raspberry Pi* |
| [![Discovery map](docs/screenshots/discovery-map.png)](docs/screenshots/discovery-map.png) | [![LicheeRV Nano](docs/screenshots/pins-nano.png)](docs/screenshots/pins-nano.png) |
| *nodes heard over the mesh, offline map* | *the LicheeRV Nano, drawn for the Pins tab* |

## What's new in 1.0.0

- **Reticulum 1.6.2.** `rnsd` and the rest of the stack run on the current rns
  release. Its path and announce tables live in SQLite — the backend 1.6 made
  the default, about half the memory of the old files on a transport node —
  and storage written by an older image is migrated on the first start.
  `build.sh` re-pins every image to the latest PyPI release at build time; the
  two patches this tree carries (a configured TCP bitrate, `rnsh` keeping a
  command alive when its stdin ends) apply to 1.6.2 unchanged.
- **One device tree per board, not one per core.** The C906 and the A53
  description of a board now come from one file, reached from both kernel
  trees, so a node added for one core exists for the other. The 22 per-core
  device-tree patch files became 3. Two things fell out of it: the Ethernet
  port of the Duo Module 01 EVB works on the A53 side (MDIO multiplexer,
  internal PHY, 100 Mbps link), and the Duo S gets its status LED on arm64.
- **CPU frequency scaling on every SG200x image, both cores.** 100 to
  1000 MHz, powersave at boot, the conservative governor built in. The
  1500 MHz point of the vendor table — the one that leaves the A53 silent
  after `Starting kernel` — is not reachable.
- **12 boards, one release.** Every image in a release is built from the same
  commit, and the notes carry the SHA-256 of each one.

## Supported boards

| `./build.sh` key | Board | CPU | Kernel |
|---|---|---|---|
| `rpi-universal` | Raspberry Pi Zero 2 W, 3, 3A+, 3B+, 4B, 400, CM3/4, 5, 500, CM5 — **one image for all** | ARM64 (BCM27xx) | 6.12 |
| `sg2002-licheerv-nano-rv64` | Sipeed LicheeRV Nano / -e / -e W | RISC-V C906 | mainline |
| `sg2002-licheerv-nano-arm64` | LicheeRV Nano | ARM Cortex-A53 | mainline |
| `milkv-duo-cv1800b-rv64` | Milk-V Duo 64M | RISC-V C906 | mainline |
| `sg2002-duo256m-rv64` | Milk-V Duo 256M | RISC-V C906 | mainline |
| `sg2000-duomodule01-rv64` / `-arm64` | Milk-V Duo Module 01 (EVB) | C906 / A53 | mainline |
| `sg2000-duo-s-rv64` / `-arm64` | Milk-V Duo S | C906 / A53 | mainline |
| `orangepi-r1` | Orange Pi R1 (Allwinner H2+) | ARM Cortex-A7 | 6.6 |
| `orangepi-r1-plus-lts` | Orange Pi R1 Plus LTS (RK3328, dual gigabit) | ARM Cortex-A53 | 6.6 |
| `pc-x86_64` | any PC, VM or laptop | x86-64 | 6.12 |

The CVITEK boards (SG2000 / SG2002 / CV1800B) run a genuine kernel.org mainline
kernel with only device-tree and driver patches carried in this tree — no
vendor 5.10 BSP. Their one vendor artifact is the first-stage boot blob
(`fip.bin`). Board files for the **Heltec HT-HD01-V2** exist as well; it is not
yet part of the default build list.

Common base: [Buildroot](https://buildroot.org) 2026.02 LTS.

## Quick start

1. Download the image for your board from
   [Releases](https://github.com/I-AM-ENGINEER/rnsbox/releases) — every
   release lists SHA-256 checksums.
2. Write the `.img.xz` to a microSD card (balenaEtcher, `dd`, Rufus).
3. Boot the board. Join the hotspot `rnsbox-xxxxxx` (password `reticulum`) or
   plug its USB port into your computer and open **http://10.42.0.1/**.
4. Log in as `admin` / `admin` and change the password (Settings → Change
   admin password). The same password opens SSH.

The root filesystem grows to fill the card on first boot.

### Building it yourself

```bash
git clone https://github.com/I-AM-ENGINEER/rnsbox
cd rnsbox
./build.sh rpi-universal               # one board
./build.sh all                         # every board, one after another
```

The image lands in `~/rnsbox-work/upstream/out/<board>/images/`. A Linux host
set up for [Buildroot](https://buildroot.org/downloads/manual/manual.html#requirement)
is needed (WSL2 works). The first build compiles everything from source and
takes a long while; later builds are incremental.

## The web interface

One C++ program, `rnsbox-portal`, served by uhttpd at `http://10.42.0.1/`.

| Tab | What it does |
|---|---|
| **Dashboard** | System (board, RNSBox build, kernel, CPU, RAM, temperature), every interface with live traffic, rnsd state, the radios, 1 s refresh |
| **Network** | Uplink selection (auto, Ethernet, WiFi), DHCP or static addressing, port forwards, open ports, the generated firewall rules |
| **WiFi** | Station and hotspot at the same time, WPA2/WPA3, band, channel, width, country, scan, connected clients |
| **Reticulum** | Live `rnstatus` per interface, the config editor, rnsd restart and update, the HaLow modem and BLE cards |
| **Pins** | The header pin by pin: which pads carry the HaLow link, an RNode, LoRa over SPI, I2C or a serial port; a conflict is refused before anything changes |
| **Discovery** | The node map (offline, bundled Natural Earth data), heard nodes, and publishing your own coordinates |
| **HaLow flasher** | Finds factory HGIC modems, flashes their firmware from a release, a local file or the bundled copy, with a live log |
| **Console** | A real shell (zsh) in the browser |
| **NomadNet** | The full NomadNet TUI in the browser |
| **Manual** | The Reticulum manual, bundled and rendered locally |
| **Settings** | Password, hostname, SSH, USB port role, UART assignment, clock (browser, NTP, RTC), system update |

![Network](docs/screenshots/network.png)

### System update

[![System update](docs/screenshots/system-update.png)](docs/screenshots/system-update.png)

Settings → System update takes **the same image file** that is written to an
SD card (`rnsbox-<board>.img.xz` or `.img`). The box reads it straight from the
compressed stream — no partition copy, no loop device — checks the board id
and, if you paste one, the SHA-256, and stages it. "Install and reboot" applies
it on the next boot: system files are replaced one by one (write, fsync,
rename), the boot partition goes last, and the box restarts twice. Your
settings are kept — the WiFi and network configuration, the Reticulum
identity and interfaces, passwords, hostname, port forwards. A Raspberry Pi
Zero 2 W stages a 65 MB image in about two minutes and installs it in about
three and a half.

## Radios and transports

- **RNode over USB or UART.** The RNode tab configures attached modems, shows
  counters and the display, and includes a LoRa air-rate calculator. A modem
  that speaks KISS on a serial port goes on a header UART; the Pins tab routes
  the port.
- **LoRa over SPI.** The header's SPI master is exposed as `/dev/spidev*` for
  an SX127x/SX126x radio. Reticulum has no SPI radio interface of its own, so
  the chip needs a KISS bridge or an MCU running the RNode firmware.
- **WiFi HaLow modem.** An RNode HaLow modem on a 3-wire serial link at 2 Mbaud
  (1.5 Mbaud on the Milk-V Duo 64M), or over TCP. The link is on by default on
  the boards whose only header UART is free for it (LicheeRV Nano, Raspberry
  Pi).
- **Bluetooth LE.** The box advertises a Reticulum GATT service and also
  connects to peers that only advertise (Sideband, Columba). The same adapter
  offers an **RNode over BLE** endpoint, so a phone can use the box as its
  RNode.
- **USB modems.** The Raspberry Pi images carry the serial and modem drivers
  (`option`, `qmi_wwan`, `cdc_acm`, `cdc_ncm`, `ch341`, `cp210x`, `ftdi_sio`).
  On a Zero 2 W the single USB port is the network gadget by default; switch
  it to host in Settings → USB port role.
- **RNS Shell** (`rnsh`), on by default and strictly allow-listed: keys are
  issued and revoked from the portal as identity files.
- **LXMF**: an echo bot, an optional NomadNet node and an optional `lxmd`
  propagation node.

### HaLow wiring

Three 3.3 V TTL lines, TX and RX crossed over.

| Board | TX | RX | On by default |
|---|---|---|---|
| LicheeRV Nano, Duo S, Duo Module 01 | pad A19 | pad A18 | LicheeRV Nano |
| Raspberry Pi | pin 8 (GPIO14) | pin 10 (GPIO15) | yes |

The Pins tab shows the pads on the board itself and refuses a second role on a
pad that is already taken.

## Under the hood

- **One password** for the web UI and the Unix account, stored hashed. An empty
  file named `reset-admin` on the boot partition resets it to `admin`/`admin`.
- **A health report** is written to `rnsbox-diag.txt` on the boot partition at
  every boot — readable from any PC.
- **A watchdog** can reboot the box when rnsd has been down for a set time.
- **zram swap** on boards with under 256 MB of RAM; the vendor camera, display,
  audio and NPU middleware is stripped, so the RAM goes to the router.
- **A stable hostname** per board (`rnsbox-xxxxxx`), used for the hotspot SSID.
- **One device tree description per board**, shared by both cores — three
  kernel patches cover every SG200x board instead of one file per board per
  architecture.
- **Frequency scaling without the cliff:** the CV1800 clock driver runs the
  SG200x cores from 100 to 1000 MHz, and the vendor table's top points that
  hang the core are not exposed.
- **A build stamp** (`/etc/rnsbox/build.info`): version, board, date and commit,
  shown on the Dashboard.

## Default credentials

| Service | User | Password |
|---|---|---|
| Web UI | `admin` | `admin` |
| SSH | `admin` | `admin` |

Root login is closed. `admin` has passwordless sudo. Change the password on
first use; the portal shows a warning until you do.

## Repository layout

```
build.sh              one-command builder: ./build.sh <board> | all
configs/              base.config + boards/<board>.config (the source of
                      truth); rnsbox_<board>_defconfig is generated from them
board/common/         shared rootfs overlay, kernel patches, the installer
board/<vendor>/<bd>/  the board's DTS patch (one file, both cores), boot
                      config, overlay, post-image
package/              rnsbox-portal and the Reticulum stack, one copy for all
scripts/              gen-defconfigs.sh, check-overlap.sh, VM helpers
docs/screenshots/     the pictures in this file
```

**Adding a board:** a delta in `configs/boards/<board>.config`, a directory
under `board/`, a line in the `build.sh` board list and the CI matrix, then
`scripts/gen-defconfigs.sh`. Whatever the board shares with the others goes to
`board/common/` once, never copied between overlays — `scripts/check-overlap.sh`
fails on such copies. See [configs/README.md](configs/README.md).

**No board at hand:** on Windows,
`package/rnsbox-portal/src/win/preview.cmd` runs every board's pages in a
browser, the Pins tab with working pad registers included — see
[src/win/README.md](package/rnsbox-portal/src/win/README.md).

## Licence

The RNSBox code — the portal, init scripts, package recipes, build scripts and
configuration — is released under the **MIT License** (see
[LICENSE](LICENSE)). RNSBox is a fork of
[Smit1237/rnsbox](https://github.com/Smit1237/rnsbox).

The Linux kernel, Buildroot and the Reticulum stack keep their own licences.
Reticulum itself is downloaded at build time, not redistributed here; some of
the bundled applications carry non-commercial or copyleft terms, so review
them before redistributing a built image.

Map data: Natural Earth, public domain.
