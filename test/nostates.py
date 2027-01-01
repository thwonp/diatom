# SPDX-License-Identifier: MIT
"""A core without save states, against the stub core (TortOS plorpos-prsg.3): native PICO-8 is one.

STATES on=0 goes out before each PAUSED, a save answers an error at once, the exit does not wait for one, a rewind does
not hold the picture, fast-forward works, and a core that ends by itself is an ordinary EXIT.

    python3 test/nostates.py
"""
import os, re, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = f"RUN\tcore={ROOT}/build/desktop/stubcore.so"
fails = []

def check(name, ok, detail=""):
    print(("  ok    " if ok else "  FAIL  ") + name + (f"   {detail}" if not ok else ""))
    if not ok: fails.append(name)

class Diatom:
    def __init__(self, tmp, **env):
        path, self.log = f"{tmp}/sock", f"{tmp}/log"
        if os.path.exists(path): os.unlink(path)
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy", **env)
        with open(self.log, "w") as f:
            self.p = subprocess.Popen([f"{ROOT}/build/desktop/diatom", "--socket", path, "--save", tmp], env=env,
                                      stdout=f, stderr=f)
        for _ in range(100):
            if os.path.exists(path): break
            time.sleep(0.05)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.connect(path); self.buf = b""
    def ask(self, m, want, secs=5):
        """Sends m; the lines up to the first that starts with `want`, or all that came in `secs`."""
        if m: self.s.sendall((m + "\n").encode())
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

def fps(log): return float(re.findall(r"frames in [\d.]+s = ([\d.]+) fps", open(log).read())[-1])

