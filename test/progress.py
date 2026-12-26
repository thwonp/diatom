# SPDX-License-Identifier: MIT
"""A core's progress bar on its way to the launcher (TortOS plorpos-0spp.72), against the stub core.

A core that works for seconds before its first picture (STUBCORE_PROGRESS=ms a step, 20 steps) is told of: PROGRESS
percent= rises to 100, and the launcher's overlay and menu work meanwhile. One that is through in under half a second
says nothing, and a game left in the middle takes nothing into the next.

    python3 test/progress.py
"""
import os, re, socket, struct, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
fails = []

def check(name, ok, detail=""):
    print(("  ok    " if ok else "  FAIL  ") + name + (f"   {detail}" if not ok else ""))
    if not ok: fails.append(name)

class Diatom:
    def __init__(self, ms, tmp):
        path = f"{tmp}/s{ms}"
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
                   STUBCORE_PROGRESS=str(ms))
        self.p = subprocess.Popen([f"{ROOT}/build/desktop/diatom", "--socket", path, "--save", tmp], env=env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if os.path.exists(path): break
            time.sleep(0.05)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.connect(path); self.buf = b""
    def send(self, m): self.s.sendall((m + "\n").encode())
    def until(self, want, secs):
        """Lines up to the first that starts with `want`, or all that came in `secs`."""
        got, end = [], time.time() + secs
        while time.time() < end:
            while b"\n" in self.buf:
                l, self.buf = self.buf.split(b"\n", 1)
                got.append(l.decode())
                if want and got[-1].startswith(want): return got
            self.s.settimeout(max(0.01, end - time.time()))
            try: d = self.s.recv(65536)
            except socket.timeout: break
            if not d: break
            self.buf += d
        return got
    def close(self): self.s.close(); self.p.kill(); self.p.wait()

percents = lambda got: [int(m.group(1)) for l in got if (m := re.match(r"PROGRESS\tpercent=(\d+)$", l))]
RUN = f"RUN\tcore={ROOT}/build/desktop/stubcore.so"

with tempfile.TemporaryDirectory(prefix="diatom-progress-") as tmp:
    ovl = f"{tmp}/o.dtov"
    open(ovl, "wb").write(b"DTOV" + struct.pack("<HH", 8, 8) + b"\xff" * 256)
    d = Diatom(150, tmp)
    try:
        d.send(RUN)
        got = d.until("PROGRESS", 5)
        check("a slow start says how far it is, after RUNNING", percents(got) and "RUNNING" in got, got)
        t0 = time.time()
        for _ in range(12): d.send("MUTE")   # a start's other lines, waiting before it
        d.send(f"OVERLAY\tpath={ovl}\tms=5000")
        got += d.until("OVERLAID", 3)
        check("the launcher's notice is taken at once, whatever waits before it",
              "OVERLAID" in got and time.time() - t0 < 0.8, (time.time() - t0, got))
        d.send("PAUSE"); got += d.until("PAUSED", 3)
        check("the menu opens in it", any(l.startswith("PAUSED") for l in got), got)
        check("and nothing is said while paused", not percents(d.until(None, 0.6)))
        d.send("RESUME"); got += d.until("PROGRESS\tpercent=100", 6)
        p = percents(got)
        check("it rises to 100, each value once", p == sorted(set(p)) and p[-1:] == [100] and p[0] >= 15, p)
        check("and then stops", not percents(d.until(None, 0.6)))
        d.send("STOP"); d.until("EXIT", 5)
        d.send(RUN); d.until("PROGRESS", 5); d.send("STOP"); d.until("EXIT", 5)
        d.send(RUN); p = percents(d.until("PROGRESS\tpercent=100", 8))
        check("a game left in the middle: the next begins anew", len(p) > 5 and p[0] < 50 and p[-1] == 100, p)
    finally: d.close()
    d = Diatom(5, tmp)
    try:
        d.send(RUN); got = d.until(None, 2)
        check("a quick start says nothing", "RUNNING" in got and not percents(got), got)
    finally: d.close()

print("\n" + ("ALL PASS" if not fails else f"{len(fails)} FAILED: {fails}"))
sys.exit(1 if fails else 0)
