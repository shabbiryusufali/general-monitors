"""Runs a monitor's interactive display in a pseudo-terminal, presses most
keys, quits with q and prints "ok" if it drew something and exited cleanly.
Usage: pty-test.py BINARY "ROWS COLS" [KEYS TEXT]
       with KEYS, presses those instead; TEXT must then appear on the screen
"""
import fcntl
import os
import pty
import select
import struct
import sys
import termios
import time

rows, cols = map(int, sys.argv[2].split())
pid, fd = pty.fork()
if pid == 0:
    os.environ["TERM"] = "xterm"
    time.sleep(0.3)  # until the parent has set the window size
    os.execv(sys.argv[1], [sys.argv[1], "-i", "1"])
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

out = b""
keys = [b"?", b" ", b"j", b"k", b"G", b"g", b"/", b"o\n", b"n", b"p", b"\x1b[B", b"\x1b[6~", b"q"]
gap = 0.08
expect = b""
if len(sys.argv) > 4:
    keys = [k.encode() for k in sys.argv[3]]
    expect = sys.argv[4].encode()
    gap = 0.7
end = time.time() + 20
next_key = time.time() + 2.5
status = None
while time.time() < end and status is None:
    if select.select([fd], [], [], 0.05)[0]:
        try:
            out += os.read(fd, 65536)
        except OSError:  # the other side is gone
            pass
    done, code = os.waitpid(pid, os.WNOHANG)
    if done:
        status = code
    elif keys and time.time() > next_key:
        os.write(fd, keys.pop(0))
        next_key = time.time() + gap
if status is None:
    os.kill(pid, 9)
    print("did not quit")
elif status or len(out) < 100:
    print("status %d, %d bytes drawn" % (status, len(out)))
elif expect not in out:
    print("%r never appeared" % expect)
else:
    print("ok")
