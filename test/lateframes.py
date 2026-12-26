# SPDX-License-Identifier: MIT
"""Pictures left out for being late, and the pace of calls that cover several frames (TortOS plorpos-0spp.63, plorpos-5usn).

    python3 test/lateframes.py stubcore.so diatom [diatom built as a paced port] [--locked diatom locked to its panel]

The stub core plays a slow game (STUBCORE_BUSY_MS a call) or one with frame skip on (STUBCORE_CALL frames a call), once
under its own name and once as PPSSPP. PPSSPP has no picture left out, and its game never runs faster than it should, in
play, without a sound device and in fast-forward. Any other core is treated as before.

Locked to its panel, Diatom runs the core once more after a slip and tells it that run is late. It has to take that back:
DSperate drew nothing any more, and Advance Wars DS stood still after a state load (pdroid-e3k.41).
"""
import os, re, socket, subprocess, sys, tempfile, time

FRAME = 1 / 59.7275        # the stub core's
fails = []

def check(name, ok, detail=""):
    print(("  ok    " if ok else "  FAIL  ") + name + (f"   {detail}" if detail else ""))
    if not ok: fails.append(name)

def env(name, busy, call, audio="dummy"):
    return dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER=audio,
                STUBCORE_NAME=name, STUBCORE_BUSY_MS=str(busy), STUBCORE_CALL=str(call))

def figures(out, call):
    call = 1 if isinstance(call, str) else call
    n, secs = re.search(r"(\d+) frames in ([\d.]+)s", out).groups()
    g = lambda p: int(m.group(1)) if (m := re.search(p, out)) else 0
    return dict(speed=int(n) * call * FRAME / float(secs), left_out=g(r"(\d+) frame\(s\) not presented"),
                resyncs=g(r"(\d+) resync"), dropped=g(r"audio dropped (\d+)"), lowest=g(r"audio queued min (\d+)"))

def play(binary, name, busy, call, frames, audio="dummy"):
    r = subprocess.run([binary, "--core", stub, "--frames", str(frames), "--save", save.name],
                       env=env(name, busy, call, audio), capture_output=True, text=True, timeout=60)
    return figures(r.stdout, call)

def fast_forward(binary, call, speed, secs, option=""):
    """The speed of the game under SETSPEED, by the frames the summary counts."""
    path = f"{save.name}/s"
    p = subprocess.Popen([binary, "--socket", path, "--save", save.name], env=env("PPSSPP", 0, call),
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    try:
        for _ in range(100):
            if os.path.exists(path): break
            time.sleep(0.05)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect(path); s.settimeout(5)
        if option: s.sendall(f"SETOPT\t{option}\n".encode())
        s.sendall(f"RUN\tcore={os.path.abspath(stub)}\n".encode())
        got = b""
        while b"RUNNING" not in got: got += s.recv(65536)
        s.sendall(f"SETSPEED\tspeed={speed}\n".encode())
        time.sleep(secs)
        s.sendall(b"STOP\n")
        while b"EXIT" not in got: got += s.recv(65536)
        s.sendall(b"QUIT\n"); s.close()
        return figures(p.communicate(timeout=10)[0], call)
    finally:
        p.kill()
        if os.path.exists(path): os.unlink(path)

stub, save = sys.argv[1], tempfile.TemporaryDirectory(prefix="diatom-late-")
say = lambda r: " ".join(f"{k} {v:.3f}" if k == "speed" else f"{k} {v}" for k, v in r.items())
rest = sys.argv[2:]
locked = rest.pop(rest.index("--locked") + 1) if "--locked" in rest else None
for binary in (b for b in rest if b != "--locked"):
    print(binary)
    r = play(binary, "slow", 30, 1, 100)
    check("any other core, 30 ms a frame: pictures left out, as before", r["left_out"] > 50, say(r))
    r = play(binary, "PPSSPP", 30, 1, 100)
    check("PPSSPP: every picture shown", r["left_out"] == 0, say(r))
    r = play(binary, "PPSSPP", 2, 1, 240)
    check("PPSSPP at full speed, a frame a call: full speed", r["left_out"] == 0 and 0.985 < r["speed"] < 1.01, say(r))
    r = play(binary, "PPSSPP", 2, "uneven", 480)
    check("a frame a call, its sound uneven: full speed", r["left_out"] == 0 and 0.985 < r["speed"] < 1.02, say(r))
    for call in (2, 4):
        r = play(binary, "PPSSPP", 4 * call, call, 360 // call)
        check(f"{call} frames a call: every picture shown, full speed, no more, sound whole",
              r["left_out"] == 0 and 0.97 < r["speed"] < 1.025 and r["dropped"] == 0 and r["lowest"] > 0, say(r))
    r = play(binary, "PPSSPP", 8, "still", 200)
    check("six frames a call, then two: a full queue stays full", r["dropped"] == 0 and r["lowest"] > 2400, say(r))
    r = play(binary, "PPSSPP", 0, 3, 100, audio="none")
    check("3 frames a call and no sound device: the clock holds it", 0.97 < r["speed"] < 1.06, say(r))
    r = fast_forward(binary, 2, 2, 3)
    check("2 frames a call in 2x fast-forward: 2x", 1.85 < r["speed"] < 2.1, say(r))
    r = fast_forward(binary, "option", 2, 3, "key=ppsspp_frameskip\tvalue=1")
    check("frame skip on, 2x fast-forward: off meanwhile, so 2x", 1.8 < r["speed"] < 2.1, say(r))

if locked:
    print(locked)
    r = subprocess.run([locked, "--core", stub, "--frames", "480", "--save", save.name],
                       env=dict(env("diatom-stub", 0, 1), STUBCORE_LATE="1"), capture_output=True, text=True, timeout=60)
    m = re.search(r"told late in (\d+) of (\d+) calls, (\d+) in a row", r.stderr)
    told, calls, row = map(int, m.groups()) if m else (0, 0, 0)
    check("locked: told late for a catch-up run, and for that one alone", told > 0 and row == 1, m.group(0) if m else r.stderr[-300:])

print("PASS" if not fails else f"{len(fails)} FAILED")
sys.exit(1 if fails else 0)
