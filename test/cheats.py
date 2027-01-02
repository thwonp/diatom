#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cheat codes, from the launcher's file to the core (TortOS plorpos-4a6l),
against the stub core, which writes down every call it gets.

    python3 test/cheats.py
"""
import atexit, os, socket, subprocess, sys, tempfile, time
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORE = f"{ROOT}/build/desktop/stubcore.so"
tmpd = tempfile.TemporaryDirectory(prefix="diatom-cheats-")
T = tmpd.name
LOG, SOCK, RAM = f"{T}/log", f"{T}/sock", f"{T}/ram"
ENV = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
           SDL_AUDIODRIVER="dummy", STUBCORE_CHEATLOG=LOG, STUBCORE_RAM=RAM, STUBCORE_MAP="1", STUBCORE_PSP=f"{T}/psp")
p = subprocess.Popen([f"{ROOT}/build/desktop/diatom", "--socket", SOCK, "--save", T],
                     env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
atexit.register(p.kill)
for _ in range(100):
    if os.path.exists(SOCK): break
    time.sleep(0.05)
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect(SOCK); s.settimeout(20)
buf = b""

def wait(*verbs):
    """The next line that starts with one of `verbs`."""
    global buf
    while True:
        while b"\n" in buf:
            l, buf = buf.split(b"\n", 1)
            l = l.decode()
            if l.split("\t")[0] in verbs: return l
        d = s.recv(65536)
        if not d: raise SystemExit("diatom went away")
        buf += d

def send(m, *verbs):
    s.sendall((m + "\n").encode())
    return wait(*verbs)

def calls():
    """What the core was asked since last time."""
    if not os.path.exists(LOG): return []
    with open(LOG) as f: got = f.read().splitlines()
    os.unlink(LOG)
    return got

fails = []
def check(name, got, want):
    ok = got == want
    print(("  ok   " if ok else "  FAIL ") + name + ("" if ok else f"\n         got  {got}\n         want {want}"))
    if not ok: fails.append(name)

def put(name, text):
    with open(f"{T}/{name}", "w", newline="") as f: f.write(text)
    return f"{T}/{name}"

rom = put("game.bin", "0" * 16)
two = put("two", "SXIOPO\r\n\n7E0DBF09\n")
A = ["clear", "0 1 SXIOPO", "1 1 7E0DBF09"]
state = f"{T}/state"

def run(extra=""):
    send(f"RUN\tcore={CORE}\trom={rom}{extra}", "RUNNING", "ERROR")
    send("CHEEVOS", "CHEEVOS")      # answered by the loop: the warmup is over
def stop(): send("STOP", "EXIT")

# With none on, the core is not spoken to about cheats, whatever happens.
run()
send(f"SAVE\tpath={state}", "SAVED", "ERROR")
send(f"LOAD\tpath={state}", "LOADED", "ERROR")
send("RESET", "RESETDONE")
send("SETDISC\tindex=1", "DISC")
check("an empty list is none", send("SETCHEATS\tpath=", "CHEATS", "ERROR"), "CHEATS\tcount=0")
stop()
check("no cheat on: no call at all", calls(), ["LOAD", "RESET", "UNLOAD"])

run(f"\tcheats={two}")
check("RUN gives the codes, CRLF and blank lines dropped", calls(), A)
send(f"LOAD\tpath={state}", "LOADED", "ERROR")
check("taken back before a state load and given again after", calls(), ["clear", "LOAD"] + A)
send("RESET", "RESETDONE")
check("and around a reset", calls(), ["clear", "RESET"] + A)
send("SETDISC\tindex=1", "DISC")
check("and around a disc change", calls(), ["clear"] + A)
send(f"LOAD\tpath={T}/nothing", "LOADED", "ERROR")
check("a load that fails leaves them on", calls(), ["clear"] + A)

long = "A" * 20000
check("a code longer than a protocol line",
      send("SETCHEATS\tpath=" + put("long", long + "\n"), "CHEATS", "ERROR"), "CHEATS\tcount=1")
check("replaces the list whole", calls(), ["clear", "clear", "0 1 " + long])
send("SETCHEATS\tpath=", "CHEATS", "ERROR")
check("the last one off clears the core", calls(), ["clear"])
send("RESET", "RESETDONE")
check("and it is left alone again", calls(), ["RESET"])
send(f"SETCHEATS\tpath={two}", "CHEATS", "ERROR"); calls()
got = send(f"SETCHEATS\tpath={T}/gone", "CHEATS", "ERROR").split("\t")[1]
check("a file that will not open says so, and none are on", (got, calls()),
      ("code=bad_cheats", ["clear"]))
send(f"SETCHEATS\tpath={two}", "CHEATS", "ERROR"); calls()
stop()
check("the core is cleared before the game is unloaded", calls(), ["clear", "UNLOAD"])

run("\tcheats=" + put("failing", "SXIOPO\nbad one\n7E0DBF09\nbad two\n"))
check("CHEATS says which codes the core turned off", send("CHEATS", "CHEATS", "ERROR"), "CHEATS\tcount=4\tfailed=1,3")
check("and so does the answer to a new list", send("SETCHEATS\tpath=" + put("f2", "bad\n"), "CHEATS", "ERROR"),
      "CHEATS\tcount=1\tfailed=0")
send("SETCHEATS\tpath=", "CHEATS", "ERROR")
check("none on, none failed", send("CHEATS", "CHEATS", "ERROR"), "CHEATS\tcount=0")
stop()
run("\tcheats=" + put("loops", "bad one\nSXIOPO\nbad loop\n"))
check("and which of them ran for too long", send("CHEATS", "CHEATS", "ERROR"), "CHEATS\tcount=3\tfailed=0,2\tstopped=2")
check("which it says again as the game ends", (send("STOP", "CHEATS", "EXIT"), wait("CHEATS", "EXIT")),
      ("CHEATS\tcount=3\tfailed=0,2\tstopped=2", "EXIT\treason=user"))
run("\tcheats=" + put("failing", "bad one\n"))
check("and nothing of an error that shows by itself", send("STOP", "CHEATS", "EXIT"), "EXIT\treason=user")
calls()

# The same resident core, the next game: nothing of the last one's.
run()
send("RESET", "RESETDONE")
stop()
check("nothing leaks into the next game", calls(), ["RESET", "UNLOAD"])

# In the menu too, where the launcher sends it from.
run()
send("PAUSE", "PAUSED")
check("while paused", send(f"SETCHEATS\tpath={two}", "CHEATS", "ERROR"), "CHEATS\tcount=2")
s.sendall(b"RESUME\n"); send("CHEEVOS", "CHEEVOS")
check("takes effect at once", calls(), A)
stop()
calls()

# Lines that write memory (plorpos-4k08.1). The core's map: its last 8 bytes
# first, then its first 8; the 16 before them are not the game's.
def ram(want):
    """The game's 16 bytes as a frame finds them, once they are `want` or a second is over."""
    for _ in range(50):
        with open(RAM) as f: got = f.read()
        if got == want: break
        time.sleep(0.02)
    return got
