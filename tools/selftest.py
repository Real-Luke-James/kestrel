#!/usr/bin/env python3
"""End-to-end regression test: boots build/kestrel.img under QEMU + OVMF and checks behaviour.
usage: tools/selftest.py [image]      (needs qemu-system-x86_64 and OVMF, see tools/vm.py)"""
import os, re, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm import VM

IMG = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "build", "kestrel.img")
results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS  " if ok else "FAIL  ") + name + ((" -- " + detail) if (detail and not ok) else ""))


def boot(tag, **kw):
    vm = VM(IMG, tag=tag, **kw)
    vm.start()
    if not vm.wait_for("for commands", timeout=150):
        raise SystemExit("FAIL  kernel did not reach the shell\n" + vm.text()[-800:])
    vm.pump(1.0)
    return vm


def run(vm, cmd, wait=1.5):
    n = len(vm.log)
    vm.send(cmd + "\r")
    t0 = time.time()
    while time.time() - t0 < wait + 6:          # always keep reading: an idle reader backs up the UART
        vm.pump(0.2)
        if time.time() - t0 > 0.6 and vm.text(n).rstrip().endswith("$"):
            break
    vm.pump(0.3)
    return vm.text(n)


vm = boot("self")
log = vm.text()
for key in ("pmm:", "vmm:", "heap:", "console:", "cpu:", "kbd:", "serial:", "acpi:", "timer:"):
    check(f"boot log has '{key}'", key in log)
base = int(re.search(r"kernel image at (0x[0-9a-f]+)", log).group(1), 16)

check("version", "Kestrel" in run(vm, "version"))
out = run(vm, "mem")
check("mem reports RAM", re.search(r"total : [\d.]+ (MiB|GiB)", out) is not None, out)
check("memmap lists Conventional", "Conventional" in run(vm, "memmap"))
check("cpuinfo has brand", "Brand" in run(vm, "cpuinfo"))
check("lspci finds host bridge", "Host bridge" in run(vm, "lspci"))
out = run(vm, "acpi")
check("acpi tables all ok", "APIC" in out and "BAD CHECKSUM" not in out, out)
check("fb reports geometry", "Framebuffer" in run(vm, "fb"))
check("uefi runtime available", "Runtime  : available" in run(vm, "uefi"))
check("date is sane", re.search(r"20\d\d-\d\d-\d\d \d\d:\d\d:\d\d", run(vm, "date")) is not None)
check("heaptest passes", "heaptest: PASS" in run(vm, "heaptest"))
check("hexdump shows the ELF header at the kernel base", "7f 45 4c 46" in run(vm, f"hexdump 0x{base:x} 8"))
check("hexdump refuses page 0", "refusing" in run(vm, "hexdump 0 16"))
check("unknown command is reported", "command not found" in run(vm, "frobnicate"))

# PS/2 keyboard through QEMU key events (exercises IRQ1, scancode decoding, Shift)
n = len(vm.log)
for k in ["e", "c", "h", "o", "spc", "shift-h", "i", "shift-1", "ret"]:
    vm.sendkey(k, 0.15)
vm.pump(1.0)
check("PS/2 typing with Shift", "echo Hi!\nHi!\n" in vm.text(n), vm.text(n))

n = len(vm.log)
vm.send("upt\t")
vm.pump(0.8)
vm.send("\r")
vm.pump(1.0)
check("tab completion + execute", "up 0 day(s)" in vm.text(n))
n = len(vm.log)
vm.send("\x1b[A\r")
vm.pump(1.2)
check("history recall (Up arrow)", "up 0 day(s)" in vm.text(n))
n = len(vm.log)
vm.send("echo nope\x03")
vm.pump(0.6)
vm.send("echo yes\r")
vm.pump(1.0)
check("Ctrl-C cancels the line", "\nyes\n" in vm.text(n) and "\nnope\n" not in vm.text(n))

n = len(vm.log)
vm.send("demo 2\r")
vm.pump(4.5)
check("background thread runs concurrently", vm.text(n).count("[demo thread") == 2, vm.text(n))
out = run(vm, "ps")
check("finished thread was reaped", "demo" not in out.split("\n", 1)[1], out)

# fatal fault: panic screen, then any key reboots through UEFI
n = len(vm.log)
vm.send("crash pf\r")
check("page fault panic screen", vm.wait_for("Press any key to reboot", timeout=15, start=n)
      and "Page Fault (#PF)" in vm.text(n) and "cr2=0x0" in vm.text(n))
n = len(vm.log)
vm.send("x")
check("reboot after panic returns to the shell", vm.wait_for("for commands", timeout=60, start=n))
vm.pump(1.0)

vm.send("shutdown\r")
t0 = time.time()
while vm.alive() and time.time() - t0 < 30:
    time.sleep(0.2)
check("shutdown powers the VM off", not vm.alive())
vm.stop()

# Regression: the serial port must survive a host that stops reading during boot. (QEMU then
# back-pressures the UART; an earlier driver misread that as "no UART" and went silent for good.)
vm = VM(IMG, tag="stall")
vm.start()
time.sleep(4)
alive = False
for k in range(10):
    vm.send(f"echo probe-{k}\r")
    vm.pump(1.2)
    if f"\nprobe-{k}\n" in vm.text():
        alive = True
        break
check("serial survives a stalled host reader during boot", alive)
vm.stop()

print(f"\n{sum(results)}/{len(results)} checks passed")
sys.exit(0 if all(results) else 1)
