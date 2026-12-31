"""Rapid resizing for a few seconds; counts graphics resets and checks the final picture."""

import sys, os, time

sys.argv = [sys.argv[0]]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from e2e import *


def stress():
    r, L, (N, K) = start("stress", *([NOTES, CALC] if os.environ.get("WINS") != "1" else [NOTES] * 2))
    with r:
        s = u.GetDpiForWindow(N) / 96
        for rep in range(4):
            for i in range(22):
                j = i if rep % 2 else 22 - i
                resize(N, round((420 + j * 40) * s), round((320 + j * 24) * s))
                time.sleep(0.03)
        time.sleep(1.2)
        e = errors(r)
        print(
            "resizes",
            len(re.findall("RESIZE", r.log())),
            "video errors",
            len(e.splitlines()),
            "keyframe requests",
            r.log().count("KEYFRAME"),
            "picture ok",
            corners_ok(N) and corners_ok(K),
            sorted(
                __import__("collections").Counter(re.sub(r"^\d+ ", "", l) for l in e.splitlines()).items(),
                key=lambda t: -t[1],
            )[: int(os.environ.get("TOP", "4"))],
        )


def speed():
    r = Rig("speed", ["--animate"])
    with r:
        L, code = pair(r)
        d = u.GetDpiForWindow(L) / 96
        click(L, 100 * d, 288 * d)
        r.seen(" LIST")
        N = openapp(r, L, *NOTES)
        for w, h in ((1280, 800), (2560, 1400)):
            resize(N, w, h)
            time.sleep(9)
        print(
            "\n".join(re.sub(r"^\d+ ", "", l) for l in videolog(r).splitlines() if "TIMING" in l),
            errors(r) or "no errors",
        )


globals()[os.environ.get("WHAT", "stress")]()
