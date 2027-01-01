#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bezels (ADR-0055), against the stub core on the desktop port's 960x720. Made
images, no art and no ROMs. Reduced from iAbadia's test for his first version.

    python3 test/bezel.py
"""
import atexit, os, socket, struct, subprocess, sys, tempfile, time
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN, CORE = f"{ROOT}/build/desktop/diatom", f"{ROOT}/build/desktop/stubcore.so"
tmpd = tempfile.TemporaryDirectory(prefix="diatom-bezel-")
T = tmpd.name
ENV = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
           SDL_AUDIODRIVER="dummy", STUBCORE_ASPECT="1.1111111")
W, H = 960, 720
RED, BLUE, GREEN, WHITE = 0xDC0A14, 0x1E28E6, 0x00C800, 0xF0F0F0

fails = []
def check(name, got, want):
    ok = got == want
    print(("  ok   " if ok else "  FAIL ") + name + ("" if ok else f"\n         got  {got}\n         want {want}"))
    if not ok: fails.append(name)

def runs(color, n):
    out = []
    while n:
        k = min(n, 256)
        out.append((k - 1) << 24 | color)
        n -= k
    return struct.pack(f"<{len(out)}I", *out)

def bez(w, h, win, left=RED, right=BLUE, top=GREEN, bottom=WHITE, stripes=False):
    """A colour on each side of a black window, so that one turned, out of place or with red
    for blue shows. `stripes`: every other column of the left one black."""
    x, y, ww, wh = win
    l = runs(left, 1) + runs(0, 1)
    line = (l * (x // 2) if stripes else runs(left, x)) + runs(0, ww) + runs(right, w - x - ww)
    return (b"BEZ2" + struct.pack("<6I", w, h, *win) + runs(top, w * y) + line * wh
            + runs(bottom, w * (h - y - wh)))

def put(d, name, data):
    os.makedirs(f"{T}/{d}", exist_ok=True)
    with open(f"{T}/{d}/{name}", "wb") as f: f.write(data)
    return f"{T}/{d}"

# ---- what is on the screen -------------------------------------------------
def shot(mode, d, aspect="1.1111111"):
    """px(x, y) of a run, its return code and its log."""
    bmp = f"{T}/shot.bmp"
    r = subprocess.run([BIN, "--core", CORE, "--display", mode, "--frames", "5", "--shot", bmp, "--bezel", d],
                       env=dict(ENV, STUBCORE_ASPECT=aspect), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    b = open(bmp, "rb").read()
    at, pitch = struct.unpack_from("<I", b, 10)[0], (W * 3 + 3) & ~3
    # shot.c writes the top row first.
    def px(x, y): return int.from_bytes(b[at + y * pitch + x * 3:][:3], "little")
    return px, r.returncode, r.stdout.decode()

def around(px, x, y, w, h):
    """The pixels that touch the picture's four sides."""
    return px(x - 1, y), px(x + w, y + h - 1), px(x, y - 1), px(x + w - 1, y + h)

# Integer is 768x672+96+24 here: side bars. Aspect is 800x720, or 960x480 at 2:1: bars above and below.
none, rc, log = shot("integer", "")
check("none: black bars", (around(none, 96, 24, 768, 672), rc, "bezel:" in log), ((0,) * 4, 0, False))
for what, art in (("smaller", bez(420, 336, (40, 20, 340, 300))), ("larger", bez(2048, 1600, (200, 50, 1600, 1500))),
                  ("another shape of", bez(500, 2000, (50, 100, 400, 1800)))):
    px, rc, log = shot("integer", put("fit", "side.bez", art))
    check(f"{what} art: its window is the picture's place", (around(px, 96, 24, 768, 672), rc), ((RED, BLUE, GREEN, WHITE), 0))
    check("  and the picture is as without", [px(x, y) for x, y in ((96, 24), (863, 695), (480, 360))],
          [none(x, y) for x, y in ((96, 24), (863, 695), (480, 360))])
px = shot("integer", put("fit", "side.bez", bez(788, 672, (10, 0, 768, 672))))[0]
check("black beyond the art", (px(85, 300), px(86, 300), px(873, 300), px(874, 300), px(480, 23)), (0, RED, BLUE, 0, 0))
px = shot("integer", put("fit", "side.bez", bez(960 * 2, 672, (96 * 2, 0, 768 * 2, 672), left=WHITE, stripes=True)))[0]
check("shrinking averages", (px(0, 300), px(95, 300)), (0x787878, 0x787878))
px = shot("integer", put("fit", "side.bez", b"BEZ2" + struct.pack("<6I", 2, 2, 0, 0, 0, 0)
                         + b"".join(runs(c, 1) for c in (RED, BLUE, GREEN, WHITE))))[0]
check("no window: all of it behind the picture", (px(0, 0), px(959, 0), px(0, 719), px(959, 719)), (RED, BLUE, GREEN, WHITE))

# ---- which file ------------------------------------------------------------
def one(color, margin=20):
    return bez(400 + 2 * margin, 300 + 2 * margin, (margin, margin, 400, 300), *[color] * 4)
