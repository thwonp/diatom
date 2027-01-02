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
    def px(x, y):
        i = at + y * pitch + x * 3
        return int.from_bytes(b[i:i + 3], "little")
    return px, r.returncode, r.stdout.decode()

def around(px, x, y, w, h):
    """The pixels that touch the picture's four sides."""
    return px(x - 1, y), px(x + w, y + h - 1), px(x, y - 1), px(x + w - 1, y + h)

# Integer is 768x672+96+24 here: side bars. Aspect is 800x720, or 960x480 at 2:1: bars above and below.
none, rc, log = shot("integer", "")
check("none: black bars", (around(none, 96, 24, 768, 672), rc, "bezel:" in log), ((0,) * 4, 0, False))
for what, art in (("smaller", bez(420, 336, (40, 20, 340, 300))), ("larger", bez(2048, 1600, (200, 50, 1600, 1500))),
                  ("another shape of", bez(500, 2000, (50, 100, 400, 1800)))):
    px, rc, log = shot("integer", put("fit", "art.bez", art))
    check(f"{what} art: its window is the picture's place", (around(px, 96, 24, 768, 672), rc), ((RED, BLUE, GREEN, WHITE), 0))
    check("  and the picture is as without", [px(x, y) for x, y in ((96, 24), (863, 695), (480, 360))],
          [none(x, y) for x, y in ((96, 24), (863, 695), (480, 360))])
px = shot("integer", put("fit", "art.bez", bez(788, 672, (10, 0, 768, 672))))[0]
check("black beyond the art", (px(85, 300), px(86, 300), px(873, 300), px(874, 300), px(480, 23)), (0, RED, BLUE, 0, 0))
px = shot("integer", put("fit", "art.bez", bez(960 * 2, 672, (96 * 2, 0, 768 * 2, 672), left=WHITE, stripes=True)))[0]
check("shrinking averages", (px(0, 300), px(95, 300)), (0x787878, 0x787878))
px = shot("integer", put("fit", "art.bez", b"BEZ2" + struct.pack("<6I", 2, 2, 0, 0, 0, 0)
                         + b"".join(runs(c, 1) for c in (RED, BLUE, GREEN, WHITE))))[0]
check("no window: all of it behind the picture", (px(0, 0), px(959, 0), px(0, 719), px(959, 719)), (RED, BLUE, GREEN, WHITE))

# ---- strips ----------------------------------------------------------------
def extent(px, x, y, w, h):
    """What is not black in there: x, y, w, h from its corner, None if nothing."""
    at = [(i, j) for j in range(h) for i in range(w) if px(x + i, y + j)]
    if not at: return None
    l, t = min(i for i, _ in at), min(j for _, j in at)
    return l, t, max(i for i, _ in at) + 1 - l, max(j for _, j in at) + 1 - t

