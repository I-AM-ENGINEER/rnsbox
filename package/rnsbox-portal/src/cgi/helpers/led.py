#!/usr/bin/env python3
"""rnsbox-led - what the user LED of the board shows.

S33led starts it at boot and the Pins tab restarts it after a change. The
mode comes from /etc/rnsbox/led.conf (or --mode); which LED it is and how it
is driven comes from the board's pin map (`led` object) - the file the Pins
tab draws the board from:

    mode   off | on | heartbeat | traffic | status
             heartbeat  a 0.1 s blink every second: the box is alive
             traffic    lit while bytes pass the box's network interfaces
             status     steady while rnsd runs, blinking when it is down

    led.sysfs  names of a Linux LED class device (/sys/class/leds/<name>):
               the kernel drives the pin
    led.gpio   {data_addr, bit[, oe_addr[, oe_output_value]]}: the output
               register is written through /dev/mem. Only for a kernel
               without an LED class device for the LED: on the Sophgo SoCs
               every write through /dev/mem from a cacheable mapping takes
               the whole register with it - the heartbeat on a bank A bit
               dropped WL_REG_ON of the AIC8800, and the WiFi with it
               (2026-11-30, Duo Module 01 EVB). Their LED is a gpio-leds
               device in the device tree: led.sysfs.
    led.mux    {addr, val[, shift, mask]}: the pad's function register, set
               first so that the LED's pad really is a GPIO (the Sophgo
               pinctrl driver does not switch a pad to GPIO on request); put
               back when the helper stops. Written once, through devmem.
    led.active_low
               the LED lights while the output is low (gpio only; the kernel
               knows the polarity of an LED class device)

Usage: led.py --map <pin map> [--mode <mode>] [--conf <file>] [--pidfile <path>]
       led.py --map <pin map> --mode <mode> --ticks N
           run N ticks of the pattern and print what the LED did (one 0/1 per
           tick): a test of a pattern without hardware
"""
import glob
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import time

TICK = 0.1                    # seconds; the patterns count in ticks
RNSD_PID = "/var/run/rnsd.pid"
MODES = ("off", "on", "heartbeat", "traffic", "status")


def read(path, default=""):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return default


def write(path, text):
    with open(path, "w") as f:
        f.write(text)


def conf_mode(path):
    """The mode a "key = value" file names, or ''."""
    for ln in read(path).splitlines():
        key, eq, value = ln.partition("=")
        if eq and key.strip() == "mode" and value.strip() in MODES:
            return value.strip()
    return ""


def num(value):
    """A register address or number from the map: '0x03001038', 56, ..."""
    if isinstance(value, str):
        value = value.strip()
        if value.startswith(("0x", "0X")):
            return int(value, 16)
        if value and value[0] in "0123456789":
            return int(value, 10)
        raise ValueError("not a number: %r" % (value,))
    return int(value)


def net_bytes():
    """Bytes that passed the box's interfaces, loopback aside."""
    total = 0
    try:
        devs = os.listdir("/sys/class/net")
    except OSError:
        return 0
    for dev in devs:
        if dev == "lo":
            continue
        for name in ("rx_bytes", "tx_bytes"):
            try:
                total += int(read("/sys/class/net/%s/statistics/%s" % (dev, name), "0") or 0)
            except ValueError:
                pass
    return total


def is_rnsd(pid):
    """The process `pid` is rnsd: by name, or a Python running the rnsd
    script (argv[0] or argv[1]) - the same test S82rnsd makes."""
    comm = read("/proc/%s/comm" % pid).strip()
    if comm == "rnsd":
        return True
    if not comm.startswith("python"):
        return False
    argv = read("/proc/%s/cmdline" % pid).split("\0")[:2]
    return any(a == "rnsd" or a.endswith("/rnsd") for a in argv)


def rnsd_running():
    pid = read(RNSD_PID).strip()
    if pid.isdigit() and is_rnsd(pid):
        return True
    # A lost or stale pid file: look for the process itself.
    for d in glob.glob("/proc/[0-9]*"):
        if is_rnsd(d[5:]):
            return True
    return False


