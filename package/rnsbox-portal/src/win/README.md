# RNSBox for Windows (native build)

A single `rnsbox.exe` that serves the same admin UI as the router image,
straight from the shared C++ route handlers. No VM, no WSL, no GUI: start it
(or install it as a Windows service) and open the portal in a browser.

```
rnsbox.exe --setup                 # find/install Python + Reticulum (asks first)
rnsbox.exe                         # serve on http://127.0.0.1:8040/
rnsbox.exe --root D:\rnsbox        # own config tree
rnsbox.exe --listen 0.0.0.0:8040   # expose to the LAN (change the password!)
```

No board at hand: double-click `win\preview.cmd`. It starts every board's
pages at once and opens a start page - see [Board simulator](#board-simulator).

Default login: **admin / admin**.

## What works

| Tab | Windows build |
|---|---|
| Dashboard | yes — RAM/CPU/uptime, adapter table, default route, DNS, rnsd status |
| Reticulum | yes — config editor, `rnstatus`, restart, TCP client / interface editing |
| Settings | yes — portal password, hostname, clock source |
| Echo Bot | yes (needs `lxmf`) |
| Access | yes |
| Network | read-only — the adapter table; routing/NAT is not part of this build |
| Pins | in the board simulator only (below); no header otherwise |
| WiFi, Bluetooth, HaLow/SLIP, System update, Console, NomadNet, Updates | hidden (503) — no radio, no installer, no PTY, no nftables |

## How it runs Reticulum

The exe does **not** bundle Python. It uses the system interpreter:

1. `RNSBOX_PYTHON`, then `python.exe` on `PATH`, then the standard
   `%LOCALAPPDATA%\Programs\Python\Python3*` / `%ProgramFiles%\Python3*`
   installs, then the `py` launcher.
2. `--setup` checks `import RNS` and offers `pip install rns lxmf nomadnet`.
   If Python itself is missing it offers `winget install Python.Python.3.13`.
   Nothing is installed without a `y`.
3. `rnsd` is started as a child (`python -m RNS.Utilities.rnsd --config …`).
   If another rnsd already owns the shared instance (port 37428 — NomadNet, a
   service install), the exe **joins it** instead of starting a second daemon.
4. `--doctor` prints the resolved interpreter, RNS version, root and pages.

## Files

Everything lives in one root, mirroring the router's tree, so the shared code
works unchanged:

```
%ProgramData%\RNSBox\
  etc\rnsbox\           portal configs (wan.conf, openports.conf, …)
  etc\reticulum\        Reticulum config + identity (edited by the UI)
  usr\share\rnsbox-portal\pages\   page templates
  www\                  static assets
  var\log\              portal.log (service), rnsd.log
  var\run\               rnsd.pid
```

Override with `--root` or `RNSBOX_ROOT`. `/proc`, `/sys`, `/run` and `/dev`
are mapped under the root and stay absent — the UI degrades exactly like a
board without that hardware.

## Board simulator

No board, nothing to flash: the pages the router images serve, for every
board the pin maps describe, run from this PC.

```
win\preview.cmd                every board at once; start page on http://127.0.0.1:8040/
win\preview.cmd --reset        ... booted from their defaults
build\rnsbox.exe --board rpi   one board alone, on the listen port
```

`--simulate` starts one process per board (`--board <id>`, one port each
after the start page's) and opens the browser. Login is **admin / admin**,
once for all of them: they share one token file (a password change is still
each board's own). Close the console window to stop everything; everything
listens on 127.0.0.1 only.

What stands in for the hardware lives under a board's root, `build\sim\<board>\`:

| File | Stands for |
|---|---|
| `dev\mem` | the pad registers as a plain boot leaves them (a sparse file; `pinout.cpp` reads and writes it as it does the device) |
| `dev\ttyS1`, `dev\i2c-0`, ... | a controller the device tree has on |
| `boot\config.txt` | the image's firmware config (Raspberry Pi) |
| `etc\rnsbox\` | the configs the image carries; edits stick |
| `run\` | cleared at every boot |

Starting a board is booting it: the saved pin assignment is applied the way
`S30pinmux` applies it. The notice above every page has **Reboot board**
(what waited for a reboot is applied now) and **Reset to defaults** (the
saved assignment is forgotten first). On the Pi, add `dtparam=i2c_arm=on` or
`dtparam=spi=on` to `boot\config.txt` and reboot: I2C1 or SPI0 is there.

Not simulated: WiFi, Console, Discovery and the HaLow flasher (not in this
build); Reticulum, which is never started; and the dashboard's RAM, CPU and
adapters, which are this PC's. The rv64 and the arm64 image of a board give
the same pages.

## Build

Requirements: MSYS2 **UCRT64** (`x86_64-w64-mingw32-g++`), its OpenSSL and
zlib. The script puts `C:\msys64\ucrt64\bin` first in `PATH`; without that the
compiler picks the MINGW64 runtime DLLs and dies silently.

```bash
cd package/rnsbox-portal/src
./win/build-win.sh              # win/build/rnsbox.exe + win/build/root/
./win/build-win.sh --static     # single self-contained exe (static libcrypto)
```

The output tree already contains `pages/`, `www/`, the pin maps and the Python
helpers. (`win\preview.cmd` runs this itself when `build\rnsbox.exe` is
missing.) Then:

```bash
cd win/build
./rnsbox.exe --root ./root
```

## Background service

```powershell
# elevated prompt
.\rnsbox.exe --root C:\ProgramData\RNSBox --install-service
sc start rnsbox
```

The service runs without a console and logs to
`<root>\var\log\portal.log`. `--uninstall-service` stops and removes it.
The exe implements the SCM handshake itself, so no NSSM/sc.exe wrapper is
needed. Browsing to `http://127.0.0.1:8040/` works while the service runs.

## Notes and limits

- The default port is **8040** — one random pick in 80xx, deliberately outside
  8080-8089 (where every dev server, proxy and container defaults). It is
  compiled in, so every machine gets the same URL; `--listen ADDR:PORT`
  overrides it.
- The listener binds `127.0.0.1` by default. `--listen 0.0.0.0:8040` exposes
  the admin UI to the network; the portal's Host allowlist (IP literals and
  `localhost` only) and same-origin/CSRF checks still apply.
- Opening TCP 4242 and UDP 29716/29717 in Windows Firewall is what lets peers
  reach rnsd; the exe does not touch firewall rules.
- AutoInterface works; BLE does not (Reticulum has no Windows BLE transport).
- The A/B image updater, WiFi, HaLow and the PTY consoles are router-only.