with tempfile.TemporaryDirectory(prefix="diatom-nostates-") as tmp:
    st, end, ram = f"{tmp}/game.state", f"{tmp}/end", f"{tmp}/ram"   # ram: written at every retro_run
    d = Diatom(tmp, STUBCORE_NOSTATE="1", STUBCORE_END=end, STUBCORE_FRAMES=ram)
    try:
        got = d.ask(f"{RUN}\tresume={st}\texit_state={st}", "RUNNING")
        check("it starts, with a state asked for too", got[-1:] == ["RUNNING"], got)
        time.sleep(0.3)
        for i in range(2):
            got = d.ask("PAUSE", "PAUSED")
            check("STATES on=0 right before PAUSED", got[-2:] == ["STATES\ton=0", "PAUSED"], got)
            got = d.ask(f"SAVE\tpath={st}", "ERROR")
            check("a save answers an error at once", got[-1:] == [f"ERROR\tcode=save_failed\tmsg={st}"], got)
            d.ask("RESUME", "RUNNING")
        d.ask("SETREWIND\ton=1", "REWIND"); time.sleep(0.5)
        t0 = os.stat(ram).st_mtime_ns; time.sleep(0.5)
        check("the game goes on while rewind is held", os.stat(ram).st_mtime_ns > t0)
        d.ask("SETREWIND\ton=0", "REWIND")
        got = d.ask("STOP", "EXIT")
        check("STOP ends it", got[-1:] == ["EXIT\treason=user"], got)
        log = open(d.log).read()
        check("and writes no state, which is no error", not os.path.exists(st) and "state: this core has none" in log
              and "no state" not in log, log[-2000:])
        d.ask(RUN, "RUNNING"); d.ask("SETSPEED\tspeed=4", "SPEED"); time.sleep(1.5); d.ask("STOP", "EXIT")
        check("fast-forward works", fps(d.log) > 120, fps(d.log))
        d.ask(f"{RUN}\texit_state={st}", "RUNNING"); time.sleep(0.3)
        open(end, "w").close()
        got = d.ask(None, "EXIT")
        check("a core that ends by itself: STOPPING, no state, EXIT", got[-3:] == ["STOPPING", "STATES\ton=0", "EXIT\treason=user"], got)
        os.unlink(end)
        check("and the next game runs", d.ask(RUN, "RUNNING")[-1:] == ["RUNNING"])
        time.sleep(0.3)
        check("  not ended by the last one's word", d.ask("PAUSE", "PAUSED")[-1:] == ["PAUSED"])
    finally: d.close()
    d = Diatom(tmp)
    try:
        d.ask(RUN, "RUNNING"); time.sleep(0.3)
        got = d.ask("PAUSE", "PAUSED")
        check("a core with states: not a word", got[-1:] == ["PAUSED"] and not any(l.startswith("STATES") for l in got), got)
        d.ask("STOP", "EXIT")
        got = d.ask(f"{RUN}\texit_state={st}", "RUNNING") and d.ask("STOP", "EXIT")
        check("  nor at the exit", os.path.exists(st) and not any(l.startswith("STATES") for l in got), got)
    finally: d.close()

    d = Diatom(tmp, STUBCORE_NAME="PICO-8 (native)")
    try:
        d.ask(RUN, "RUNNING")
        got = d.ask("SETREWINDSPEED\tevery=5", "REWINDSPEED")
        check("native PICO-8 with states: no rewind, asked for or not", got[-1:] == ["REWINDSPEED\tevery=0"], got)
        d.ask("STOP", "EXIT")
        check("  and nothing was captured", " 0 captures" in open(d.log).read())
    finally: d.close()

    # A core's text box (ADR-0053).
    box = f"{tmp}/box"
    def say(n):
        with open(box + "~", "w") as f: f.write(str(n))
        os.rename(box + "~", box)
    def keys():
        try:
            with open(box + ".keys") as f: return [k.split(":")[1] for k in f.read().split()]
        except FileNotFoundError: return []
    say(1)
    d = Diatom(tmp, STUBCORE_BOX=box)
    try:
        d.ask(RUN, "RUNNING"); time.sleep(0.3)
        got = d.ask("PAUSE", "PAUSED")
        check("a closed text box: a plain PAUSED", got[-1:] == ["PAUSED"] and "TEXTBOX\ton=0" not in got, got)
        d.ask("TYPE\ttext=x\tend=escape", None, 0.3)
        check("  text, but no Escape", keys() == ["120"], keys())
        d.ask("RESUME", "RUNNING"); os.unlink(box + ".keys")
        say(2)
        got = d.ask(None, "PAUSED")
        check("it opens: PAUSED for=text, unasked", got[-1:] == ["PAUSED\tfor=text"], got)
        d.ask("TYPE\ttext=aB =1\tend=return", None, 0.3)
        check("  TYPE: text and Return", keys() == ["97", "66", "32", "61", "49", "13"], keys())
        d.ask("RESUME", "RUNNING")
        check("  still open: no second pause", d.ask(None, "PAUSED", 1) == [])
        say(1); time.sleep(0.3); os.unlink(box + ".keys"); say(2)
        check("  opened again: again", d.ask(None, "PAUSED")[-1:] == ["PAUSED\tfor=text"])
        d.ask("TYPE\tend=escape", None, 0.3)
        check("  Escape while it is open", keys() == ["27"], keys())
        d.ask("RESUME", "RUNNING"); say(1); time.sleep(0.3); say(0); time.sleep(0.3)
        got = d.ask("PAUSE", "PAUSED")
        check("a core that cannot say: TEXTBOX on=0", got[-2:] == ["TEXTBOX\ton=0", "PAUSED"], got)
        # The menu asked for in the frame the box opens: first the one, then the other
        say(2); d.ask("RESUME", "RUNNING"); got = d.ask(None, "PAUSED")
        d.ask("PAUSE", None, 0.3)
        d.ask("STOP", "EXIT")
        check("  opened in a pause: told after it, and a STOP there ends the game", got[-1:] == ["PAUSED\tfor=text"], got)
    finally: d.close()

print("\n" + ("ALL PASS" if not fails else f"{len(fails)} FAILED: {fails}"))
sys.exit(1 if fails else 0)