class Registers:
    """32-bit little endian registers through /dev/mem (RNSBOX_DEVMEM names
    a plain file instead, for a test). Every part says which registers it
    needs; one window is opened for them all before anything is claimed."""

    PAGE = 4096

    def __init__(self):
        self.addrs = []
        self.fd = None

    def need(self, *addrs):
        self.addrs.extend(addrs)

    def open(self):
        # Read and write through the file, never through an mmap of it. On the
        # Sophgo rv64 kernels /dev/mem maps cacheable, and a store to one
        # register writes its whole cache line back from stale data: the
        # heartbeat on a bank A bit dropped WL_REG_ON (A15) on the way, so the
        # AIC8800 never left reset (2026-11-30, Duo Module 01 EVB). Nothing
        # on those boards takes this path any more: their LED is a gpio-leds
        # device, and the pad mux goes through devmem. (There, read() and
        # write() on /dev/mem answer EFAULT - this is for the others.)
        if self.fd is not None or not self.addrs:
            return
        self.fd = os.open(os.environ.get("RNSBOX_DEVMEM", "/dev/mem"), os.O_RDWR | os.O_SYNC)

    def rd(self, addr):
        return struct.unpack("<I", os.pread(self.fd, 4, addr))[0]

    def wr(self, addr, value):
        os.pwrite(self.fd, struct.pack("<I", value), addr)


class PadMux:
    """The LED's pad switched to its GPIO function; back to what it was
    when the helper stops. One register, written twice in the helper's life
    (claim and restore), through busybox devmem where there is one: the
    init scripts' way, and the only one that reaches the pad registers on
    the Sophgo rv64 kernels - read() and write() on /dev/mem answer EFAULT
    there, and its mmap is cacheable."""

    def __init__(self, regs, m):
        self.regs = regs
        self.addr = num(m["addr"])
        self.shift = int(m.get("shift", 0))
        self.mask = int(m.get("mask", 0xff)) << self.shift
        self.val = (num(m.get("val", 0)) << self.shift) & self.mask
        self.before = None
        self.devmem = shutil.which("devmem")
        if not self.devmem:
            regs.need(self.addr)

    def rd(self):
        if self.devmem:
            out = subprocess.run([self.devmem, "0x%08x" % self.addr], capture_output=True, text=True)
            return int(out.stdout.strip() or "0", 16)
        return self.regs.rd(self.addr)

    def wr(self, value):
        if self.devmem:
            subprocess.run([self.devmem, "0x%08x" % self.addr, "32", str(value)], capture_output=True)
        else:
            self.regs.wr(self.addr, value)

    def claim(self):
        now = self.rd()
        self.before = now & self.mask
        self.wr((now & ~self.mask) | self.val)

    def set(self, on):
        pass

    def restore(self):
        if self.before is not None:
            self.wr((self.rd() & ~self.mask) | self.before)
            self.before = None


class SysfsLed:
    """An LED class device: the kernel drives the pin."""

    def __init__(self, names):
        self.path = ""
        for name in names:
            if os.path.isdir("/sys/class/leds/" + name):
                self.path = "/sys/class/leds/" + name
                break
        if not self.path:
            raise OSError("no LED class device among " + ", ".join(names))
        try:
            self.lit = int(read(self.path + "/max_brightness", "255") or 255)
        except ValueError:
            self.lit = 255

    def claim(self):
        # The kernel's own triggers (heartbeat, activity...) let go of it.
        write(self.path + "/trigger", "none")

    def set(self, on):
        write(self.path + "/brightness", str(self.lit if on else 0))

    def restore(self):
        pass


class GpioLed:
    """An output bit written through /dev/mem. With an oe_addr the bit is
    made an output first (1 = output unless oe_output_value says else);
    without one the pad's function already says output (led.mux)."""

    def __init__(self, regs, g, active_low):
        self.regs = regs
        self.bit = 1 << int(g["bit"])
        self.low = bool(active_low)
        self.data = num(g["data_addr"])
        self.oe = num(g["oe_addr"]) if g.get("oe_addr") else None
        self.oe_out = 1 if int(g.get("oe_output_value", 1)) else 0
        regs.need(*([self.data] + ([self.oe] if self.oe is not None else [])))

    def claim(self):
        if self.oe is not None:
            self.regs.wr(self.oe, (self.regs.rd(self.oe) & ~self.bit) | (self.bit if self.oe_out else 0))

    def set(self, on):
        level = (not on) if self.low else bool(on)
        value = self.regs.rd(self.data)
        self.regs.wr(self.data, (value | self.bit) if level else (value & ~self.bit))

    def restore(self):
        pass


