"""Checks that every key the PC can send has a Mac key code, by reading both tables from the source."""

import re, os

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
k = open(f"{R}/viewer/keymap.cpp", encoding="utf-8").read()
m = open(f"{R}/mac/Sources/KeyCodes.swift", encoding="utf-8").read()
sent = (
    {
        int(x, 16)
        for x in re.findall(
            r"0x[0-9A-F]{2}", re.sub(r"/\*.*?\*/", "", k[k.index("kPlain[0x60] = {") + 16 : k.index("};")])
        )
    }
    | {int(x, 16) for x in re.findall(r"return (0x[0-9A-F]{2});", k)}
    | {0xE3}
)
have = {}
arrays = dict(re.findall(r"let (\w+): \[CGKeyCode\] = \[(.*?)\]", m, re.S))
for name, base in re.findall(r"in (\w+)\.enumerated\(\) \{ m\[(0x[0-9A-F]+)", m):
    have |= {int(base, 16) + i: int(v, 16) for i, v in enumerate(re.findall(r"0x[0-9A-F]+", arrays[name]))}
have |= {int(a, 16): int(b, 16) for a, b in re.findall(r"m\[(0x[0-9A-F]+)\] = (0x[0-9A-F]+)", m)}
# spot checks against Apple's HIToolbox/Events.h: A S Z return space esc F1 F12 left right home end cmd shift keypad0 keypad9
want = {
    0x04: 0x00,
    0x16: 0x01,
    0x1D: 0x06,
    0x28: 0x24,
    0x2C: 0x31,
    0x29: 0x35,
    0x3A: 0x7A,
    0x45: 0x6F,
    0x50: 0x7B,
    0x4F: 0x7C,
    0x4A: 0x73,
    0x4D: 0x77,
    0xE3: 0x37,
    0xE1: 0x38,
    0x62: 0x52,
    0x61: 0x5C,
    0x35: 0x32,
    0x4C: 0x75,
    0x4B: 0x74,
    0x4E: 0x79,
}
missing = sorted(hex(x) for x in sent - set(have) if x not in (0x46, 0x47, 0x48))
bad = [hex(x) for x in want if have.get(x) != want[x]]
print("keys sent:", len(sent), "| without a Mac code:", missing or "none", "| wrong:", bad or "none")
raise SystemExit(bool(missing or bad))
