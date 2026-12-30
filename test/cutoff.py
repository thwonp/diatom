# SPDX-License-Identifier: MIT
"""A game cut off in play, against the stub core (TortOS plorpos-qzit): the core writes its own save files, here this
test does it for it, in the save folder.

    python3 test/cutoff.py [DIATOM]
"""
import os, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else f"{ROOT}/build/desktop/diatom"
fails = []

def check(name, ok, detail=""):
    print(("  ok    " if ok else "  FAIL  ") + name + (f"   {detail}" if not ok else ""))
    if not ok: fails.append(name)

class Card:
    """A card, and the launcher's part. saves/: two games' files, one deeper, as SAVEDATA is."""
    def __init__(self, tmp):
        self.dir = tempfile.mkdtemp(dir=tmp)
        self.saves, self.st, self.slot = f"{self.dir}/saves", f"{self.dir}/a.auto.state", f"{self.dir}/a.1.state"
        self.mark, self.p, self.t = self.st + ".playing", None, 1000000000
        os.makedirs(self.saves + "/SAVEDATA/A"); self.save("SAVEDATA/A/D.BIN"); self.save("B.bin")
    def save(self, name):
        """Another date and the same size: how a memory card changes."""
        self.t += 10
        with open(f"{self.saves}/{name}", "w") as f: f.write(f"{self.t:100d}")
        os.utime(f"{self.saves}/{name}", (self.t, self.t))
    def start(self, resume=True, older=None, **env):
        """What Diatom said up to RUNNING, and its log."""
        if not self.p:
            env = dict(os.environ, TMPDIR=self.dir, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
                       STUBCORE_SAVEDIR_PROBE="1", **env)    # it writes in the save folder at every load
            sock, self.log = f"{self.dir}/sock", f"{self.dir}/log"
            if os.path.exists(sock): os.unlink(sock)
            with open(self.log, "w") as f:
                self.p = subprocess.Popen([BIN, "--socket", sock], env=env, stdout=f, stderr=f)
            for _ in range(200):
                if os.path.exists(sock): break
                time.sleep(0.02)
            self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.connect(sock); self.buf = b""
        at = os.path.getsize(self.log)
        got = self.ask(f"RUN\tcore={ROOT}/build/desktop/stubcore.so\trom={ROOT}/README.md\tsave={self.saves}\texit_state={self.st}"
                       f"\tolder={self.slot if older is None else older}" + (f"\tresume={self.st}" if resume else ""), "RUNNING")
        time.sleep(0.15)
        with open(self.log) as f: f.seek(at); return got, f.read()
    def ask(self, m, want, secs=10):
        self.s.sendall((m + "\n").encode())
        got, end = [], time.time() + secs
        while time.time() < end:
            while b"\n" in self.buf:
                l, self.buf = self.buf.split(b"\n", 1)
                got.append(l.decode())
                if got[-1].startswith(want): return got
            self.s.settimeout(max(0.01, end - time.time()))
            try: d = self.s.recv(65536)
            except socket.timeout: break
            if not d: break
            self.buf += d
        return got
    def kill(self): self.p.kill(); self.p.wait(); self.p = None; self.s.close()
    def quit(self, how="STOP\tlazy=1"):
        got = self.ask(how, "EXIT")
        self.s.close(); self.p.terminate(); self.p.wait(); self.p = None
        return got
    def played(self):
        """Played before: an Auto state, a clean end."""
        self.start(); self.quit(); return self
    def has(self, *p): return [os.path.exists(x) for x in p]

def resumed(r): return "state: restored" in r[1] and not any(l.startswith("NOTICE") for l in r[0])
def newer(r, code): return "state: restored" not in r[1] and sum(l.startswith(f"NOTICE\tcode={code}\t") for l in r[0]) == 1
def silent(r): return "state: restored" not in r[1] and not any(l.startswith("NOTICE") for l in r[0])