class Lamp:
    """The board's LED: its pad, and the way it is lit."""

    def __init__(self, spec):
        self.parts = []
        self.regs = Registers()
        if spec.get("mux"):
            self.parts.append(PadMux(self.regs, spec["mux"]))
        if spec.get("sysfs"):
            self.parts.append(SysfsLed(spec["sysfs"]))
        elif spec.get("gpio"):
            self.parts.append(GpioLed(self.regs, spec["gpio"], spec.get("active_low", False)))
        else:
            raise OSError("the pin map's led object says neither sysfs nor gpio")

    def claim(self):
        try:
            self.regs.open()
            for p in self.parts:
                p.claim()
        except Exception:
            self.restore()      # a pad half claimed is given back
            raise

    def set(self, on):
        for p in self.parts:
            p.set(on)

    def restore(self):
        for p in self.parts:
            try:
                p.restore()
            except Exception:
                pass


class Pattern:
    """Says for each tick whether the LED is lit."""

    def __init__(self, mode):
        self.mode = mode
        self.n = 0
        self.hold = 0
        self.last = net_bytes()
        self.rnsd = False   # looked at once a second: a /proc scan is not free

    def tick(self):
        self.n += 1
        if self.mode == "on":
            return True
        if self.mode == "off":
            return False
        if self.mode == "heartbeat":
            return self.n % 10 == 1
        if self.mode == "status":
            if self.n % 10 == 1:
                self.rnsd = rnsd_running()
            return self.rnsd or self.n % 10 < 5
        # traffic: lit for this tick and two more after the last byte
        now = net_bytes()
        moved = now != self.last
        self.last = now
        if moved:
            self.hold = 2
        elif self.hold:
            self.hold -= 1
        return moved or self.hold > 0


def main():
    args = sys.argv[1:]
    opts = {"--map": "", "--mode": "", "--conf": "/etc/rnsbox/led.conf",
            "--pidfile": "/var/run/rnsbox-led.pid", "--ticks": "0"}
    i = 0
    while i < len(args):
        if args[i] in opts and i + 1 < len(args):
            opts[args[i]] = args[i + 1]
            i += 2
        else:
            sys.stderr.write("led.py: unknown or incomplete argument %r\n" % (args[i],))
            return 2
    try:
        with open(opts["--map"]) as f:
            spec = json.load(f).get("led") or {}
    except (OSError, ValueError) as e:
        sys.stderr.write("led.py: cannot read the pin map %s: %s\n" % (opts["--map"], e))
        return 1
    mode = opts["--mode"] or conf_mode(opts["--conf"]) or spec.get("default") or "off"
    if mode not in MODES:
        sys.stderr.write("led.py: unknown LED mode %r\n" % (mode,))
        return 2

    try:
        ticks = int(opts["--ticks"])
    except ValueError:
        ticks = 0
    if ticks:
        pattern = Pattern(mode)
        sys.stdout.write("".join("1" if pattern.tick() else "0" for _ in range(ticks)) + "\n")
        return 0

    try:
        lamp = Lamp(spec)
        lamp.claim()
    except (OSError, ValueError, KeyError, IndexError) as e:
        sys.stderr.write("led.py: %s: %s\n" % (type(e).__name__, e))
        return 1
    stop = []

    def on_term(signum, frame):
        if not stop:
            stop.append(1)

    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)
    write(opts["--pidfile"], "%d\n" % os.getpid())
    pattern = Pattern(mode)
    try:
        # A steady mode needs no fast loop.
        while not stop:
            lamp.set(pattern.tick())
            time.sleep(1 if mode in ("off", "on") else TICK)
    finally:
        try:
            lamp.set(False)
        except Exception:
            pass
        lamp.restore()
        try:
            os.unlink(opts["--pidfile"])
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
