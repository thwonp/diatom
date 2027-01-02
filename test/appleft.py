# SPDX-License-Identifier: MIT
"""What Android's Diatom writes when the app is left (background_save, focus_save), against the stub core.

A core with states: the game's own save and one exit state, and SAVED. One without (native PICO-8 in Splore): the game's own
save and no SAVED, whether the launcher named an exit state or not, and STATES on=0 before the EXIT if it did (pdroid-0v3.10).

    python3 test/appleft.py STUBCORE DIATOM
"""
import os, socket, subprocess, sys, tempfile, time

STUB, BIN = map(os.path.abspath, sys.argv[1:3])
fails = []

def check(name, ok, detail=""):
    print(("  ok    " if ok else "  FAIL  ") + name + (f"   {detail}" if not ok else ""))
    if not ok: fails.append(name)

class Diatom:
    def __init__(self, tmp, battery=True, **env):
        self.tmp, path = tmp, f"{tmp}/sock"
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy", TMPDIR=tmp,
                   **({"STUBCORE_SRAM": "1"} if battery else {}), APP_UNFOCUSED=f"{tmp}/unfocused", APP_BACKGROUND=f"{tmp}/background", **env)
        if os.path.exists(path): os.unlink(path)
        with open(f"{tmp}/log", "w") as f:
            self.p = subprocess.Popen([BIN, "--socket", path, "--save", tmp], env=env, stdout=f, stderr=f)
        for _ in range(100):
            if os.path.exists(path): break
            time.sleep(0.05)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.connect(path); self.buf = b""
    def ask(self, m, want, secs=10):
        """Sends m; the lines up to the first that starts with `want`, or all that came in `secs`."""
        if m: self.s.sendall((m + "\n").encode())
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
    def file(self, name, there):
        if there: open(f"{self.tmp}/{name}", "w").close()
        else: os.unlink(f"{self.tmp}/{name}")
    def log(self): return open(f"{self.tmp}/log").read()
    def close(self): self.s.close(); self.p.kill(); self.p.wait()

def battery(tmp):
    """The .srm's first byte, which the stub's game moves on at its frame 30; None: no file."""
    f = [n for n in os.listdir(tmp) if n.endswith(".srm")]
    return open(f"{tmp}/{f[0]}", "rb").read(1)[0] if f else None

def run(title, states, named):
    print(title)
    with tempfile.TemporaryDirectory(prefix="diatom-appleft-") as tmp:
        st, rom = f"{tmp}/game.state", f"{tmp}/game.bin"
        open(rom, "w").write("x")
        d = Diatom(tmp, **({} if states else {"STUBCORE_NOSTATE": "1"}))
        saved = [f"SAVED\tpath={st}"] if states else []
        try:
            d.ask(f"RUN\tcore={STUB}\trom={rom}" + (f"\texit_state={st}" if named else ""), "RUNNING")
            time.sleep(1)
            check("nothing is on the card yet", battery(tmp) is None)
            d.file("background", True)
            got = d.ask(None, "PAUSED") + d.ask("FLUSH", "FLUSHED")
            check("to the background: it pauses" + (" and says SAVED" if states else ", no SAVED"),
                  [l for l in got if l.startswith(("PAUSED", "SAVED", "ERROR"))] == ["PAUSED\tfor=background"] + saved, got)
            check("the game's own save is written", battery(tmp) == 1, battery(tmp))
            check("a state is" + ("" if states else " not"), os.path.exists(st) == states)
            d.file("unfocused", True)
            for _ in range(3): got = d.ask("FLUSH", "FLUSHED")
            check("woken again without the focus: nothing more to save", got == ["FLUSHED"], got)
            d.file("unfocused", False)
            check("it goes on", d.ask("RESUME", "RUNNING")[-1:] == ["RUNNING"])
            time.sleep(5.2)                                 # focus_save's FOCUS_SAVE_US since the last one
            d.file("unfocused", True); time.sleep(0.3)      # the game plays on
            check("the focus lost while playing: " + ("saved behind it" if states else "no state"),
                  ("focus lost, saving behind the game" in d.log()) == states)
            got = d.ask("PAUSE", "PAUSED") + d.ask("FLUSH", "FLUSHED")
            check("a pause without the focus" + (" saves again" if states else ": no SAVED"),
                  [l for l in got if l.startswith("SAVED")] == saved, got)
            got = d.ask("STOP", "EXIT")
            check("and it ends", got[-1:] == ["EXIT\treason=user"] and ("STATES\ton=0" in got) == (named and not states), got)
            check("no error about states", "state: core reports no state" not in d.log() and "state: serialize failed" not in d.log())
        finally: d.close()

