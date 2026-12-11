"""Drive the ISO in QEMU over its serial port and keep a model of the screen.

GRUB's serial terminal speaks vt100; this parses just enough of it to know
what is on screen, so a script (or a bot) can play the game headless.
"""
import os, re, select, socket, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
T = os.path.join(ROOT, ".tools")


class Machine:
    def __init__(self, iso=None, monitor=None, cmd=None):
        iso = iso or os.path.join(ROOT, "build", "ring0.iso")
        env = dict(os.environ)
        env["LD_LIBRARY_PATH"] = (f"{T}/root/usr/lib/x86_64-linux-gnu:"
                                  f"{T}/root/lib/x86_64-linux-gnu")
        env["QEMU_MODULE_DIR"] = f"{T}/root/usr/lib/x86_64-linux-gnu/qemu"
        custom = cmd is not None
        cmd = cmd or [f"{T}/root/usr/bin/qemu-system-x86_64",
               "-L", f"{T}/root/usr/share/qemu", "-L", f"{T}/root/usr/share/seabios",
               "-m", "512", "-nic", "none", "-cdrom", iso, "-serial", "stdio",
               "-display", "none"]
        self.monitor = monitor
        if custom:                   # some other machine that talks serial on stdio
            pass
        elif monitor:
            if os.path.exists(monitor):
                os.unlink(monitor)
            cmd += ["-monitor", f"unix:{monitor},server,nowait"]
        else:
            cmd += ["-monitor", "none"]
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, env=env)
        self.rows, self.cols = 24, 80
        self.scr = [[" "] * self.cols for _ in range(self.rows)]
        self.x = self.y = 0
        self.raw = b""
        self.pending = b""

    # -- vt100 ---------------------------------------------------------
    def feed(self, data):
        self.raw += data
        data = self.pending + data
        self.pending = b""
        i = 0
        while i < len(data):
            c = data[i]
            if c == 0x1b:
                m = re.match(rb"\x1b\[([0-9;?]*)([A-Za-z])", data[i:])
                if not m:
                    if len(data) - i < 12 and not re.match(rb"\x1b[^\[]", data[i:]):
                        self.pending = data[i:]
                        return
                    i += 2
                    continue
                self.csi(m.group(1).decode(), m.group(2).decode())
                i += m.end()
                continue
            if c == 13:
                self.x = 0
            elif c == 10:
                self.y += 1
                if self.y >= self.rows:
                    self.scr.pop(0)
                    self.scr.append([" "] * self.cols)
                    self.y = self.rows - 1
            elif c == 8:
                self.x = max(0, self.x - 1)
            elif 32 <= c < 127:
                if self.x < self.cols and self.y < self.rows:
                    self.scr[self.y][self.x] = chr(c)
                self.x += 1
            i += 1

    def csi(self, args, cmd):
        n = [int(a) if a.isdigit() else 0 for a in args.split(";")] if args else []
        if cmd in "Hf":
            self.y = min(self.rows - 1, max(0, (n[0] if n and n[0] else 1) - 1))
            self.x = min(self.cols - 1, max(0, (n[1] if len(n) > 1 and n[1] else 1) - 1))
        elif cmd == "J":
            if n and n[0] == 2:
                self.scr = [[" "] * self.cols for _ in range(self.rows)]
            else:
                self.scr[self.y][self.x:] = [" "] * (self.cols - self.x)
                for r in range(self.y + 1, self.rows):
                    self.scr[r] = [" "] * self.cols
        elif cmd == "K":
            self.scr[self.y][self.x:] = [" "] * (self.cols - self.x)

    # -- io ------------------------------------------------------------
    def pump(self, quiet=0.15, limit=10.0):
        """Read until the machine has been quiet for `quiet` seconds."""
        fd = self.p.stdout.fileno()
        end = time.time() + limit
        got = False
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], quiet)
            if not r:
                if got:
                    break
                continue
            d = os.read(fd, 65536)
            if not d:
                break
            got = True
            self.feed(d)
        return got

    def wait_for(self, text, limit=60.0):
        end = time.time() + limit
        while time.time() < end:
            if text in self.text() or text.encode() in self.raw[-4000:]:
                return True
            self.pump(quiet=0.1, limit=0.5)
        return False

    def send(self, keys):
        self.p.stdin.write(keys.encode() if isinstance(keys, str) else keys)
        self.p.stdin.flush()

    def lines(self):
        return ["".join(r) for r in self.scr]

    def text(self):
        return "\n".join(l.rstrip() for l in self.lines())

    def hmp(self, cmd):
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.monitor)
        time.sleep(0.2)
        s.recv(4096)
        s.sendall((cmd + "\n").encode())
        time.sleep(0.6)
        s.close()

    def screenshot(self, path):
        """VGA screen to PNG, via the QEMU monitor."""
        ppm = path + ".ppm"
        self.hmp(f"screendump {ppm}")
        from PIL import Image
        for _ in range(40):          # the dump is written asynchronously
            try:
                Image.open(ppm).save(path)
                break
            except (OSError, SyntaxError):
                time.sleep(0.25)
        os.unlink(ppm)

    def close(self):
        self.p.kill()
        self.p.wait()
