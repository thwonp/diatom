# SPDX-License-Identifier: MIT
"""A Diatom that starts itself again after a game: what the launcher may see (TortOS plorpos-0spp.60).

    python3 test/recycle.py BINARY STUBCORE SLOWEXIT

BINARY is built to recycle after every game. From the EXIT on, the lock /tmp/diatom.saving is held until the state is
on the card and the old connection is closed: a launcher that finds it free never sends a game into a process that is
about to go. And a SIGTERM during the write ends the process, state written, instead of starting a new one.
"""
import fcntl, os, signal, socket, subprocess, sys, tempfile, time

BIN, STUB, SLOW = (os.path.abspath(a) for a in sys.argv[1:4])
tmp  = tempfile.TemporaryDirectory(prefix="diatom-recycle-")
SOCK = f"/tmp/diatom-recycle-{os.getpid()}.sock"
ENV  = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy", LD_PRELOAD=SLOW)
fails = 0


def ck(ok, what):
    global fails
    print(("  ok    " if ok else "  FAIL  ") + what)
    fails += not ok


def held():
    try: fd = os.open("/tmp/diatom.saving", os.O_RDWR)
    except FileNotFoundError: return False
    try: fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB); return False
    except BlockingIOError: return True
    finally: os.close(fd)


def connect(limit=10):
    end = time.time() + limit
    while time.time() < end:
        c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try: c.connect(SOCK); return c
        except OSError: c.close(); time.sleep(0.02)
    raise RuntimeError("diatom never listened")


def until(c, word, limit=20):
    buf, end = b"", time.time() + limit
    c.settimeout(limit)
    while time.time() < end:
        d = c.recv(1) if word in (b"EXIT", b"ERROR") else c.recv(4096)   # by the byte: what follows stays unread
        if not d: return False
        buf += d
        if word in buf and buf.endswith(b"\n"): return True
    return False


def left_open():
    d = f"/proc/{p.pid}/fd"
    return sum(os.readlink(f"{d}/{n}") == "/dev/full" for n in os.listdir(d))


def closed(c):
    c.setblocking(False)
    try:
        while c.recv(4096): pass
        return True
    except BlockingIOError: return False
    except ConnectionResetError: return True


def play(c, state):
    c.sendall(f"RUN\tcore={STUB}\texit_state={state}\n".encode())
    if not until(c, b"RUNNING"): return False
    time.sleep(0.2)
    c.sendall(b"STOP\tlazy=1\n")
    return until(c, b"EXIT")


p = subprocess.Popen([BIN, "--socket", SOCK, "--save", tmp.name], env=ENV, stdout=subprocess.DEVNULL,
                     stderr=subprocess.DEVNULL)
try:
    for name in "quick", "slow":
        c, state = connect(), os.path.join(tmp.name, name + ".state")
        ck(play(c, state) and held(), f"{name} write: the lock is held at the EXIT")
        end = time.time() + 20
        while held() and time.time() < end: time.sleep(0.002)
        ck(os.path.exists(state) and closed(c), "  once it is free the state is on the card and the old connection closed")
        c = connect()
        ck(until(c, b"READY") and p.poll() is None and not held(), "  and the same process is ready again")
    rom = os.path.join(tmp.name, "refuse.bin")
    open(rom, "w").write("0")
    c.sendall(f"RUN\tcore={STUB}\trom={rom}\n".encode())
    ck(until(c, b"ERROR") and held(), "a game the core refuses: the lock is held at the ERROR")
    end = time.time() + 20
    while held() and time.time() < end: time.sleep(0.002)
    ck(closed(c), "  once it is free the old connection is closed")
    c = connect()
    ck(until(c, b"READY") and p.poll() is None and not held(), "  and the same process is ready again")
    ck(left_open() == 1, f"  after three restarts, a file left open is open once ({left_open()})")
    state = os.path.join(tmp.name, "slow-term.state")
    ck(play(c, state), "a game ends")
    time.sleep(0.7)                       # the socket is gone, the write is not over
    ck(held(), "  its write goes on")
    p.send_signal(signal.SIGTERM)
    try: rc = p.wait(20)
    except subprocess.TimeoutExpired: rc = None
    ck(rc == 0 and os.path.exists(state), f"  a SIGTERM now: the state is written, then it ends (rc {rc})")
finally:
    if p.poll() is None: p.kill()
    if os.path.exists(SOCK): os.unlink(SOCK)
sys.exit(1 if fails else 0)
