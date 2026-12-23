# SPDX-License-Identifier: MIT
"""Does the state plane answer on the wire?

ADR-0020 defines a state as three things - a query verb, a write verb, and the
query verb repeated unsolicited when Diatom changes it. Every part of that is a
promise to a launcher in another repository, and none of it is visible to a
compiler: a verb can be added to the enum, parsed, dispatched, and still never
reach a socket because one branch returns early.

So this speaks the protocol. It starts Diatom with no core and no ROM - the
resident, idle state a launcher connects to first - and asks.

Audio output (ADR-0029) is what it covers today, because that state's whole
point is a device that can FAIL, and the failure has to arrive as an answer
rather than as an error or a silence. The others predate this file; add them
here when one of them next needs changing.

Fast and offline: no core, no ROM, no frames, about a second. It skips rather
than builds when there is no binary, so `make check` keeps costing nothing.
"""
import os, socket, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN  = f"{ROOT}/build/desktop/diatom"
# Short, because a Unix socket path is capped near 104 bytes and a scratch
# directory blows straight through it. The failure is "socket path too long",
# which reads like a bug in the thing under test.
SOCK = f"/tmp/diatom-proto-check-{os.getpid()}.sock"   # two worktrees may run this at once
ENV  = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
            SDL_AUDIODRIVER="dummy")