def cut():
    """Cut off in play (save.c): when .playing is there, and which state it says is older than a save. A core that writes its own."""
    print("cut off in play")
    with tempfile.TemporaryDirectory(prefix="diatom-appleft-") as tmp:
        st, slot, rom, saves = f"{tmp}/game.state", f"{tmp}/game.1.state", f"{tmp}/game.bin", f"{tmp}/saves"
        mark, t = st + ".playing", [1000000000]
        def save(date=None, text=None, size=100, name="A1.bin"):
            t[0] += 10
            with open(f"{saves}/{name}", "w") as f: f.write(f"{text or t[0]}".ljust(size))
            os.utime(f"{saves}/{name}", (date or t[0], date or t[0]))
        def start(st=st):
            d = Diatom(tmp, battery=False)
            d.got = d.ask(f"RUN\tcore={STUB}\trom={rom}\tsave={saves}\texit_state={st}\tresume={st}\tolder={slot}", "RUNNING")
            time.sleep(0.3)
            return d
        def came(d): return "state: restored" in d.log(), any(l.startswith("NOTICE\tcode=save_newer\t") for l in d.got)
        def unfocus(d):
            d.file("unfocused", True); time.sleep(0.5)
            return "saving behind the game" in d.log()
        def left(d): d.file("background", True); return d.ask(None, "SAVED")[-1:] == [f"SAVED\tpath={st}"]
        os.mkdir(saves); open(rom, "w").write("x"); save()
        d = start()
        check("in play: .playing", os.path.exists(mark))
        check("to the background: none", left(d) and not os.path.exists(mark))
        save(); d.close(); d = start()
        check("  ended there, another game saved: resumed", came(d) == (True, False), d.got)
        left(d); d.ask("RESUME", "RUNNING"); time.sleep(0.3)
        check("back from it: .playing", os.path.exists(mark))
        d.close(); d = start()
        check("  cut off before any save: resumed", came(d) == (True, False), d.got)
        left(d); d.ask("RESUME", "RUNNING"); time.sleep(0.3); save(); d.close(); d = start()
        check("  cut off after one: not resumed, and said", came(d) == (False, True) and os.path.exists(slot), d.got)
        os.unlink(slot)
        time.sleep(5); save(); was = open(mark).read()          # focus_save's FOCUS_SAVE_US since the start
        check("the focus lost: a state, and .playing again", unfocus(d) and open(mark).read() != was)
        d.close(); d.file("unfocused", False); d = start()
        check("  cut off then: resumed", came(d) == (True, False), d.got)
        time.sleep(5); unfocus(d); save(); d.close(); d.file("unfocused", False); d = start()
        check("  cut off after a save: not resumed, and said", came(d) == (False, True), d.got)
        os.unlink(slot)
        # What a rename does to a date there: a new save with the old one's, and an old save with another.
        save(date=5, text="old"); save(size=100000, name="big"); left(d); d.ask("RESUME", "RUNNING"); time.sleep(0.3)
        save(date=9, text="old"); d.close(); d = start()
        check("only a small file's date changed: resumed", came(d) == (True, False), d.got)
        save(date=9, text="new"); d.close(); d = start()
        check("only its contents: not resumed", came(d) == (False, True), d.got)
        os.unlink(slot); left(d); d.ask("RESUME", "RUNNING"); time.sleep(0.3); save(size=100000, name="big"); d.close(); d = start()
        check("a big file, by its date: not resumed", came(d) == (False, True), d.got)
        os.unlink(slot)
        time.sleep(5); save(); os.mkdir(st + ".tmp"); was = open(mark).read()
        check("the focus lost and the state not written: .playing as it was", unfocus(d) and open(mark).read() == was)
        check("  and the launcher is told", open(f"{tmp}/diatom.notsaved").read() == f"state error {st}\n")
        os.rmdir(st + ".tmp"); d.file("unfocused", False); left(d)
        check("  written after all: no more", not os.path.exists(f"{tmp}/diatom.notsaved"))
        d.ask("STOP", "EXIT")
        check("ended from the background: none", not os.path.exists(mark) and os.path.exists(st))
        d.close(); d = start(); d.ask("PAUSE", "PAUSED"); d.file("unfocused", True); d.ask("FLUSH", "SAVED")
        check("the focus lost in the menu: none", not os.path.exists(mark))
        d.file("unfocused", False); d.ask("RESUME", "RUNNING"); time.sleep(0.3)
        check("  the menu closed: .playing", os.path.exists(mark))
        d.close(); d = start(f"{tmp}/other.state"); save(); left(d); d.close(); d = start()
        check("cut off, another game played and saved: resumed", came(d) == (True, False), d.got)
        save(); d.close(); d = start(f"{tmp}/other.state"); save(); left(d); d.close(); d = start()
        check("  cut off after a save, and the same: not resumed", came(d) == (False, True), d.got)
        d.p.terminate(); d.p.wait()
        check("told to end by the system, in play: none", not os.path.exists(mark))
        d.close()

