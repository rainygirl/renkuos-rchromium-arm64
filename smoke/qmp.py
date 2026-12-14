#!/usr/bin/env python3
"""Minimal QMP client for the smoke test.

    qmp.py SOCKET screendump OUT.png   wake the screen, save it as PNG
    qmp.py SOCKET quit                 stop QEMU at once

The screendump is the guest's real frame buffer: what a user would see on the
desktop, as opposed to cdp.py's Page.captureScreenshot, which is the page as
the renderer drew it. A moved pointer first, because the guest blanks an idle
screen and the dump would be black.
"""
import json
import socket
import sys
import time


def qmp(sock_path):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(30)
    s.connect(sock_path)
    f = s.makefile("rw")
    json.loads(f.readline())  # greeting

    def cmd(name, **args):
        f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        f.flush()
        while True:
            msg = json.loads(f.readline())
            if "return" in msg or "error" in msg:
                return msg

    cmd("qmp_capabilities")
    return s, cmd


def main():
    sock_path, what = sys.argv[1], sys.argv[2]
    s, cmd = qmp(sock_path)
    if what == "screendump":
        for dx in (8, -8):
            cmd("input-send-event", events=[
                {"type": "rel", "data": {"axis": "x", "value": dx}},
                {"type": "rel", "data": {"axis": "y", "value": dx}}])
            time.sleep(0.3)
        time.sleep(1)
        r = cmd("screendump", filename=sys.argv[3], format="png")
        if "error" in r:
            print(r["error"], file=sys.stderr)
            return 1
    elif what == "quit":
        cmd("quit")
    else:
        print("unknown command %s" % what, file=sys.stderr)
        return 2
    s.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