with tempfile.TemporaryDirectory(prefix="diatom-cutoff-") as tmp:
    c = Card(tmp)
    check("a first start, no state: not a word", silent(c.start()) and c.has(c.mark) == [True])
    c.save("SAVEDATA/A/D.BIN"); c.kill()
    check("  cut off after a save, still no state: not a word", silent(c.start()))
    c.quit()
    check("a clean end: the state, and no .playing", c.has(c.st, c.mark) == [True, False])
    c.save("B.bin")
    check("  another file changed after it: resumed", resumed(c.start()))
    c.kill()
    check("cut off, nothing saved: resumed", resumed(c.start()))
    c.save("SAVEDATA/A/D.BIN"); c.kill()
    r = c.start()
    check("cut off after a save: not resumed, the state in the slot", newer(r, "save_newer") and c.has(c.st, c.slot) == [False, True], r)
    c.save("SAVEDATA/A/D.BIN"); c.kill()
    check("  cut off again: from the save again, nothing to tell", silent(c.start()))
    c.quit()
    check("  and the end of that is resumed", resumed(c.start()) and c.has(c.slot) == [True])
    c.quit("STOP")
    check("  a clean end that is waited for: no .playing", c.has(c.st, c.mark) == [True, False])

    c = Card(tmp).played(); c.start(); c.save("SAVEDATA/A/NEW.BIN"); c.kill()
    for again in "", "  the next start, too":
        r = c.start(older="")
        check(again or "no free slot: not resumed, the state stays", newer(r, "save_newer_kept") and c.has(c.st) == [True], r)
        c.kill()
    c.start(older=""); c.quit()
    check("  the next Auto state sets it aside", c.has(c.st, c.st + ".kept", c.mark) == [True, True, False])
    c.start(older=""); os.unlink(c.st); c.save("B.bin"); c.kill()
    r = c.start()
    check("  the one set aside is older still: not resumed", silent(r) and c.has(c.st + ".kept") == [True], r)
    c.quit()

    c = Card(tmp).played(); c.start(); c.save("B.bin"); c.kill(); c.start(resume=False); c.kill()
    check("a start without resume in between forgets nothing", newer(c.start(), "save_newer"))
    c.quit()

    c = Card(tmp).played(); c.start()
    c.save("B.bin"); os.mkdir(c.st + ".tmp")
    got = c.quit("STOP"); os.rmdir(c.st + ".tmp")
    check("the exit state failed: .playing stays", "STATES\ton=0" in got and c.has(c.mark) == [True], got)
    check("  and the older one is not resumed", newer(c.start(), "save_newer"))
    c.quit()

    c = Card(tmp).played(); c.start(); c.save("B.bin")
    c.ask(f"SAVE\tpath={c.st}", "SAVED"); c.kill()
    check("saved to Auto while it plays, then cut off: resumed", resumed(c.start()))
    c.ask(f"SAVE\tpath={c.st}", "SAVED"); c.save("B.bin"); c.kill()
    check("  saved in the game after it: not resumed", newer(c.start(), "save_newer"))
    c.quit()

    c = Card(tmp).played(); c.start(); c.save("B.bin"); c.ask("PAUSE", "PAUSED")
    c.ask(f"SAVE\tpath={c.slot}", "SAVED")
    check("paused, a slot saved: .playing stays", c.has(c.mark) == [True])
    os.unlink(c.slot); c.ask(f"SAVE\tpath={c.st}", "SAVED")
    check("paused and saved to Auto, as for sleep: no .playing", c.has(c.mark) == [False])
    c.kill(); c.save("B.bin")
    check("  cut off there, another game saved: resumed", resumed(c.start()))
    c.ask("PAUSE", "PAUSED"); c.ask(f"SAVE\tpath={c.st}", "SAVED"); c.ask("RESUME", "RUNNING"); time.sleep(0.2)
    check("  back from it: .playing again", c.has(c.mark) == [True])
    c.save("B.bin"); c.kill()
    check("  and a save after that counts", newer(c.start(), "save_newer"))
    c.quit()

    c = Card(tmp).played(); c.start(); c.save("B.bin"); c.ask("STOP\tlazy=1", "EXIT")
    check("ended and started again at once, its state still being written: resumed", resumed(c.start()) and c.has(c.mark) == [True])
    c.quit()

    c = Card(tmp).played(); c.start(); os.rename(c.saves, c.saves + "-"); open(c.saves, "w").close(); c.kill()
    check("a save folder that cannot be read: resumed", resumed(c.start()))
    c.quit()
    c = Card(tmp).played(); c.start(); c.save("B.bin"); open(c.mark, "w").close(); c.kill()
    check("a .playing that cannot be read: resumed", resumed(c.start()) and os.path.getsize(c.mark) > 0)
    c.quit()

    c = Card(tmp).played(); c.start(STUBCORE_NOSTATE="1"); c.save("B.bin"); c.quit()
    check("a core with no states ran in between, and saved: not resumed", newer(c.start(), "save_newer"))
    c.quit()

    c = Card(tmp).played(); c.start(STUBCORE_SRAM="1"); c.quit(); c.start(STUBCORE_SRAM="1")
    open(c.saves + "/B.srm", "w").close(); open(c.saves + "/A.rtc", "w").close(); c.kill()
    check("Diatom's own save files are looked at by their contents only", resumed(c.start(STUBCORE_SRAM="1")))
    c.quit()

    c = Card(tmp); c.start(STUBCORE_NAME="PICO-8 (native)")
    check("native PICO-8: no .playing", c.has(c.mark) == [False])
    c.quit()

print("\n" + ("ALL PASS" if not fails else f"{len(fails)} FAILED: {fails}"))
sys.exit(1 if fails else 0)