fails = []
def ck(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok: fails.append(what)


class Diatom:
    def __enter__(self):
        if os.path.exists(SOCK): os.unlink(SOCK)
        self.p = subprocess.Popen([BIN, "--socket", SOCK], env=ENV,
                                  stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        for _ in range(100):
            if os.path.exists(SOCK): break
            time.sleep(0.05)
        else:
            raise RuntimeError("diatom never listened")
        self.c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.c.connect(SOCK)
        self.c.settimeout(2.0)
        self.buf = b""
        return self

    def __exit__(self, *a):
        self.c.close()
        self.p.terminate()
        self.p.wait()
        if os.path.exists(SOCK): os.unlink(SOCK)

    def send(self, line):
        self.c.sendall(line.encode() + b"\n")

    def line(self, prefix=None):
        """The next line, or the next one starting with `prefix`.

        Filtering matters: these are a shared channel and an unsolicited event
        may land between a question and its answer, which is the plane working
        rather than a fault."""
        deadline = time.time() + 2.0
        while time.time() < deadline:
            while b"\n" in self.buf:
                l, self.buf = self.buf.split(b"\n", 1)
                l = l.decode()
                if prefix is None or l.startswith(prefix): return l
            try:
                d = self.c.recv(4096)
            except socket.timeout:
                break
            if not d: break
            self.buf += d
        return None


def main():
    if not os.path.exists(BIN):
        print(f"  skip  protocol: no {os.path.relpath(BIN, ROOT)}; run make first")
        return 0

    with Diatom() as d:
        ready = d.line("READY")
        print(f"  READY: {ready}")
        ck(ready is not None and "proto=7" in ready,
           "READY announces proto=7, so a launcher knows disc swapping exists")

        # Query. Empty is a real value - the port's default device - and the
        # launcher has to be able to tell it from "no answer".
        d.send("AUDIO")
        r = d.line("AUDIO")
        ck(r == "AUDIO\tdevice=", "AUDIO answers, and the default reads as empty")

        # The write, refused by the hardware. ADR-0029: it falls back and
        # reports where the sound IS, and it is never an error, because a
        # launcher treating it as one is what killed the resident emulator.
        d.send("SETAUDIO\tdevice=no such sink anywhere")
        r = d.line()
        ck(r == "AUDIO\tdevice=",
           "a sink that will not open answers with where it actually landed")
        ck(r is not None and not r.startswith("ERROR"),
           "and never with an ERROR")

        d.send("SETAUDIO\tdevice=")
        ck(d.line("AUDIO") == "AUDIO\tdevice=", "an empty device means the default")

        # Idempotent. A write on the state plane re-states as often as a
        # launcher likes, and re-stating the CURRENT device must not close and
        # reopen a working sink - that drops whatever is queued and costs a
        # fresh stream setup. Measured 2026-09-05: a launcher flapping between
        # two routes reopened the device nine times in one game and dropped
        # 407236 audio frames. (That the queue survives is a port-level
        # property this cannot see; here it only has to keep answering.)
        d.send("SETAUDIO\tdevice=")
        r = d.line()
        ck(r == "AUDIO\tdevice=", "re-stating the same device answers the same")
        ck(r is not None and not r.startswith("ERROR"), "and is not an error")

        # Quiet, ADR-0032: the launcher's to set and nobody else's, so it
        # starts off, says what it was set to, and a value that is not "1"
        # lets the game be heard rather than holding it silent.
        d.send("QUIET")
        ck(d.line("QUIET") == "QUIET\ton=0", "QUIET answers, off before anyone sets it")
        d.send("SETQUIET\ton=1")
        ck(d.line("QUIET") == "QUIET\ton=1", "SETQUIET answers with the new state")
        d.send("QUIET")
        ck(d.line("QUIET") == "QUIET\ton=1", "and still holds it on the next ask")
        d.send("SETQUIET\ton=true")
        ck(d.line("QUIET") == "QUIET\ton=0", "a value that is not 1 releases it")

        # ADR-0009's forward-compatibility promise, which is what lets a verb
        # be added at all. If this ever fails, adding one stops being safe.
        # Rewind speed (plorpos-gkd.40): the capture cadence, 0 = off.
        d.send("REWINDSPEED")
        r = d.line("REWINDSPEED")
        ck(r is not None and r.startswith("REWINDSPEED\tevery="),
           "REWINDSPEED answers with the build's default")
        d.send("SETREWINDSPEED\tevery=3")
        ck(d.line("REWINDSPEED") == "REWINDSPEED\tevery=3",
           "SETREWINDSPEED answers with the new speed")
        d.send("SETREWINDSPEED\tevery=0")
        ck(d.line("REWINDSPEED") == "REWINDSPEED\tevery=0", "0 turns rewind off")
        d.send("SETREWINDSPEED")
        ck((d.line() or "").startswith("ERROR\tcode=bad_rewindspeed"),
           "a bare SETREWINDSPEED is refused, not read as off")
        ck(d.line("REWINDSPEED") == "REWINDSPEED\tevery=0",
           "and the answer still says what holds")
        d.send("SETREWINDSPEED\tevery=999")
        ck((d.line() or "").startswith("ERROR"), "an out-of-range speed is refused")
        ck(d.line("REWINDSPEED") == "REWINDSPEED\tevery=0", "leaving the speed as it was")

        # Fast-forward hotkey speed (plorpos-pyz.5): 2..max, 4 by default.
        d.send("FFSPEED")
        ck(d.line("FFSPEED") == "FFSPEED\tspeed=4", "FFSPEED answers with the default 4")
        d.send("SETFFSPEED\tspeed=8")
        ck(d.line("FFSPEED") == "FFSPEED\tspeed=8", "SETFFSPEED answers with the new speed")
        d.send("SETFFSPEED\tspeed=1")
        ck((d.line() or "").startswith("ERROR\tcode=bad_ffspeed"), "1 is not a fast-forward speed")
        ck(d.line("FFSPEED") == "FFSPEED\tspeed=8", "and the speed stays")
        d.send("SETFFSPEED")
        ck((d.line() or "").startswith("ERROR\tcode=bad_ffspeed"), "a bare SETFFSPEED is refused")
        ck(d.line("FFSPEED") == "FFSPEED\tspeed=8", "leaving the speed as it was")

        # Hotkeys (ADR-0035): L1/R1/A/B bind too since plorpos-gkd.22 retired
        # the fixed display chord. The modifier is chosen, MENU by default
        # (plorpos-gkd.43.1, ADR-0038).
        d.send("HOTKEYS")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=\tmodifier=menu",
           "no bindings, and MENU is the default modifier")
        spec = "l1:ff,r1:rewind,a:savestate,b:loadstate,x:screenshot"
        want = "HOTKEYS\thotkeys=" + spec + "\tmodifier=menu"
        d.send("SETHOTKEYS\thotkeys=" + spec)
        ck(d.line("HOTKEYS") == want,
           "every action and every new button binds; no modifier field keeps MENU")
        d.send("SETHOTKEYS\thotkeys=l2:rewind,r2:rewind")
        ck((d.line() or "").startswith("ERROR"), "one action on two buttons is refused")
        ck(d.line("HOTKEYS") == want, "leaving the bindings as they were")
        # START binds with the modifier only (plorpos-f9jd): alone it is the
        # game's pause, which a direct binding would hide.
        d.send("SETHOTKEYS\thotkeys=d.start:rewind")
        ck((d.line() or "").startswith("ERROR"), "a direct START is not bindable")
        ck(d.line("HOTKEYS") == want, "and nothing changed")
        d.send("SETHOTKEYS\thotkeys=start:rewind")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=start:rewind\tmodifier=menu",
           "START binds with the modifier")
        d.send("SETHOTKEYS\thotkeys=" + spec)
        ck(d.line("HOTKEYS") == want, "and the old set binds back")
        # display and filter were actions until plorpos-gkd.73. A spec saved
        # before that still binds everything else in it, even a full set.
        for old, why in (("sright:ff,sleft:rewind,x:display,a:filter",
                          "a saved spec with display and filter keeps its other bindings"),
                         ("y:filter,l1:ff,r1:rewind,a:savestate,b:loadstate,x:screenshot",
                          "a full set plus a retired entry is still a full set")):
            d.send("SETHOTKEYS\thotkeys=" + old)
            ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + old + "\tmodifier=menu", why)
        d.send("SETHOTKEYS\thotkeys=x:ff,a:sharpen")
        ck((d.line() or "").startswith("ERROR"), "any other unknown action is still refused")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + old + "\tmodifier=menu",
           "leaving the bindings as they were")
        # Direct triggers and directions (plorpos-gkd.43.2, ADR-0039).
        spec = "d.x:ff,x:rewind,sright:savestate,up:loadstate"
        want = "HOTKEYS\thotkeys=" + spec + "\tmodifier=menu"
        d.send("SETHOTKEYS\thotkeys=" + spec)
        ck(d.line("HOTKEYS") == want,
           "a button holds a direct and a modifier binding; directions bind with the modifier")
        for bad, why in (("d.up:ff", "a direct d-pad direction is refused"),
                         ("d.sleft:ff", "a direct stick direction is refused"),
                         ("x:ff,x:rewind", "one trigger twice on the modifier layer is refused"),
                         ("d.x:ff,d.x:rewind", "one trigger twice on the direct layer is refused"),
                         ("d.x:ff,x:ff", "one action on two layers is refused"),
                         ("d.select:ff", "SELECT is not a direct trigger either")):
            d.send("SETHOTKEYS\thotkeys=" + bad)
            ck((d.line() or "").startswith("ERROR"), why)
            ck(d.line("HOTKEYS") == want, "leaving the bindings as they were")
        d.send("SETHOTKEYS\thotkeys=x:ff\tmodifier=select")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=x:ff\tmodifier=select",
           "the modifier can be chosen with the bindings")
        d.send("SETHOTKEYS\thotkeys=y:ff\tmodifier=start")
        ck((d.line() or "").startswith("ERROR"), "START is not a modifier")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=x:ff\tmodifier=select",
           "and a refused modifier leaves the bindings alone too")
        d.send("SETHOTKEYS\thotkeys=d.start:ff\tmodifier=l3")
        ck((d.line() or "").startswith("ERROR"), "a bad binding with a good modifier is refused")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=x:ff\tmodifier=select",
           "without taking the modifier")
        d.send("SETHOTKEYS\thotkeys=x:ff\tmodifier=home")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=x:ff\tmodifier=home",
           "the GKD's Home is a modifier choice")
        # The right stick (plorpos-pky.17, ADR-0044): its directions bind on
        # either layer. R3 is no longer a modifier but a trigger of its own
        # (TortOS plorpos-6ei.6).
        spec = "d.rsup:ff,rsdown:rewind,d.rsleft:savestate,rsright:loadstate"
        d.send("SETHOTKEYS\thotkeys=" + spec + "\tmodifier=r3")
        ck((d.line() or "").startswith("ERROR"), "R3 is not a modifier")
        d.line("HOTKEYS")
        d.send("SETHOTKEYS\thotkeys=" + spec + ",d.r3:stylus\tmodifier=menu")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + spec + ",d.r3:stylus\tmodifier=menu",
           "the right stick binds direct and with the modifier; R3 binds alone")
        # Each binding its own modifier (TortOS plorpos-6ei.6).
        spec = "l3+a:ff,menu+a:rewind,select+x:savestate,d.y:loadstate"
        d.send("SETHOTKEYS\thotkeys=" + spec)
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + spec + "\tmodifier=menu",
           "a binding names its own modifier; one input under two")
        d.send("SETHOTKEYS\thotkeys=r3+a:ff")
        ck((d.line() or "").startswith("ERROR"), "an unknown modifier prefix is refused")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + spec + "\tmodifier=menu",
           "and keeps the bindings it had")

        # What a Menu hold does (TortOS plorpos-bn9.21): a key beside the
        # bindings, never a reason to refuse them.
        d.send("SETHOTKEYS\thotkeys=" + spec + "\thold=off")
        ck(d.line("HOTKEYS") == "HOTKEYS\thotkeys=" + spec + "\tmodifier=menu",
           "hold=off takes the bindings as they are")

        d.send("NOSUCHVERB\tdevice=x")
        d.send("AUDIO")
        ck(d.line("AUDIO") is not None, "an unknown verb is ignored, not fatal")

    # ADR-0033: the newest connection wins. On 2026-09-18 a daemon the
    # launcher had started inherited the launcher's end of this socket and kept
    # it open after the launcher died. The connection never reached EOF, this
    # process never looked at the listener while it had one, and the restarted
    # launcher blocked in connect before its first frame - the Brick froze.
    #
    # So: hold a connection open and never read it again, the way that daemon
    # did, then connect three more times, each while the one before is held.
    # Every one has to be greeted - READY is what an accepted launcher hears
    # first - which the old code never did for any of them.
    def ready(c):
        buf, deadline = b"", time.time() + 2.0
        while time.time() < deadline:
            try:
                got = c.recv(4096)
            except OSError:
                return False
            if not got: return False
            buf += got
            if b"READY" in buf: return True
        return False

    with Diatom() as d:
        d.line("READY")
        stale, newer, greeted = d.c, [], True
        for _ in range(3):
            c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            c.settimeout(2.0)
            try:
                c.connect(SOCK)
            except OSError:
                c.close()
                greeted = False
                break
            newer.append(c)
            if not ready(c):
                greeted = False
                break
        ck(greeted, "a connect while one is held is accepted, three times over")
        if newer:
            last, buf, ans = newer[-1], b"", None
            last.sendall(b"AUDIO\n")
            deadline = time.time() + 2.0
            while ans is None and time.time() < deadline:
                try:
                    got = last.recv(4096)
                except socket.timeout:
                    break
                if not got: break
                buf += got
                ans = next((l for l in buf.decode().split("\n")
                            if l.startswith("AUDIO")), None)
            ck(ans == "AUDIO\tdevice=", "the newest connection is the one answered")

            def closed(c):
                c.settimeout(2.0)
                try:
                    while True:
                        got = c.recv(4096)
                        if not got: return True
                except OSError:
                    return False
            ck(closed(stale), "the connection that was held open is closed")
            ck(all(closed(c) for c in newer[:-1]),
               "and so is every one the newest displaced")
        for c in newer: c.close()

    if fails:
        print(f"\n{len(fails)} protocol check(s) failed")
        return 1
    print("\nok: the state plane answers on the wire")
    return 0


if __name__ == "__main__":
    sys.exit(main())