def late():
    """The .srm fails where the state after it is written, and gets to the card later: the state has that save (pdroid-ru5.10)."""
    print("the save written after the state that has it")
    with tempfile.TemporaryDirectory(prefix="diatom-appleft-") as tmp:
        st, slot, rom, srm = f"{tmp}/game.state", f"{tmp}/game.1.state", f"{tmp}/game.bin", f"{tmp}/game.srm"
        open(rom, "w").write("x")
        def start():
            d = Diatom(tmp)
            d.got = d.ask(f"RUN\tcore={STUB}\trom={rom}\texit_state={st}\tresume={st}\tolder={slot}", "RUNNING")
            d.ask("RESET", "RESETDONE"); time.sleep(1)      # past frame 30: the .srm's byte, and one
            return d
        def came(d): return "state: restored" in d.log(), any(l.startswith("NOTICE\tcode=save_newer\t") for l in d.got)
        def left(d, was):
            os.mkdir(srm + ".tmp"); d.file("background", True)
            got = d.ask(None, "SAVED")[-1:]
            os.rmdir(srm + ".tmp")
            return got == [f"SAVED\tpath={st}"] and battery(tmp) == was
        d = start()
        check("no .srm yet: the state is written, it is not", left(d, None))
        d.ask("STOP", "EXIT"); d.close()
        check("  it is at the exit", battery(tmp) == 1)
        d = start()
        check("  resumed", came(d) == (True, False), d.got)
        check("an older .srm: the same", left(d, 1))
        d.close(); d = start()
        check("  ended there, the older one still on the card: resumed", came(d) == (True, False), d.got)
        left(d, 1); d.ask("FLUSH", "FLUSHED"); d.close()
        check("  written by a FLUSH, then ended", battery(tmp) == 2)
        d = start()
        check("  resumed", came(d) == (True, False), d.got)
        left(d, 2); d.ask("STOP", "EXIT"); d.close()
        with open(srm, "r+b") as f: f.write(b"\x09")
        d = start()
        check("  another save since: not resumed, and said", came(d) == (False, True) and os.path.exists(slot), d.got)
        d.close()

run("a core with states", True, True)
run("a core without, an exit state named, as the launcher does", False, True)
run("a core without, none named", False, False)
cut()
late()
print("\n" + ("ALL PASS" if not fails else f"{len(fails)} FAILED: {fails}"))
sys.exit(1 if fails else 0)