def centred(name, px, bar, size, color):
    """In the middle of `bar` to within a pixel, and of this size."""
    e = extent(px, *bar)
    ok = e and all(abs(2 * e[i] + e[i + 2] - bar[i + 2]) <= 1 and abs(e[i + 2] - size[i]) <= 1 for i in (0, 1))
    mid = px(bar[0] + bar[2] // 2, bar[1] + bar[3] // 2)
    check(name, (bool(ok), mid) if ok else (e, mid), (True, color))

# Two strips, 40 and 20 thick, as long as the 300 window; the other way round for under.bez.
d = put("strip", "side.bez", bez(460, 300, (40, 0, 400, 300)))
put("strip", "under.bez", bez(300, 460, (0, 40, 300, 400)))
px = shot("integer", d)[0]                                       # bars of 96, 672 long
centred("side, thick bar: as the picture is scaled", px, (0, 24, 96, 672), (90, 672), RED)
centred("  the other strip by itself", px, (864, 24, 96, 672), (45, 672), BLUE)
check("  black above and below", extent(px, 0, 0, 960, 24), None)
px = shot("aspect", d, "1.3")[0]                                 # 936x720: bars of 12
centred("side, thin bar: as thick as the bar", px, (0, 0, 12, 720), (12, 90), RED)
centred("  the other", px, (948, 0, 12, 720), (12, 180), BLUE)
px = shot("aspect", d, "1.303")[0]                               # 938x720: bars of 11
check("side, a bar too thin for a logo is black", extent(px, 0, 0, 11, 720), None)
px = shot("aspect", d, "2")[0]                                   # 960x480: bars of 120
centred("under, thick bar", px, (0, 0, 960, 120), (900, 120), GREEN)
centred("  the other", px, (0, 600, 960, 120), (960, 64), WHITE)
px = shot("aspect", d, "1.401")[0]                               # 960x685: 17 above, 18 below
centred("under, uneven bars: above", px, (0, 0, 960, 17), (128, 17), GREEN)
centred("  below", px, (0, 702, 960, 18), (270, 18), WHITE)
# Longer than its window, ends in other colours: both must be there.
px = shot("integer", put("strip", "side.bez", bez(440, 400, (40, 50, 400, 300))))[0]
e = extent(px, 0, 0, 96, 720)
check("nothing is cut", (px(48, e[1]), px(48, e[1] + e[3] - 1), px(48, 360)), (GREEN, WHITE, RED))
px = shot("integer", put("strip", "side.bez", bez(420, 300, (0, 0, 400, 300))))[0]
check("no strip on one side: that bar is black", (extent(px, 0, 0, 96, 720), px(912, 360)), (None, BLUE))

# ---- which file ------------------------------------------------------------
def one(color):
    return bez(440, 340, (20, 20, 400, 300), *[color] * 4)
d = put("pick", "side.bez", one(RED))
put("pick", "under.bez", one(GREEN))
put("pick", "art.bez", one(WHITE))
def left(mode="integer"): return shot(mode, d)[0](48 if mode == "integer" else 40, 360)
def above(): return shot("aspect", d, "2")[0](480, 60)
check("bars at the sides: side", (left(), left("aspect")), (RED, RED))
check("bars above and below: under", above(), GREEN)
os.unlink(f"{d}/side.bez")
put("pick", "under.bez", b"bad")
check("missing or bad: art", (shot("integer", d)[0](95, 360), shot("aspect", d, "2")[0](480, 119)), (WHITE, WHITE))
check("a tall picture, as an arcade game's: sides", shot("aspect", d, "0.75")[0](209, 360), WHITE)
px, rc, log = shot("stretch", d)
check("stretch: no bar, not a word", (rc, "bezel:" in log), (0, False))

# ---- a DS's frame, 256x384 ---------------------------------------------------
def near(px, x, y, w, h):
    """What touches the picture, and nothing of it is in the bars."""
    return tuple(c for c, bar in zip(around(px, x, y, w, h), (x, x + w < W, y, y + h < H)) if bar)
def whole(px, x, y, w, h): return [px(x + i, y + j) for j in range(0, h, 3) for i in range(0, w, 3)]
ds = put("ds", "art.bez", bez(420, 320, (10, 10, 400, 300)))
ENV["STUBCORE_DS"] = "1"
# Single is 960x720 here, no bar. Focus is 768x576 and 192 wide at its right; no split on this port, so B is the
# frame whole. Overlay has bars with an Integer fill only, below.
for mode, box, sides in (("ds-topfocus", (0, 72, 960, 576), (GREEN, WHITE)), ("ds-bottomfocus", (0, 72, 960, 576), (GREEN, WHITE)),
                         ("ds-b", (240, 0, 480, 720), (RED, BLUE)), ("ds-a", (240, 0, 480, 720), (RED, BLUE)),
                         ("integer", (352, 168, 256, 384), (RED, BLUE, GREEN, WHITE)),
                         ("ds-top", (0, 0, 960, 720), ()), ("ds-topoverlay", (0, 0, 960, 720), ())):
    off, on = (shot(mode, x, "0.6666667")[0] for x in ("", ds))
    check(f"{mode}: the bars have the art", near(on, *box), sides)
    check("  and the screens are as without", whole(on, *box) == whole(off, *box), True)
    check("  which has black bars", near(off, *box), (0,) * len(sides))
small = shot("ds-topfocus", ds)[0]
check("focus: black beside the small screen", extent(small, 768, 72, 192, 431), None)
del ENV["STUBCORE_DS"]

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
    check(f"{name}: black bars, one line", (extent(px, 0, 0, 96, 720), rc, log.count("bezel:")), (None, 0, 1))

good = put("gb", "side.bez", one(RED))
other = put("gbc", "side.bez", one(BLUE))

# ---- the launcher's side ---------------------------------------------------
LOG, SOCK = f"{T}/log", f"{T}/sock"
def launch(**env):
    global p, s, f, seen
    seen = 0
    if os.path.exists(SOCK): os.unlink(SOCK)
    p = subprocess.Popen([BIN, "--socket", SOCK, "--save", T], env=dict(ENV, **env), stdout=open(LOG, "w"),
                         stderr=subprocess.STDOUT)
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

def said():
    """What was put up since last time, from the log."""
    global seen
    with open(LOG) as g: ls = [l.split("bezel: ")[1].strip() for l in g if "bezel: " in l]
    new, seen = ls[seen:], len(ls)
    return [l.replace(T + "/", "").split(" in ")[0] for l in new]

launch()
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

# ---- a DS's layouts in play ------------------------------------------------
# One Diatom, every layout in turn with the bezel on, then off: on the glass each time, from test/glass.c.
def glass():
    """px(x, y) of the next picture shown."""
    open(f"{T}/glass.want", "w").close()
    for _ in range(400):
        if not os.path.exists(f"{T}/glass.want"): break
        time.sleep(0.02)
    b = open(f"{T}/glass", "rb").read()
    def px(x, y):
        i = (y * W + x) * 3
        return int.from_bytes(b[i:i + 3], "big")
    return px
def bars(px, x, y, w, h): return [px(i, j) for j in range(0, H, 3) for i in range(0, W, 3)
                                  if not (x <= i < x + w and y <= j < y + h)]

FULL, FOCUS, INSET = (0, 0, 960, 720), (0, 72, 960, 576), (96, 72, 768, 576)
STEPS = (("mode=ds-topoverlay\tfill=aspect", FULL), ("mode=ds-topoverlay\tfill=integer", INSET),
         ("mode=ds-bottomoverlay", INSET), ("mode=ds-topfocus", FOCUS), ("mode=ds-bottomfocus", FOCUS),
         ("mode=ds-top", INSET), ("mode=ds-bottom", INSET), ("mode=ds-b", (240, 0, 480, 720)),
         ("mode=ds-bottomoverlay", INSET), ("mode=ds-bottomoverlay\tfill=stretch", FULL),
         ("mode=ds-topfocus\tfill=aspect", FOCUS))
DS = dict(STUBCORE_DS="1", STUBCORE_ASPECT="0.6666667", LD_PRELOAD=f"{ROOT}/build/desktop/glass.so", GLASS=f"{T}/glass")
launch(**DS)
send(f"RUN\tcore={CORE}\tmode=ds-topoverlay", "RUNNING")
def walk():
    got = []
    for m, box in STEPS:
        rect = send(f"SETDISPLAY\t{m}", "DISPLAY").split("\t")[3]
        got.append((rect, glass()))
    return got
off = walk()
check("off: nothing is fitted", said(), [])
send(f"SETBEZEL\tpath={ds}", "DISPLAY")
on = walk()
check("fitted once per box", said(), [f"ds/art.bez, round {w}x{h}" for w, h in
                                      ((960, 576), (768, 576), (960, 576), (768, 576), (480, 720), (768, 576), (960, 576))])
for (m, box), (r0, a), (r1, b) in zip(STEPS, off, on):
    m = m.replace("\t", " ")
    want = ((RED, BLUE) if box[0] else ()) + ((GREEN, WHITE) if box[1] else ())
    check(f"{m}: art in the bars, screens and rect= as without, and black without",
          (near(b, *box), set(bars(b, *box)) <= {RED, BLUE, GREEN, WHITE, 0}, whole(b, *box) == whole(a, *box), r1 == r0,
           any(bars(a, *box))), (want, True, True, True, False))
send("SETBEZEL\tpath=", "DISPLAY")
px = glass()
check("off again: as it was", [px(x, y) for y in range(0, H, 3) for x in range(0, W, 3)],
      [off[-1][1](x, y) for y in range(0, H, 3) for x in range(0, W, 3)])
s.sendall(b"QUIT\n"); p.wait(20)

# A game that sends no new frame gets the bars all the same, and loses none of its picture.
launch(**dict(DS, STUBCORE_DS="dupe"))
send(f"RUN\tcore={CORE}\tmode=ds-topfocus", "RUNNING")
time.sleep(1)
send(f"SETBEZEL\tpath={ds}", "DISPLAY")
px = glass()
check("no new frame: bars and screens", (near(px, *FOCUS), whole(px, *FOCUS) == whole(off[-1][1], *FOCUS)), ((GREEN, WHITE), True))
s.sendall(b"QUIT\n"); p.wait(20)
sys.exit(f"{len(fails)} failed" if fails else 0)