def poke(a, v, t=1): return f"@poke {t} 3 0 {a} {v} 1 1 0 0\n"
none, on = "00" * 16, "0000000000000000" + "2a00000000000000"
one = put("one", poke(0, 42) + poke(16, 9) + "@poke 1 9 0 0 1 1 1 0 0\n")
run()
check("memory: untouched with none on", ram(none), none)
got = send(f"SETCHEATS\tpath={one}", "CHEATS", "ERROR")
check("a line it cannot do is not counted", got, "CHEATS\tcount=2")
check("written into the core's first region, and nowhere past its last", ram(on), on)
calls()
send("RESET", "RESETDONE")
check("again after a reset", ram(on), on)
send(f"LOAD\tpath={state}", "LOADED", "ERROR")
check("again after a state load", ram(on), on)
check("and the core heard of no code", calls(), ["RESET", "LOAD"])
send("SETCHEATS\tpath=", "CHEATS", "ERROR"); send("RESET", "RESETDONE")
check("off is off", ram(none), none)
send("SETCHEATS\tpath=" + put("mix", "SXIOPO\n" + poke(0, 42)), "CHEATS", "ERROR")
check("beside a code of the core's own", (ram(on), calls()), (on, ["RESET", "clear", "0 1 SXIOPO"]))
stop()
run()
send("CHEEVOS", "CHEEVOS"); time.sleep(0.2)
check("and none of it in the next game", ram(none), none)
stop()
run(f"\tcheats={one}")
check("on from RUN", ram(on), on)
stop()
calls()

# A list that comes after the game has ended was that game's.
send("SETCHEATS\tpath=" + put("mix", "SXIOPO\n" + poke(0, 42)), "CHEATS", "ERROR")
run()
send("CHEEVOS", "CHEEVOS"); time.sleep(0.2)
check("one sent between games is in neither", (ram(none), calls()), (none, []))
stop()

# PPSSPP keeps its codes in a file and reads it back at each one, a line of its
# own longer every time: numbered from 0, only the last code is left.
put("psp", "")
run("\tcheats=" + put("three", "_L 0x1 0x1\n_L 0x2 0x2\n_L 0x3 0x3\n"))
time.sleep(0.2)
kept = ["head"]
for l in calls():
    if l == "clear": kept = ["head"]
    if l[:1].isdigit():
        i, code = int(l.split()[0]) + 1, l.split(" ", 2)[2]
        if i < len(kept): kept[i] = code
        else: kept.append(code)
        kept.insert(0, "head")
check("PPSSPP keeps every code", [k for k in kept if k != "head"], ["_L 0x1 0x1", "_L 0x2 0x2", "_L 0x3 0x3"])
stop()

# PPSSPP runs none of them until it has read its option as on, which it does
# when told that one has changed. Whatever is done in one pause, it is told.
def told(name, *msgs):
    run()
    send("PAUSE", "PAUSED"); calls()
    for m in msgs: send(m, "CHEATS", "LOADED", "RESETDONE", "ERROR")
    s.sendall(b"RESUME\n"); time.sleep(0.3)
    check(name, [l for l in calls() if l.startswith("option")], ["option enabled"])
    stop()
one, two = (f"SETCHEATS\tpath={put(*a)}" for a in (("p1", "_L 0x1 0x1\n"), ("p2", "_L 0x1 0x1\n_L 0x2 0x2\n")))
told("PPSSPP is told of its option", one)
told("also with a second cheat in the same pause", one, two)
told("also with a state load after it", one, f"LOAD\tpath={state}")
told("also with a reset after it", one, "RESET")
os.unlink(f"{T}/psp")
print("\n" + ("ALL PASS" if not fails else f"{len(fails)} FAILED: {fails}"))
sys.exit(1 if fails else 0)