d = put("pick", "side.bez", one(RED, 47))        # 90 at 768/400, 94 at 2: bars of 96 and 80
put("pick", "side-narrow.bez", one(BLUE))
put("pick", "under.bez", one(GREEN))
put("pick", "art.bez", one(WHITE))
def left(mode, aspect="1.1111111"): return shot(mode, d, aspect)[0](95 if mode == "integer" else 79, 360)
def above(): return shot("aspect", d, "2")[0](480, 119)
check("bars at the sides: side", left("integer"), RED)
check("  too thin for it: side-narrow", left("aspect"), BLUE)
os.unlink(f"{d}/side-narrow.bez")
check("  and there is none: side", left("aspect"), RED)
check("bars above and below: under", above(), GREEN)
put("pick", "under.bez", one(GREEN, 90)); put("pick", "under-narrow.bez", one(BLUE))
check("  too thin for it: under-narrow", above(), BLUE)
for n in ("side", "under", "under-narrow"): os.unlink(f"{d}/{n}.bez")
check("neither: art", (left("integer"), above()), (WHITE, WHITE))
check("a tall picture, as an arcade game's: sides", shot("aspect", d, "0.75")[0](209, 360), WHITE)
px, rc, log = shot("stretch", d)
check("stretch: no bar, not a word", (rc, "bezel:" in log), (0, False))

# ---- refused ---------------------------------------------------------------
win = (40, 20, 320, 200)
ok = bez(400, 300, win)
def sized(*h): return b"BEZ2" + struct.pack("<6I", *h) + ok[28:]
for name, data in (("missing", None), ("empty", b""), ("only a header", ok[:28]), ("the old kind", b"BEZ1" + ok[4:]),
                   ("no size", sized(0, 300, *win)), ("too large", sized(2049, 300, *win)),
                   ("a window over the edge", sized(400, 300, 100, 20, 320, 200)),
                   ("one far over it", sized(400, 300, 0xffffffff, 20, 320, 200)),
                   ("cut short", ok[:-4]), ("cut inside a run", ok[:-2]), ("a run too many", ok + runs(RED, 1)),
                   ("a last run too long", ok[:-4] + runs(WHITE, 1) + runs(WHITE, 256)), ("stray bytes", ok + b"x")):
    d = put("bad", "side.bez", data or b"")
    if data is None: os.unlink(f"{d}/side.bez")
    px, rc, log = shot("integer", d)
    check(f"{name}: black bars, one line", (around(px, 96, 24, 768, 672), rc, log.count("bezel:")), ((0,) * 4, 0, 1))

good = put("gb", "side.bez", one(RED))
other = put("gbc", "side.bez", one(BLUE))

# ---- the launcher's side ---------------------------------------------------
LOG, SOCK = f"{T}/log", f"{T}/sock"
p = subprocess.Popen([BIN, "--socket", SOCK, "--save", T], env=ENV, stdout=open(LOG, "w"), stderr=subprocess.STDOUT)
atexit.register(p.kill)
for _ in range(100):
    if os.path.exists(SOCK): break
    time.sleep(0.05)
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect(SOCK); s.settimeout(20)
f = s.makefile("rb")

def send(m, verb):
    s.sendall((m + "\n").encode())
    while True:
        l = f.readline().decode()
        if not l: raise SystemExit("diatom went away")
        if l.split("\t")[0].strip() == verb: return l

seen = 0
def said():
    """What was put up since last time, from the log."""
    global seen
    with open(LOG) as g: ls = [l.split("bezel: ")[1].strip() for l in g if "bezel: " in l]
    new, seen = ls[seen:], len(ls)
    return [l.replace(T + "/", "").split(" in ")[0] for l in new]

INT, ASP = "gb/side.bez, round 768x672", "gb/side.bez, round 800x720"
send(f"RUN\tcore={CORE}\tmode=integer\tbezel={good}", "RUNNING")
check("RUN bezel=", said(), [INT])
send("PAUSE", "PAUSED")
check("SETBEZEL is answered with DISPLAY", "rect=768x672+96+24" in send(f"SETBEZEL\tpath={other}", "DISPLAY"), True)
check("another while paused", said(), ["gbc/side.bez, round 768x672"])
send(f"SETBEZEL\tpath={good}", "DISPLAY")
send("SETDISPLAY\tmode=aspect", "DISPLAY")
check("fitted again with the mode", said(), [INT, ASP])
send("DISPLAY", "DISPLAY")
check("nothing changed, nothing done", said(), [])
send("SETDISPLAY\tmode=stretch", "DISPLAY")
send("SETBEZEL\tpath=", "DISPLAY")
send("SETDISPLAY\tmode=aspect", "DISPLAY")
check("cleared stays cleared", said(), [])
send(f"SETBEZEL\tpath={good}", "DISPLAY")
check("and back", said(), [ASP])
send("RESUME", "RUNNING")
send("STOP", "EXIT")
send(f"RUN\tcore={CORE}\tmode=aspect", "RUNNING")
check("the next game starts with none", said(), [])
send(f"SETBEZEL\tpath={good}", "DISPLAY")
check("in play too, and read again", said(), [ASP])
s.sendall(b"QUIT\n")
check("quits cleanly", p.wait(20), 0)
sys.exit(f"{len(fails)} failed" if fails else 0)
