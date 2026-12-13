#!/usr/bin/env python3
"""Boot Kestrel under QEMU + OVMF and drive it (serial console, monitor, screenshots)."""
import os, re, shutil, socket, struct, subprocess, sys, time, zlib

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"


def ppm_to_png(ppm_path, png_path):
    data = open(ppm_path, "rb").read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    w, h = int(m.group(1)), int(m.group(2))
    pix = data[m.end():]
    raw = b"".join(b"\x00" + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(png_path, "wb").write(png)
    return w, h


class VM:
    def __init__(self, img, mem="512M", tag="t", extra=None, machine="q35", cpu=None):
        self.img, self.mem, self.tag = img, mem, tag
        self.extra = extra or []
        self.machine, self.cpu = machine, cpu
        self.ser_path = f"/tmp/kest-{tag}-ser.sock"
        self.mon_path = f"/tmp/kest-{tag}-mon.sock"
        self.vars = f"/tmp/kest-{tag}-vars.fd"
        self.log = b""
        self.proc = None
        self.ser = None

    def start(self):
        for p in (self.ser_path, self.mon_path):
            if os.path.exists(p):
                os.unlink(p)
        shutil.copy(OVMF_VARS, self.vars)
        cmd = ["qemu-system-x86_64", "-machine", self.machine, "-m", self.mem, "-display", "none",
               "-vga", "std", "-nic", "none",
               "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
               "-drive", f"if=pflash,format=raw,file={self.vars}",
               "-drive", f"file={self.img},format=raw",
               "-serial", f"unix:{self.ser_path},server=on,wait=off",
               "-monitor", f"unix:{self.mon_path},server=on,wait=off"] + self.extra
        if self.cpu:
            cmd += ["-cpu", self.cpu]
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        for _ in range(100):
            if os.path.exists(self.ser_path) and os.path.exists(self.mon_path):
                break
            time.sleep(0.1)
        self.ser = socket.socket(socket.AF_UNIX)
        self.ser.connect(self.ser_path)
        self.ser.setblocking(False)

    def pump(self, secs=0.2):
        end = time.time() + secs
        while time.time() < end:
            try:
                d = self.ser.recv(65536)
                if not d:
                    break
                self.log += d
            except (BlockingIOError, ConnectionError):
                time.sleep(0.02)

    def alive(self):
        return self.proc.poll() is None

    def wait_for(self, text, timeout=120, start=0):
        pat = text.encode() if isinstance(text, str) else text
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.2)
            if pat in self.log[start:]:
                return True
            if not self.alive():
                self.pump(0.3)
                return pat in self.log[start:]
        return False

    def send(self, s):
        self.ser.sendall(s.encode() if isinstance(s, str) else s)

    def mon(self, cmd, wait=0.5):
        m = socket.socket(socket.AF_UNIX)
        m.connect(self.mon_path)
        m.settimeout(2)
        try:
            m.recv(4096)
        except Exception:
            pass
        m.sendall(cmd.encode() + b"\n")
        self.pump(wait)          # keep draining serial while we wait: a stalled reader makes the guest drop bytes
        out = b""
        try:
            while True:
                d = m.recv(65536)
                if not d:
                    break
                out += d
        except Exception:
            pass
        m.close()
        return out.decode(errors="replace")

    def sendkey(self, key, wait=0.15):
        self.mon(f"sendkey {key}", wait)

    def type_keys(self, text):
        names = {" ": "spc", "-": "minus", ".": "dot", "/": "slash", "=": "equal", "\n": "ret"}
        for ch in text:
            self.sendkey(names.get(ch, ch), 0.12)

    def screenshot(self, png):
        ppm = png + ".ppm"
        self.mon(f"screendump {ppm}", 1.0)
        w, h = ppm_to_png(ppm, png)
        os.unlink(ppm)
        return w, h

    def stop(self):
        if self.proc and self.alive():
            self.proc.kill()
        if self.proc:
            self.proc.wait()
        for p in (self.ser_path, self.mon_path):
            if os.path.exists(p):
                os.unlink(p)

    def text(self, start=0):
        t = self.log[start:].decode(errors="replace")
        return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", t).replace("\r", "")
