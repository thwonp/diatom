# SPDX-License-Identifier: MIT
"""Synthetic runtime and rendering checks, no third-party artwork or ROMs."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
ENV = dict(os.environ, DIATOM_SQUARE="1", SDL_VIDEODRIVER="dummy",
           SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy")

with tempfile.TemporaryDirectory(prefix="diatom-bezel-") as temp:
    folder = Path(temp)
    fixture = folder / "synthetic.dtbz"
    # Red top, blue bottom; alpha-zero middle. BGRA must not exchange red/blue.
    top = bytes((0, 0, 220, 255)) * (720 * 120)
    hole = bytes(720 * 480 * 4)
    bottom = bytes((220, 0, 0, 255)) * (720 * 120)
    fixture.write_bytes(struct.pack("<4s6I", b"DTBZ", 720, 720, 0, 120, 720, 480) + top + hole + bottom)
    ppm = folder / "preview.ppm"
    subprocess.run([str(ROOT / "build/desktop/bezel-preview"), str(fixture), str(ppm)], env=ENV, check=True)
    raw = ppm.read_bytes().split(b"\n", 3)[3]
    def pixel(x, y):
        pos = (y * 720 + x) * 3
        return tuple(raw[pos:pos+3])
    assert pixel(360, 50) == (220, 0, 0), pixel(360, 50)
    assert pixel(360, 670) == (0, 0, 220), pixel(360, 670)
    assert pixel(360, 360) == (128, 142, 96), pixel(360, 360)

    log = (folder / "runtime.log").open("w+")
    sockpath = folder / "control.sock"
    proc = subprocess.Popen([str(ROOT / "build/desktop/diatom"), "--socket", str(sockpath)],
                            env=ENV, stdout=log, stderr=log)
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(4)
    try:
        for _ in range(100):
            if sockpath.exists(): break
            if proc.poll() is not None: raise AssertionError("runtime exited")
            time.sleep(.05)
        client.connect(str(sockpath))
        stream = client.makefile("rb")
        def send(line): client.sendall((line + "\n").encode())
        def until(prefix):
            for _ in range(100):
                line = stream.readline().decode().strip()
                if line.startswith(prefix): return line
                if not line: raise AssertionError("unexpected EOF")
            raise AssertionError(prefix)
        until("READY")
        core = ROOT / "build/desktop/stubcore.so"
        send(f"RUN\tcore={core}\tmode=aspect\tbezel={fixture}")
        # The stub is 4:3, deliberately: fitting it must not stretch it to 3:2.
        assert "rect=640x480+40+120" in until("DISPLAY")
        until("RUNNING")
        send("PAUSE")
        until("PAUSED")
        for mode in ("integer", "integer-over", "stretch", "ds-b"):
            send(f"SETDISPLAY\tmode={mode}")
            until("DISPLAY")
            send(f"SETBEZEL\tpath={fixture}")
            until("ERROR\tcode=bad_bezel")
            send("SETDISPLAY\tmode=aspect")
            assert "rect=640x480+40+120" in until("DISPLAY"), "selection must return in Aspect"
        send("SETBEZEL\tpath=")
        assert "rect=720x540+0+90" in until("DISPLAY")
        until("BEZEL\ton=0")
        send("SETDISPLAY\tmode=stretch")
        assert "rect=720x720+0+0" in until("DISPLAY")
        send("SETDISPLAY\tmode=aspect")
        assert "rect=720x540+0+90" in until("DISPLAY"), "Off must stay off"
        send(f"SETBEZEL\tpath={fixture}")
        assert "rect=640x480+40+120" in until("DISPLAY")
        until("BEZEL\ton=1")
        # Malformed length, out-of-bounds/overflow, wrong canvas, trailing data.
        original = fixture.read_bytes()
        screen_effect = bytearray(original)
        screen_effect[28 + (360 * 720 + 360) * 4 + 3] = 1
        bad = folder / "bad.dtbz"
        for data in (original[:40], original + b"x", screen_effect,
                     struct.pack("<4s6I", b"DTBZ", 720, 720, 0xffffffff, 120, 720, 480),
                     struct.pack("<4s6I", b"DTBZ", 960, 720, 0, 120, 720, 480)):
            bad.write_bytes(data)
            send(f"SETBEZEL\tpath={bad}")
            until("ERROR\tcode=bad_bezel")
            send("SETDISPLAY\tmode=aspect")
            assert "rect=640x480+40+120" in until("DISPLAY"), "invalid replacement must preserve active bezel"
        send("STOP")
        until("EXIT")
        # GB/GBC retain a full-size 10:9 image at the top, with a 72px band.
        gb = folder / "gb.dtbz"
        gb.write_bytes(struct.pack("<4s6I", b"DTBZ", 720, 720, 0, 0, 720, 648)
                       + bytes(720*648*4) + bytes((0, 0, 200, 255))*(720*72))
        gbcore = ROOT / "build/desktop/stubcore-gb.so"
        send(f"RUN\tcore={gbcore}\tmode=aspect\tbezel={gb}")
        assert "rect=720x648+0+0" in until("DISPLAY")
        until("RUNNING")
        send("PAUSE"); until("PAUSED")
        send("SETBEZEL\tpath=")
        assert "rect=720x648+0+36" in until("DISPLAY")
        until("BEZEL\ton=0")
        send(f"SETBEZEL\tpath={gb}")
        assert "rect=720x648+0+0" in until("DISPLAY")
        until("BEZEL\ton=1")
        send("SETDISPLAY\tmode=stretch"); until("DISPLAY")
        send("SETDISPLAY\tmode=aspect")
        assert "rect=720x648+0+0" in until("DISPLAY")
        send("STOP"); until("EXIT")
        # Omitted bezel on another RUN must never inherit the earlier image.
        send(f"RUN\tcore={core}\tmode=stretch")
        assert "rect=720x720+0+0" in until("DISPLAY")
        until("RUNNING")
        send("QUIT")
        proc.wait(timeout=5)
        assert proc.returncode == 0
    finally:
        client.close()
        if proc.poll() is None: proc.kill(); proc.wait()
        log.close()
print("bezel: rendering, BGRA, viewport, paused toggle, Aspect-only gating/restoration, invalid input and session reset passed")
