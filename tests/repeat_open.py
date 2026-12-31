"""Pairs and opens both windows over and over; reports how often it goes wrong and why."""

import sys, os, time

sys.argv = [sys.argv[0]]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from e2e import *

good = bad = late = 0
end = time.time() + 40
while time.time() < end:
    try:
        r, L, hs = start("rep", NOTES, CALC)
        v = videolog(r)
        late += v.count("collected")
        r.close()
        good += 1
    except AssertionError as e:
        bad += 1
        print("BAD", str(e)[:1500])
print("opened fine", good, "| failed", bad, "| late pictures rescued", late)
