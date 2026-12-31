"""End-to-end test: the real Porthole.exe against the fake Mac. Windows are placed off-screen, never take focus, and all
input is posted straight to them, so it does not disturb whoever is using the PC."""

import ctypes as C, ctypes.wintypes as W, os, re, shutil, subprocess, sys, tempfile, time
from PIL import Image, ImageDraw

sys.stdout.reconfigure(encoding="utf-8")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
B = os.path.join(ROOT, "build")
SHOTS = os.path.join(B, "shots")
os.makedirs(SHOTS, exist_ok=True)
u, g, k = C.windll.user32, C.windll.gdi32, C.windll.kernel32
u.SetProcessDpiAwarenessContext(C.c_void_p(-4))
u.PostMessageW.argtypes = u.SendMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
u.SendMessageW.restype = C.c_ssize_t
for f, a in (
    (g.SelectObject, [C.c_void_p] * 2),
    (g.DeleteObject, [C.c_void_p]),
    (g.DeleteDC, [C.c_void_p]),
    (u.PrintWindow, [W.HWND, C.c_void_p, W.UINT]),
    (u.ReleaseDC, [W.HWND, C.c_void_p]),
    (g.CreateCompatibleBitmap, [C.c_void_p, C.c_int, C.c_int]),
    (g.CreateCompatibleDC, [C.c_void_p]),
    (g.GetDIBits, [C.c_void_p, C.c_void_p, W.UINT, W.UINT, C.c_void_p, C.c_void_p, W.UINT]),
):
    f.argtypes = a
for f in (g.CreateCompatibleBitmap, g.CreateCompatibleDC, u.GetDC, g.SelectObject):
    f.restype = C.c_void_p
import socket


def freeport():
    q = socket.socket()
    q.bind(("127.0.0.1", 0))
    p = q.getsockname()[1]
    q.close()
    return p


PORT = freeport()
POS = os.environ.get("POS", "6000,3000")
fails = []
n = 0


def check(ok, name, extra=""):
    global n
    n += 1
    print(("ok    " if ok else "FAIL  ") + name + (f"   [{extra}]" if extra and not ok else ""))
    (ok or fails.append(name))
    return ok


def until(f, t=5.0, step=0.03):
    # Waits of 2 seconds or more are for things that should happen, so a slow computer gets far longer. Shorter ones
    # check that something doesn't happen.
    e = time.time() + (t * 5 if t >= 2 else t)
    while time.time() < e:
        r = f()
        if r:
            return r
        time.sleep(step)
    return f()


class Rig:
    def __init__(s, name, flags=(), home=None):
        s.home = home or tempfile.mkdtemp(prefix="porthole_")
        s.logp = os.path.join(s.home, f"mac_{name}.log")
        s.own = home is None
        for i, (f, col, t) in enumerate((("notes", (255, 205, 60), "N"), ("calc", (70, 70, 80), "="))):
            im = Image.new("RGBA", (256, 256))
            d = ImageDraw.Draw(im)
            d.rounded_rectangle((20, 20, 236, 236), 50, fill=col + (255,))
            d.text((128, 128), t, fill="white", anchor="mm", font_size=130)
            im.save(os.path.join(s.home, f + ".png"))
        if name == "input":
            open(os.path.join(s.home, "settings.txt"), "w").write("keys=windows\n")
        s.flags = list(flags)
        s.startmac()
        s.pc = None

    def startmac(s):
        s.mac = subprocess.Popen([os.path.join(B, "fakemac.exe"), str(PORT), s.home, s.logp] + s.flags)
        assert until(lambda: "LISTENING" in s.log(), 5), "fake Mac did not start: " + s.log()

    def viewer(s):
        s.pc = subprocess.Popen(
            [os.path.join(B, "Porthole.exe"), "--connect", f"127.0.0.1:{PORT}"],
            env=dict(os.environ, PORTHOLE_HOME=s.home, PORTHOLE_TEST=POS),
        )
        return until(s.launcher, 5)

    def log(s):
        try:
            return open(s.logp, encoding="utf-8", errors="replace").read()
        except FileNotFoundError:
            return ""

    def seen(s, rx, t=3.0):
        return until(lambda: re.findall(rx, s.log(), re.M), t)

    def wins(s, cls):
        out = []

        @C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
        def cb(h, _):
            p = W.DWORD()
            u.GetWindowThreadProcessId(h, C.byref(p))
            b = C.create_unicode_buffer(64)
            u.GetClassNameW(h, b, 64)
            if s.pc and p.value == s.pc.pid and b.value == cls:
                out.append(h)
            return True

        u.EnumWindows(cb, 0)
        return out

    def launcher(s):
        return next(iter(s.wins("PortholeLauncher")), None)

    def remote(s, title=None, vis=True):
        return [
            h
            for h in s.wins("PortholeRemoteWindow")
            if (not vis or u.IsWindowVisible(h)) and (title is None or text(h) == title)
        ]

    def __enter__(s):
        return s

    def __exit__(s, *a):
        s.close()

    def close(s):
        for p in (s.pc, s.mac):  # only the two programs this test started
            if p and p.poll() is None:
                p.terminate()
                p.wait(5)
        if s.own:
            shutil.rmtree(s.home, ignore_errors=True)


def text(h):
    b = C.create_unicode_buffer(300)
    u.GetWindowTextW(h, b, 300)
    return b.value


def client(h):
    r = W.RECT()
    u.GetClientRect(h, C.byref(r))
    return r.right, r.bottom


def wrect(h):
    r = W.RECT()
    u.GetWindowRect(h, C.byref(r))
    return r.left, r.top, r.right - r.left, r.bottom - r.top


def shot(h, name=None, whole=False):
    w, ht = wrect(h)[2:] if whole else client(h)
    dc = u.GetDC(None)
    m = g.CreateCompatibleDC(dc)
    bm = g.CreateCompatibleBitmap(dc, w, ht)
    o = g.SelectObject(m, bm)
    u.PrintWindow(h, m, 2 if whole else 3)
    bi = (C.c_byte * 40)()
    C.memmove(bi, C.pointer((C.c_int32 * 10)(40, w, -ht, 1 | 32 << 16, 0, 0, 0, 0, 0, 0)), 40)
    buf = C.create_string_buffer(w * ht * 4)
    g.SelectObject(m, o)
    g.GetDIBits(m, bm, 0, ht, buf, bi, 0)
    g.DeleteObject(bm)
    g.DeleteDC(m)
    u.ReleaseDC(None, dc)
    im = Image.frombuffer("RGB", (w, ht), buf, "raw", "BGRX", 0, 1).copy()
    name and im.save(os.path.join(SHOTS, name + ".png"))
    return im


near = lambda p, q, tol=22: all(abs(a - b) <= tol for a, b in zip(p, q))
RED, GREEN, BLUE, YEL = (220, 30, 30), (30, 170, 60), (30, 60, 220), (240, 200, 30)


def corners(h, inset=8):
    im = shot(h)
    w, t = im.size
    return [
        im.getpixel(p)
        for p in ((inset, inset), (w - 1 - inset, inset), (inset, t - 1 - inset), (w - 1 - inset, t - 1 - inset))
    ]


def corners_ok(h):
    return all(near(a, b) for a, b in zip(corners(h), (RED, GREEN, BLUE, YEL)))


lp = lambda x, y: (int(y) & 0xFFFF) << 16 | (int(x) & 0xFFFF)


def click(h, x, y, down=0x201, up=0x202):
    u.PostMessageW(h, 0x200, 0, lp(x, y))
    u.PostMessageW(h, down, 1, lp(x, y))
    u.PostMessageW(h, up, 0, lp(x, y))


def key(h, vk, sc, ext=0, dn=True, up=True, sys_=False):
    if dn:
        u.PostMessageW(h, 0x104 if sys_ else 0x100, vk, 1 | sc << 16 | ext << 24)
    if up:
        u.PostMessageW(h, 0x105 if sys_ else 0x101, vk, 1 | sc << 16 | ext << 24 | 3 << 30)


def resize(h, w, t):
    x, y, ww, wh = wrect(h)
    cw, ch = client(h)
    u.SetWindowPos(h, None, 0, 0, w + ww - cw, t + wh - ch, 0x0002 | 0x0004 | 0x0010)


def hits(r):
    """Everything on Porthole's page that can be clicked, and where, as of the last time it was drawn."""
    out = {}
    try:
        for l in open(os.path.join(r.home, "hits.txt"), encoding="utf-8").read().splitlines():
            a, b, c, e, k = l.split(" ", 4)
            out.setdefault(k, (int(a), int(b), int(c), int(e)))
    except OSError:
        pass
    return out


def accept(r, L):
    """Says the codes match, and waits for the page with the Mac's apps."""
    check(bool(until(lambda: "yes" in hits(r))), "the PC asks whether the codes match")
    d = u.GetDpiForWindow(L) / 96
    click(L, 100 * d, 288 * d)
    r.seen(" LIST")
    until(lambda: "dis" in hits(r) and any(k.startswith("a") for k in hits(r)))


def redrawn(r, act):
    """Does something that moves things on the page, and waits until they have moved."""
    was = hits(r)
    act()
    return until(lambda: hits(r) not in ({}, was), 2)


def ask(L, i):
    """Opens an app the way a pinned taskbar icon does."""
    s = i.encode()
    b = C.create_string_buffer(s, len(s))
    st = type("X", (C.Structure,), {"_fields_": [("d", C.c_size_t), ("n", W.DWORD), ("p", C.c_void_p)]})(
        0x504F, len(s), C.cast(b, C.c_void_p)
    )
    u.SendMessageW(L, 0x4A, 0, C.cast(C.pointer(st), C.c_void_p).value)


def openapp(r, L, i, t):
    ask(L, i)
    h = until(lambda: r.remote(t), 5)
    return h[0] if h else None


def pair(r):
    L = r.viewer()
    code = r.seen(r"CODE (\d{6})", 6)
    check(bool(code), "a new PC has to pair, and the Mac shows a code")
    until(lambda: "yes" in hits(r))
    time.sleep(0.4)
    shot(L, "pairing", True)
    return L, code


def start(name, *apps):
    r = Rig(name)
    try:
        L, code = pair(r)
        accept(r, L)
        hs = [openapp(r, L, i, t) for i, t in apps]
        for h, (i, t) in zip(hs, apps):
            assert h and until(
                lambda: corners_ok(h), 4
            ), f"{t} did not open correctly: window={h} corners={h and corners(h)} mac log: {r.log()[-700:]} video: {videolog(r)[-300:]}"
        return r, L, hs
    except BaseException:
        r.close()
        raise


NOTES, CALC = ("com.fake.notes", "Shopping list"), ("com.fake.calc", "Calculator")


def videolog(r):
    p = os.path.join(r.home, "video.log")
    return open(p).read() if os.path.exists(p) else ""


def errors(r):
    return "\n".join(l for l in videolog(r).splitlines() if "TIMING" not in l)


def first_run():
    with Rig("first") as r:
        L, code = pair(r)
        d = u.GetDpiForWindow(L) / 96
        check(not r.seen(r" READY", 0.3), "nothing is shared before the codes are confirmed")
        accept(r, L)
        check(bool(r.seen(r"PAIRED")), "pressing 'they match' finishes pairing")
        check(bool(r.seen(r" LIST")), "the PC asks for the list of apps")
        time.sleep(0.5)
        shot(L, "apps", True)
        click(L, 80 * d, 170 * d)
        check(bool(r.seen(r"OPEN com\.fake\.calc")), "clicking an app opens it")
        K = openapp(r, L, *CALC)
        N = openapp(r, L, *NOTES)
        check(bool(N and K), "two Mac apps are open as two separate Windows windows")
        s = u.GetDpiForWindow(N) / 96
        check(until(lambda: corners_ok(N), 4), "picture is right: all four corners the right colour", corners(N))
        shot(N, "notes", True)
        check(until(lambda: corners_ok(K), 4), "second app's picture is right", corners(K))
        shot(K, "calc", True)
        st = u.GetWindowLongW(K, -16)
        check(not st & 0x40000 and not st & 0x10000, "a fixed-size Mac window can't be resized or maximised")
        check(bool(u.GetWindowLongW(N, -16) & 0x40000), "a normal Mac window can be resized")
        check(client(N) == (round(800 * s), round(600 * s)), "window opens at the Mac window's size", client(N))
        check(
            bool(u.SendMessageW(N, 0x7F, 1, 0)) and bool(u.SendMessageW(N, 0x7F, 0, 0)),
            "window has its own large and small icon",
        )
        check(not errors(r), "no video errors", errors(r))
        ident = open(os.path.join(r.home, "identity.bin"), "rb").read()
        check(len(ident) > 150, "the PC's key is stored encrypted")


def crisp(h):
    im = shot(h)
    row = [im.getpixel((60 + i, 310))[1] for i in range(80)]
    return all(v < 45 for v in row[::2]) and all(v > 210 for v in row[1::2])


def sharpness():
    r, L, (N,) = start("sharpness", NOTES)
    with r:
        if u.GetDpiForWindow(N) != 96:
            check(True, "skipped: this screen is not at 100%")
            return
        check(until(lambda: crisp(N), 4), "one-pixel lines stay sharp at 800x600")
        for w, t in ((801, 603), (802, 603), (801, 604), (1231, 983)):
            resize(N, w, t)
            check(
                bool(r.seen(f"RESIZE 101 .*got={w}x{t}"))
                and until(lambda: client(N) == (w, t) and crisp(N) and corners_ok(N), 4),
                f"and at {w}x{t}",
                client(N),
            )
        check(not errors(r), "no video errors", errors(r))
        shot(N, "sharpness")


def resizing():
    r, L, (N, K) = start("resize", NOTES, CALC)
    with r:
        s = u.GetDpiForWindow(N) / 96
        resize(N, round(1100 * s), round(700 * s))
        check(bool(r.seen(r"RESIZE 101 .*got=1100x700")), "resizing on the PC resizes the Mac window")
        check(until(lambda: corners_ok(N), 4), "picture fills the new size", corners(N))
        check(corners_ok(K), "the other app's picture is unaffected")
        resize(N, round(300 * s), round(250 * s))
        check(bool(r.seen(r"RESIZE 101 .*got=400x300")), "Mac refuses to go below its minimum")
        check(
            until(lambda: client(N) == (round(400 * s), round(300 * s)), 4),
            "PC window follows the size the Mac allowed",
            client(N),
        )
        check(until(lambda: corners_ok(N), 4), "picture is right at minimum size", corners(N))
        b4 = len(re.findall("RESIZE 101", r.log()))
        for i in range(25):
            resize(N, round((500 + i * 20) * s), round((400 + i * 12) * s))
            time.sleep(0.012)
        check(bool(r.seen(r"RESIZE 101 .*got=980x688")), "after a fast drag the final size arrives")
        check(until(lambda: corners_ok(N), 4), "picture is right after a fast drag", corners(N))
        cnt = len(re.findall("RESIZE 101", r.log())) - b4
        check(cnt < 20, "a fast drag doesn't flood the Mac", cnt)
        u.ShowWindow(N, 7)
        check(bool(r.seen(r"PAUSE 101 1")), "minimising pauses the video")
        u.ShowWindow(N, 4)
        check(bool(r.seen(r"PAUSE 101 0")), "restoring resumes it")
        check(until(lambda: corners_ok(N), 4), "picture is back after restoring", corners(N))
        check(not errors(r), "no video errors", errors(r))


def input_():
    r, L, (N,) = start("input", NOTES)
    with r:
        s = u.GetDpiForWindow(N) / 96
        click(N, 300 * s, 200 * s)
        m = r.seen(r"MOUSE 101 kind=1 btn=0 clicks=1 held=1 x=([\d.]+) y=([\d.]+)")
        check(
            m and abs(float(m[-1][0]) - 300) < 1.5 and abs(float(m[-1][1]) - 200) < 1.5,
            "click lands on the right spot",
            m,
        )
        check(bool(r.seen(r"kind=2 btn=0 .*held=0")), "button release arrives")
        click(N, 300 * s, 200 * s)
        check(bool(r.seen(r"kind=1 btn=0 clicks=2")), "double click is recognised")
        check(
            until(lambda: near(shot(N).getpixel((round(300 * s), round(200 * s))), (230, 0, 230), 40), 3),
            "the Mac's reaction shows up in the picture",
        )
        p = W.POINT(round(200 * s), round(150 * s))
        u.ClientToScreen(N, C.byref(p))
        u.PostMessageW(N, 0x20A, 120 << 16, lp(p.x, p.y))
        m = r.seen(r"SCROLL 101 x=([\d.]+) .*dy=([\d.-]+)")
        check(m and abs(float(m[0][0]) - 200) < 1.5 and float(m[0][1]) > 0, "scrolling arrives", m)
        for ch, sc in (("H", 0x23), ("I", 0x17)):
            key(N, ord(ch), sc)
        check(
            bool(r.seen(r"KEY 101 hid=0b down=1 mods=0")) and bool(r.seen(r"KEY 101 hid=0c down=0")),
            "typing arrives, with key-ups",
        )
        time.sleep(0.3)
        shot(N, "typed")
        key(N, 0x11, 0x1D, up=False)
        key(N, 0x43, 0x2E)
        key(N, 0x11, 0x1D, dn=False)
        check(bool(r.seen(r"KEY 101 hid=06 down=1 mods=8")), "Ctrl+C becomes ⌘C")
        check(bool(r.seen(r"KEY 101 hid=e3 down=0")), "⌘ is released afterwards")
        for w in "é", "\ud83d", "\ude00":
            u.PostMessageW(N, 0x102, ord(w), 1)
        check(bool(r.seen(r"TEXT 101 c3a9")) and bool(r.seen(r"TEXT 101 f09f9880")), "accents and emoji arrive as text")
        click(N, 250 * s, 180 * s, 0x204, 0x205)
        P = until(lambda: [h for h in r.remote() if h != N], 3)
        check(bool(P), "a Mac pop-up menu opens as a borderless window")
        if P:
            P = P[0]
            o = W.POINT(0, 0)
            u.ClientToScreen(N, C.byref(o))
            x, y, w, h = wrect(P)
            check(
                abs(x - o.x - 250 * s) <= 2
                and abs(y - o.y - 180 * s) <= 2
                and (w, h) == (round(180 * s), round(120 * s)),
                "it appears exactly where it should",
                (x - o.x, y - o.y, w, h),
            )
            check(until(lambda: near(shot(P).getpixel((5, 5)), RED), 3), "pop-up picture is right")
            shot(P, "popup")
            check(bool(u.GetWindowLongW(P, -20) & 0x08000000), "clicking it doesn't steal keyboard focus")
            im = shot(P, "popup")
            check(
                all(
                    not near(im.getpixel(q), (255, 0, 255), 110)
                    for q in ((0, 0), (1, 1), (2, 0), (3, 1), (w - 1, 0), (0, h - 1), (w - 1, h - 1), (w - 3, h - 2))
                )
                and corners_ok(P),
                "what lies outside its rounded corners isn't shown",
                [im.getpixel(q) for q in ((0, 0), (2, 0), (w - 1, h - 1))],
            )
            click(P, 60 * s, 40 * s)
            check(until(lambda: not u.IsWindow(P), 3), "choosing an item closes it")
            check(bool(r.seen(r"MOUSE 300 kind=1 btn=0")), "the click went to the pop-up")


GERMAN = 0x04070407


def german_loaded():
    u.GetKeyboardLayoutList.argtypes = [C.c_int, C.c_void_p]
    found = (C.c_void_p * 64)()
    return GERMAN in [(h or 0) & 0xFFFFFFFF for h in found[: u.GetKeyboardLayoutList(64, found)]]


def altgr():
    """A German keyboard: AltGr+Q is @, and must not turn into the shortcut that locks the Mac."""
    if not os.environ.get("LAYOUTS"):
        return print("skipped: it loads a German keyboard layout into Windows for a moment. Set LAYOUTS=1 to run it.")
    os.environ["PORTHOLE_LAYOUT"] = "00000407"
    had = german_loaded()
    r, L, (N,) = start("altgr", NOTES)
    ctrl, alt, q, e = (0x11, 0x1D), (0x12, 0x38, 1), (0x51, 0x10), (0x45, 0x12)
    with r:
        # Windows sends Ctrl along with AltGr
        key(N, *ctrl, up=False)
        key(N, *alt, up=False)
        key(N, *q)
        key(N, *e)
        key(N, *ctrl, dn=False)
        key(N, *alt, dn=False)
        key(N, *q)
        check(bool(r.seen("TEXT 101 40")) and bool(r.seen("TEXT 101 e282ac")), "AltGr types @ and €", r.log()[-600:])
        time.sleep(0.2)
        pressed = re.findall(r"KEY 101 hid=(\w+) down=1 mods=(\d+)", r.log())
        check(
            [p for p in pressed if p[1] != "0" and p[0].lower() not in ("e0", "0xe0", "224")] == [],
            "no shortcut",
            str(pressed),
        )
        check(len(pressed) == 2 and pressed[-1][1] == "0", "and Q is just Q again afterwards", str(pressed))
    if not had:
        u.UnloadKeyboardLayout(C.c_void_p(GERMAN))
        check(not german_loaded(), "the German layout is gone from Windows again")


def typing():
    """Every key arrives once and in order, however fast you type."""
    r, L, (N,) = start("typing", NOTES)
    words = "the quick brown fox jumps over a lazy dog eerie sleeves needed " * 3
    sc = dict(
        zip(
            "qwertyuiopasdfghjklzxcvbnm ",
            list(range(0x10, 0x1A)) + list(range(0x1E, 0x27)) + list(range(0x2C, 0x33)) + [0x39],
        )
    )
    hid = lambda c: 0x2C if c == " " else ord(c) - 93
    with r:
        # lag: how many keys later a key is let go, as when typing fast
        for gap, lag in ((0.012, 0), (0.004, 2), (0, 4)):
            b4 = len(re.findall(r"KEY 101 ", r.log()))
            held = []
            for c in words:
                # one key can't be down twice
                if c in held:
                    held.remove(c)
                    key(N, ord(c.upper()), sc[c], dn=False)
                key(N, ord(c.upper()), sc[c], up=False)
                held.append(c)
                if len(held) > lag:
                    q = held.pop(0)
                    key(N, ord(q.upper()), sc[q], dn=False)
                if gap:
                    time.sleep(gap)
            for q in held:
                key(N, ord(q.upper()), sc[q], dn=False)
            until(lambda: len(re.findall(r"KEY 101 ", r.log())) - b4 >= 2 * len(words), 4)
            k = re.findall(r"KEY 101 hid=(..) down=(\d) mods=(\d+)", r.log())[b4:]
            check(
                [int(h, 16) for h, d, m in k if d == "1"] == [hid(c) for c in words],
                f"every letter arrives in order ({len(words)} letters, {gap * 1000:.0f} ms apart)",
            )
            check(
                sorted(h for h, d, m in k if d == "0") == sorted("%02x" % hid(c) for c in words),
                "and every one is let go",
            )
            check(all(m == "0" for h, d, m in k), "without stray modifiers")


def mackeys():
    """The default keyboard: laid out like a Mac's."""
    r, L, (N,) = start("mackeys", NOTES)
    K = r"KEY 101 hid={} down={} mods={}\b".format
    win = lambda dn: u.SendMessageW(N, 0x8000 + 51, dn, 0xE3)
    with r:
        key(N, 0x12, 0x38, up=False, sys_=True)
        key(N, 0x43, 0x2E, sys_=True)
        key(N, 0x12, 0x38, dn=False)
        check(
            bool(r.seen(K("e3", 1, 8))) and bool(r.seen(K("06", 1, 8))) and bool(r.seen(K("e3", 0, 0))),
            "Alt+C is ⌘C, and ⌘ is released",
        )
        key(N, 0x11, 0x1D, up=False)
        key(N, 0x43, 0x2E)
        key(N, 0x11, 0x1D, dn=False)
        check(bool(r.seen(K("06", 1, 2))) and bool(r.seen(K("e0", 0, 0))), "Ctrl+C is ⌃C")
        win(1)
        u.SendMessageW(N, 0x100, 0x25, 1 | 0x4B << 16 | 1 << 24)
        u.SendMessageW(N, 0x101, 0x25, 1 | 0x4B << 16 | 1 << 24 | 3 << 30)
        win(0)
        check(bool(r.seen(K("50", 1, 4))) and bool(r.seen(K("e2", 0, 0))), "Windows key+Left is ⌥←")
        key(N, 0x24, 0x47, ext=1)
        check(bool(r.seen(K("4a", 1, 0))), "Home is just Home")
        key(N, 0x12, 0x38, up=False, sys_=True)
        key(N, 0x20, 0x39, sys_=True)
        key(N, 0x4D, 0x32, sys_=True)
        key(N, 0x12, 0x38, dn=False)
        check(bool(r.seen("PAUSE 101 1")) and u.IsIconic(N), "⌘M minimises the window here")
        check(not r.seen(r"hid=(10|2c) down=1", 0.2), "⌘M and ⌘Space aren't sent to the Mac")
        u.ShowWindow(N, 4)
        u.SendMessageW(N, 0x8000 + 50, 12, 0)
        key(N, 0x11, 0x1D, up=False)
        key(N, 0x56, 0x2F)
        key(N, 0x11, 0x1D, dn=False)
        check(bool(r.seen(K("19", 1, 8))), "after choosing Windows shortcuts, Ctrl+V is ⌘V")
        check("keys=windows" in open(os.path.join(r.home, "settings.txt")).read(), "and the choice is remembered")


def clipboard():
    """The message path only; the clipboard itself is tested in unit_clip, away from the real one."""
    r, L, (N,) = start("clip", NOTES)
    f = os.path.join(r.home, "clip.bin")
    with r:
        key(N, 0x74, 0x3F)
        check(
            until(lambda: os.path.exists(f) and open(f, "rb").read() == b"\x01\x0c\0\0\0from the mac", 3),
            "what's copied on the Mac arrives",
        )
        os.remove(f)
        u.SendMessageW(N, 0x8000 + 50, 13, 0)
        key(N, 0x74, 0x3F)
        check(not until(lambda: os.path.exists(f), 0.6), "not when sharing is switched off")
        check("clipboard=off" in open(os.path.join(r.home, "settings.txt")).read(), "and that is remembered")


def menus():
    r, L, (N,) = start("menus", NOTES)
    with r:
        u.SendMessageW(N, 0x06, 1, 0)
        check(bool(r.seen(r"FOCUS 101")), "switching to the window brings it forward on the Mac")
        check(bool(r.seen(r"MENUGET com\.fake\.notes")), "the PC fetches the app's menus")

        def pick(i):
            u.SendMessageW(N, 0x8000 + 50, 0x1000 + i, 0)
            return r.seen(rf"MENUPICK com\.fake\.notes serial=7 index={i}$", 0.3)

        check(bool(until(lambda: pick(3))), "picking File > Close reaches the Mac")
        for i, what in (
            (5, "a greyed-out item"),
            (0, "a submenu heading"),
            (2, "a separator"),
            (40, "an item that doesn't exist"),
        ):
            u.SendMessageW(N, 0x8000 + 50, 0x1000 + i, 0)
            check(not r.seen(rf"MENUPICK .*index={i}$", 0.15), what + " can't be picked")
        key(N, 0x10, 0x2A, up=False)
        r.seen(r"KEY 101 hid=e1 down=1")
        u.SendMessageW(N, 0x06, 0, 0)
        check(bool(r.seen(r"KEY 101 hid=e1 down=0")), "leaving the window releases held keys")
        u.SendMessageW(N, 0x8000 + 50, 2, 0)
        check(until(lambda: not u.IsWindow(N), 3), "'Hide window' hides it on the PC")
        check(not r.seen("CLOSE 101", 0.2), "but leaves it open on the Mac")


def hiding():
    """The X hides a window here and leaves it open on the Mac."""
    r, L, (N,) = start("hiding", NOTES)
    one = lambda t: until(lambda: r.remote(t), 5)
    X = lambda h: u.PostMessageW(h, 0x10, 0, 0)
    count = lambda rx: len(re.findall(rx, r.log(), re.M))
    x0, y0 = map(int, POS.split(","))
    with r:
        key(N, 0x75, 0x40)
        I = one("Ideas")
        check(bool(I), "the app has a second window")
        I = I[0]
        key(N, 0x76, 0x41)
        D = one("Export")
        check(bool(D), "and a dialog on the first")
        D = D[0]
        u.SetWindowPos(N, None, x0 + 70, y0 + 90, 0, 0, 0x15)
        was = client(N)
        key(N, 0x12, 0x38, up=False, sys_=True)
        r.seen(r"KEY 101 hid=e3 down=1")
        X(N)
        check(
            until(lambda: not u.IsWindow(N) and not u.IsWindow(D), 3),
            "the X takes the window and its dialog off the PC",
        )
        check(bool(r.seen(r"PAUSE 101 1")), "the Mac stops sending its picture")
        check(bool(r.seen(r"KEY 101 hid=e3 down=0")), "⌘ isn't left held down on the Mac")
        check(bool(u.IsWindow(I)), "the app's other window stays")
        check(not r.seen(r" (CLOSE|STOP) ", 0.3), "nothing is closed on the Mac")
        N = openapp(r, L, "com.fake.notes", "Shopping list")
        N = one("Shopping list")
        check(bool(N), "choosing the app again brings it back")
        N = N[0]
        check(
            wrect(N)[:2] == (x0 + 70, y0 + 90) and client(N) == was,
            "in the same place and size",
            (wrect(N), client(N), was),
        )
        check(until(lambda: corners_ok(N), 4), "with a live picture")
        check(
            until(lambda: sorted(map(text, r.remote())) == ["Export", "Ideas", "Shopping list"], 3),
            "along with its dialog, and nothing is shown twice",
            [text(h) for h in r.remote()],
        )
        X(N)
        X(I)
        check(bool(r.seen(r"STOP com\.fake\.notes")), "with every window hidden the Mac stops watching the app")
        check(until(lambda: not r.remote(), 3), "and none are left on the PC")
        check(r.pc.poll() is None, "Porthole itself stays open")
        check(count(" CLOSE ") == 0, "still nothing closed on the Mac")
        ask(L, "com.fake.notes")
        a, b = one("Shopping list"), one("Ideas")
        check(bool(a) and bool(b), "choosing the app brings them all back")
        check(bool(a) and wrect(a[0])[:2] == (x0 + 70, y0 + 90), "each where it was")
        check(bool(a and b) and until(lambda: corners_ok(a[0]) and corners_ok(b[0]), 4), "with live pictures")


def desktops():
    """Windows from every desktop at once, or one desktop at a time; names; and the Dock-style menus."""
    r = Rig("desks", ["--desktops"])
    sett = lambda: open(os.path.join(r.home, "settings.txt"), encoding="utf-8").read()
    vis = lambda: sorted(map(text, r.remote()))
    count = lambda rx: len(re.findall(rx, r.log(), re.M))
    with r:
        L, code = pair(r)
        d = u.GetDpiForWindow(L) / 96
        accept(r, L)
        time.sleep(0.5)
        mf, pf = (os.path.join(r.home, f) for f in ("menu.txt", "pick.txt"))

        def menu(send, pick=""):
            if os.path.exists(mf):
                os.remove(mf)
            open(pf, "w", encoding="utf-8").write(pick)
            send()
            until(lambda: os.path.exists(mf), 3)
            return open(mf, encoding="utf-8").read() if os.path.exists(mf) else ""

        at = lambda x, y, pick="": menu(lambda: click(L, x * d, y * d, 0x204, 0x205), pick)
        bar = lambda h, pick="": menu(lambda: u.PostMessageW(h, 0xA5, 2, 0), pick)
        shot(L, "desktops", True)
        # The page: "Desktops" at 84, its buttons at 124, then "Desktop 1" at 168 with its apps at 204, "Desktop 2" at 324 and 360, "Desktop 3" at 480 and 516.
        m = at(80, 250)
        check(
            all(
                t in m
                for t in (
                    "Desktop 1 (grey)",
                    "Desktop 2 (grey)",
                    "Diary && plans",
                    "Shopping list",
                    "New Note\t⌘N",
                    "Show all 2 windows",
                    "Quit Fake Notes",
                )
            )
            and "[x]" not in m,
            "right-clicking an app lists its windows on each desktop, and what it can do",
            m,
        )
        click(L, 80 * d, 250 * d)
        check(
            bool(r.seen(r"OPEN com\.fake\.notes watch")) and until(lambda: vis() == ["Diary & plans"], 4),
            "clicking an app under a desktop opens only its windows there",
            vis(),
        )
        at(80, 250, "Shopping list")
        check(
            until(lambda: vis() == ["Diary & plans", "Shopping list"], 4),
            "choosing another window in the menu opens it too",
            vis(),
        )
        N = r.remote("Shopping list")[0]
        D = r.remote("Diary & plans")[0]
        check(
            until(lambda: corners_ok(N) and corners_ok(D), 4),
            "with live pictures of both, though they're on different desktops",
        )
        u.SendMessageW(D, 0x06, 1, 0)
        check(bool(r.seen("FOCUS 104")), "using a window on another desktop takes the Mac there")
        time.sleep(0.3)
        check(
            vis() == ["Diary & plans", "Shopping list"] and corners_ok(N),
            "and the windows from the desktop before stay",
            vis(),
        )
        m = bar(N)
        check(
            "[x] Shopping list" in m
            and "[x] Diary && plans" in m
            and "App menus\n  File\n    New Note" in m
            and "Hide window" in m,
            "right-clicking a title bar shows the same, with the app's own menus inside",
            m,
        )
        x = wrect(D)
        click(L, 190 * d, 140 * d)
        check(until(lambda: vis() == ["Diary & plans"], 3), "choosing a desktop shows only its windows", vis())
        check(
            bool(u.IsWindow(N)) and bool(r.seen(r"PAUSE 101 1")),
            "the others are set aside, and the Mac stops sending them",
        )
        shot(L, "desktops_one", True)
        check("view=one" in sett(), "the choice is remembered")
        b4 = count("PAUSE 101 0")
        click(L, 290 * d, 140 * d)
        check(
            bool(r.seen("DESKTOP 3")) and until(lambda: vis() == ["Shopping list"], 3),
            "choosing another one switches the Mac and the windows",
            vis(),
        )
        check(until(lambda: count("PAUSE 101 0") > b4 and corners_ok(N), 4), "whose pictures are live again")
        check(wrect(D) == x, "nothing has moved")
        click(L, 90 * d, 140 * d)
        check(
            until(lambda: vis() == ["Diary & plans", "Shopping list"], 3),
            "'All desktops' brings everything back",
            vis(),
        )
        at(190, 140, "Rename")
        E = until(lambda: next((h for h in kids(L) if u.IsWindowVisible(h) and text2(h) == "Desktop 1"), None), 2)
        check(bool(E), "a desktop can be renamed in place")
        nm = C.create_unicode_buffer("Work ✓")
        if E:
            u.SendMessageW(E, 0x0C, 0, C.cast(nm, C.c_void_p).value)
            u.PostMessageW(E, 0x100, 13, 0)
        check(
            until(lambda: re.search(r"desk\.[0-9a-f]{8}\.first=Work ✓", sett()), 2),
            "and the name is remembered",
            sett(),
        )
        check("Work ✓ (grey)" in bar(N), "and used in the menus")
        shot(L, "desktops_named", True)
        redrawn(r, lambda: click(L, 60 * d, 186 * d))
        check(until(lambda: "fold.dfirst=1" in sett(), 2), "a desktop can be folded away")
        m = at(80, 290)
        check("Diary" in m, "and the next one moves up", m)
        redrawn(r, lambda: click(L, 60 * d, 186 * d))
        b4 = count("OPEN com.fake.calc")
        bar(N, "Quit Fake Notes")
        check(
            bool(r.seen(r"QUIT com\.fake\.notes force=0")) and until(lambda: not r.remote(), 3),
            "an app can be quit from the menu",
        )
        check(r.pc.poll() is None, "Porthole carries on")


def barfiles(home):
    """A menu bar like a real one: white glyphs, one coloured one, and the clock, which can't be opened."""
    items = [
        ("live-activity-pill-x", "Recording", "", "com.apple.MenuBarAgent", 1, 49),
        ("com.fake.tool", "Fake Tool", "", "com.fake.tool", 1, 40),
        ("com.apple.menuextra.sound", "Sound", "0%", "com.apple.MenuBarAgent", 1, 22),
        ("com.apple.menuextra.battery", "Battery", "75%, charging", "com.apple.MenuBarAgent", 1, 26),
        ("com.apple.menuextra.wifi", "Wi-Fi", "connected, 3 bars", "com.apple.MenuBarAgent", 1, 22),
        ("com.apple.menuextra.controlcenter", "Control Centre", "", "com.apple.MenuBarAgent", 1, 26),
        ("com.apple.menuextra.clock", "Clock", "Tue 29 Dec  7:02", "com.apple.MenuBarAgent", 0, 105),
    ]
    open(os.path.join(home, "bar.txt"), "w", encoding="utf-8").write(
        "".join("|".join(map(str, i)) + "\n" for i in items)
    )
    for n, i in enumerate(items):
        w = i[5]
        im = Image.new("RGBA", (w, 30))
        d = ImageDraw.Draw(im)
        col = (255, 255, 255, 255)
        if n == 0:
            d.rounded_rectangle((0, 3, w - 1, 26), 11, fill=(0, 0, 0, 255))
            d.rectangle((8, 9, 20, 20), fill=(0, 140, 255, 255))
        elif n == 5:
            d.rounded_rectangle((4, 7, 20, 13), 3, outline=col)
            d.rounded_rectangle((4, 16, 20, 22), 3, fill=col)
        else:
            d.ellipse((w / 2 - 8, 7, w / 2 + 8, 23), outline=col, width=3)
        im.save(os.path.join(home, f"bar{n}.png"))


def menubar():
    """The Mac's menu bar on the page and in the system tray, the panels it opens, and the settings for both."""
    r = Rig("bar", ["--bar"])
    path = lambda f: os.path.join(r.home, f)

    def read(f):
        for _ in range(20):
            try:
                return open(path(f), encoding="utf-8").read()
            except OSError:
                time.sleep(0.02)
        return ""

    with r:
        barfiles(r.home)
        L, code = pair(r)
        d = u.GetDpiForWindow(L) / 96
        accept(r, L)
        sett = lambda: read("settings.txt")
        count = lambda rx: len(re.findall(rx, r.log(), re.M))

        def spot(key):
            q = hits(r).get(key)
            return q and ((q[0] + q[2]) // 2, (q[1] + q[3]) // 2, q)

        def tap(key, right=False):
            p = until(lambda: spot(key), 2)
            check(bool(p), f"'{key}' is there") if not p else click(L, p[0], p[1], *((0x204, 0x205) if right else ()))
            time.sleep(0.12)
            return p

        def menu(send, pick=""):
            if os.path.exists(path("menu.txt")):
                os.remove(path("menu.txt"))
            open(path("pick.txt"), "w", encoding="utf-8").write(pick)
            send()
            until(lambda: os.path.exists(path("menu.txt")), 3)
            return read("menu.txt") if os.path.exists(path("menu.txt")) else ""

        tray = lambda: {l.split("\t")[1]: l.split("\t") for l in read("tray.txt").splitlines()}
        T = lambda: r.wins("PortholeTray")[0]
        event = lambda key, e: u.PostMessageW(T(), 0x8000 + 60, 0, int(tray()[key][0]) << 16 | e)
        panel = lambda: next((h for h in r.remote("") if client(h)[1] > 300), None)
        CC, BAT, SND = ("com.apple.menuextra." + k for k in ("controlcenter", "battery", "sound"))
        check(bool(r.seen("BARWATCH 7")), "the PC asks for the menu bar")
        check(
            bool(until(lambda: spot("b:" + CC) and spot("m:File"), 4)),
            "it's on the page, with the menus of the app in front",
            read("hits.txt"),
        )
        time.sleep(0.3)
        shot(L, "bar", True)
        check(
            until(lambda: set(tray()) == {BAT, CC}, 3),
            "the battery and Control Centre are in the system tray",
            str(tray()),
        )
        check(
            tray()[BAT][2].startswith("Battery 75%, charging, 4 h 5 min until full|Fake MacBook"),
            "the battery's tip says how it's doing",
            tray()[BAT][2],
        )

        def white():
            im = shot(L)
            x0, y0, x1, y1 = spot("b:com.fake.tool")[2]
            return max(sum(im.getpixel((x, y))) for x in range(x0, x1) for y in range(y0, y1)) > 600

        check(
            until(white, 3),
            "a white picture stays readable on a dark page",
        )
        p = tap("b:" + CC)
        check(bool(r.seen(f"BARPRESS {CC} right=0")), "clicking an item presses it on the Mac")
        P = until(panel, 4)
        check(bool(P) and until(lambda: corners_ok(P), 4), "its panel appears here, live")
        o = W.POINT(0, 0)
        u.ClientToScreen(L, C.byref(o))
        q = wrect(P)
        check(
            abs(q[0] + q[2] / 2 - (o.x + p[0])) < 130 * d and 0 <= q[1] - (o.y + p[2][3]) <= 12 * d,
            "right under the item",
            f"{q} {p} {o.x},{o.y}",
        )
        check(count("STREAM 400") == 1, "at full sharpness")
        u.SendMessageW(P, 6, 0, 0)
        check(
            bool(r.seen("BARCLOSE")) and until(lambda: not u.IsWindow(P), 3),
            "a click elsewhere closes it, on the Mac too",
        )
        n0 = count("BARPRESS")
        tap("b:" + CC)
        check(count("BARPRESS") == n0, "a click on the item itself only closes it")
        time.sleep(0.6)
        tap("b:com.fake.tool")
        P = until(panel, 4)
        until(lambda: corners_ok(P), 4)
        click(P, 50, 60)
        check(bool(r.seen(r"MOUSE 400 kind=1 btn=0 .*x=50\.\d y=60\.\d")), "clicks in a panel reach the Mac")
        check(until(lambda: r.remote("Calculator") and not panel(), 5), "an app opened from a panel shows up here")
        u.PostMessageW(r.remote("Calculator")[0], 0x10, 0, 0)
        time.sleep(0.6)
        tap("b:com.apple.menuextra.clock")
        check(count("BARPRESS com.apple.menuextra.clock") == 0, "the clock is only to look at")
        m = menu(lambda: tap("m:File"), "New Note")
        check("New Note\t⌘N" in m and "Undo" not in m, "a menu of the app in front opens here", m)
        check(bool(r.seen("MENUPICK com.fake.notes serial=7 index=1")), "and what you pick is pressed on the Mac")
        m = menu(lambda: tap("b:com.fake.tool", True), "Show in the system tray")
        check(
            "Right-click it on the Mac" in m and "[x] Show on the Porthole page" in m,
            "right-clicking an item offers where to show it",
            m,
        )
        check(
            until(lambda: "com.fake.tool" in tray() and "bar.t.com.fake.tool=1" in sett(), 2),
            "and puts it in the tray",
        )
        event("com.fake.tool", 0x400)
        check(
            bool(r.seen("BARPRESS com.fake.tool right=0", 3)) and bool(until(panel, 4)),
            "a tray icon opens its panel too",
        )
        P = panel()
        q = wrect(P)
        pos = [int(v) for v in POS.split(",")]
        check(q[1] + q[3] <= pos[1] + 1000 and q[1] >= pos[1], "above the taskbar", str(q))
        u.PostMessageW(P, 0x100, 27, 1)
        check(until(lambda: not u.IsWindow(P), 3), "Escape closes it")
        old = tray()[BAT][3]
        tap("b:" + SND)
        check(
            until(lambda: tray()[BAT][3] != old and "Battery 15%, 40 min left" in tray()[BAT][2], 3),
            "the battery icon follows the Mac",
            tray()[BAT][2],
        )
        shot(L, "bar_low", True)
        tap("gear")
        check(bool(until(lambda: spot("o:place=bottom"), 2)), "the settings open")
        shot(L, "bar_settings", True)
        for k, v in (
            ("battery", "percent"),
            ("look", "both"),
            ("place", "bottom"),
            ("tray", "picture"),
            ("menus", "off"),
        ):
            tap(f"o:{k}={v}")
            check(until(lambda: f"bar.{k}={v}" in sett(), 2), f"{k} can be set to {v}")

        for _ in range(30):  # scroll down to it
            if spot("t:com.fake.tool") and spot("t:com.fake.tool")[1] < client(L)[1] - 30 * d:
                break
            redrawn(r, lambda: u.PostMessageW(L, 0x20A, (-60 & 0xFFFF) << 16, 0))
        old = set(tray())
        tap("t:com.fake.tool")
        check(until(lambda: "com.fake.tool" not in tray(), 2), "a tray icon can be switched off", str(old))
        tap("p:com.fake.tool")
        check(until(lambda: "bar.p.com.fake.tool=0" in sett(), 2), "and so can an item on the page")
        shot(L, "bar_settings2", True)
        tap("done")
        H = client(L)[1]
        low = lambda: spot("b:" + BAT) and spot("b:" + BAT)[1] > H - 100 * d
        check(
            until(lambda: low() and not spot("b:com.fake.tool") and not spot("m:File"), 2),
            "the page follows: at the bottom, without that item or the menus",
            read("hits.txt")[:600],
        )
        check(bool(r.seen("BARWATCH 5")), "and the Mac no longer reports the app in front")
        shot(L, "bar_bottom", True)
        u.PostMessageW(L, 0x10, 0, 0)
        check(until(lambda: not u.IsWindowVisible(L), 2), "the page closes")
        time.sleep(0.4)
        check(r.pc.poll() is None and set(tray()) == {BAT, CC}, "and Porthole stays in the tray")
        r.mac.terminate()
        r.mac.wait()
        check(
            until(lambda: "(reconnecting…)" in tray()[BAT][2], 6), "the icons show when the Mac is away", tray()[BAT][2]
        )
        r.startmac()
        check(until(lambda: "(reconnecting" not in tray()[BAT][2], 12), "and when it's back")
        check(count("BARWATCH 5") >= 1, "and the Mac is asked again")
        m = menu(lambda: event(BAT, 0x7B), "Quit Porthole")
        check("Menu bar settings…" in m and "Show Porthole" in m, "a tray icon has a menu", m)
        check(until(lambda: r.pc.poll() is not None, 4) and r.pc.returncode == 0, "from which Porthole can be quit")


def kids(h):
    out = []

    @C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def cb(x, _):
        out.append(x)
        return True

    u.EnumChildWindows(h, cb, 0)
    return out


def text2(h):
    b = C.create_unicode_buffer(300)
    u.SendMessageW(h, 0x0D, 300, C.cast(b, C.c_void_p).value)
    return b.value


def hidden_reconnect():
    """A window you hid must not pop back up by itself when the connection returns."""
    r, L, (N,) = start("hidere", NOTES)
    with r:
        key(N, 0x75, 0x40)
        I = until(lambda: r.remote("Ideas"), 5)[0]
        u.PostMessageW(N, 0x10, 0, 0)
        check(until(lambda: not u.IsWindow(N), 3), "one of two windows is hidden")
        r.mac.terminate()
        r.mac.wait()
        check(until(lambda: "reconnecting" in text(I), 5), "the connection drops", text(I))
        r.logp += "2"
        r.startmac()
        check(bool(r.seen(r"OPEN com\.fake\.notes", 12)), "it reconnects and asks for the app again")
        check(not until(lambda: r.remote("Shopping list"), 1.5), "the hidden window stays hidden")
        openapp(r, L, "com.fake.notes", "Shopping list")
        h = until(lambda: r.remote("Shopping list"), 5)
        check(bool(h) and until(lambda: corners_ok(h[0]), 4), "until you choose the app again")


def hostile():
    """The other computer sends thousands of broken and hostile messages. Porthole must shrug them off."""
    r, L, (N,) = start("hostile", NOTES)
    f = os.path.join(r.home, "pair.log")
    check("new" in open(f).read() and "CHANGED" not in open(f).read(), "an ordinary first pairing has no warning")
    with r:
        key(N, 0x77, 0x42)
        check(bool(r.seen("ATTACKED", 10)), "the burst was sent")
        check(
            until(lambda: text(N) == "Shopping list" and corners_ok(N), 10),
            "the window recovers, with the right picture",
            (text(N)[:40], corners(N) if u.IsWindow(N) else "gone"),
        )
        check(r.pc.poll() is None, "Porthole is still running", r.pc.poll())
        check(
            sorted(map(text, r.remote())) == ["Shopping list"],
            "no windows were conjured up",
            [text(h)[:30] for h in r.remote()],
        )
        key(N, 0x41, 0x1E)
        check(bool(r.seen(r"KEY 101 hid=04 down=1", 3)), "and typing still works")


def unseen():
    """Nothing is sent while the PC is locked or its screens are off."""
    r, L, (N,) = start("unseen", NOTES)
    n = lambda v: len(re.findall(rf"PAUSE 101 {v}", r.log()))
    with r:
        a, b = n(1), n(0)
        u.SendMessageW(L, 0x2B1, 7, 0)
        check(until(lambda: n(1) > a, 3), "locking the PC pauses the picture")
        u.SendMessageW(L, 0x2B1, 8, 0)
        check(until(lambda: n(0) > b, 3), "unlocking resumes it")
        check(until(lambda: corners_ok(N), 4), "with a good picture")
        a, b = n(1), n(0)
        u.SendMessageW(L, 0x2B1, 7, 0)
        until(lambda: n(1) > a, 3)
        u.SendMessageW(N, 0x06, 1, 0)
        check(until(lambda: n(0) > b, 3), "using a window resumes it too, whatever Windows reported")


def discovery():
    home = tempfile.mkdtemp(prefix="porthole_")
    ad = pc = None
    try:
        ad = subprocess.Popen(
            [os.path.join(B, "advertise.exe"), "Fake MacBook", "47800", "12"], stdout=subprocess.PIPE, text=True
        )
        check("registered" in ad.stdout.readline(), "test Mac is announced on the network")
        pc = subprocess.Popen(
            [os.path.join(B, "Porthole.exe")], env=dict(os.environ, PORTHOLE_HOME=home, PORTHOLE_TEST=POS)
        )
        f = os.path.join(home, "found.log")
        check(
            bool(
                until(
                    lambda: os.path.exists(f) and re.search(r"Fake MacBook .+ 47800", open(f, encoding="utf-8").read()),
                    8,
                )
            ),
            "Porthole finds it without typing an address",
        )
        r = type("R", (Rig,), {"__init__": lambda s: None})()
        r.pc = pc
        time.sleep(0.3)
        shot(r.launcher(), "discovered", True)
    finally:
        for p in (pc, ad):
            if p and p.poll() is None:
                p.terminate()
                p.wait(5)
        shutil.rmtree(home, ignore_errors=True)


def macvideo():
    """Video recorded from a real Mac's encoder, played through the whole app."""
    os.environ["PORTHOLE_REPLAY"] = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")
    r, L, (N,) = start("macvideo", NOTES)
    with r:
        for w, t in ((800, 600), (1000, 700)):
            if w != 800:
                resize(N, w, t)
            check(bool(r.seen(f"REPLAYED {w}x{t}", 5)), f"{w}x{t}: every frame was sent")
            check(until(lambda: corners_ok(N), 4), "colours and edges are right")

            def newest():
                im = shot(N, "macvideo")
                W, T = im.size
                blue = lambda x: near(im.getpixel((x * W // w, 230 * T // t)), (20, 120, 240))
                return blue(60 + (39 * 7) % 300 + 55) and not blue(60 + (38 * 7) % 300 + 2)

            check(
                until(newest, 4),
                "the newest frame is showing, with none held back",
            )
        check(not errors(r), "no decoder errors " + errors(r)[-300:])
        check("KEYFRAME" not in r.log(), "nothing had to be sent again")


def lifecycle():
    r, L, (N, K) = start("life", NOTES, CALC)
    with r:
        r.mac.terminate()
        r.mac.wait()
        check(until(lambda: "reconnecting" in text(N), 5), "if the connection drops the window says so", text(N))
        r.logp += "2"
        r.startmac()
        check(bool(r.seen(r"HELLO .*trusted=1", 12)), "it reconnects by itself without pairing again")
        check(until(lambda: text(N) == "Shopping list", 6), "windows come back after reconnecting", text(N))
        check(until(lambda: corners_ok(N) and corners_ok(K), 4), "pictures are right after reconnecting")
        u.SendMessageW(K, 0x8000 + 50, 3, 0)
        check(bool(r.seen(r"CLOSE 201")), "'Close window on the Mac' asks the Mac to close it")
        check(until(lambda: not u.IsWindow(K), 3), "and the window goes away")
        check(bool(u.IsWindow(N)), "the other app stays open")
        u.PostMessageW(L, 0x10, 0, 0)
        time.sleep(0.3)
        check(r.pc.poll() is None, "closing the launcher keeps mirrored windows open")
        u.PostMessageW(N, 0x10, 0, 0)
        check(until(lambda: r.pc.poll() is not None, 5), "hiding the last window quits Porthole")
        check(r.pc.poll() == 0, "it exits cleanly", r.pc.poll())
        check(not r.seen("CLOSE 101", 0.2), "and the window stays open on the Mac")


def refused():
    r = Rig("huge", ["--huge-hello"])
    r.viewer()
    check(
        bool(r.seen("HELLO")) and bool(r.seen(r"\bEND\b", 3)) and not r.seen("STILL THERE", 0.2),
        "a huge message from a computer that isn't trusted yet is refused",
    )
    check(r.pc.poll() is None, "and does no harm")
    r.close()
    r = Rig("other")
    open(os.path.join(r.home, "hosts.txt"), "w").write("ab" * 32 + f"\t127.0.0.1\t{PORT}\tMy Mac\n")
    r.viewer()
    f = os.path.join(r.home, "pair.log")
    check(
        until(lambda: os.path.exists(f) and "CHANGED" in open(f).read(), 5),
        "there's a warning when a different computer answers at a paired one's address",
    )
    check(not r.seen("READY", 0.3), "and it isn't trusted")
    r.close()
    r = Rig("ref", ["--no-pairing"])
    L = r.viewer()
    check(bool(r.seen("REFUSED")), "a Mac that isn't in pairing mode refuses strangers")
    time.sleep(0.4)
    check(not r.remote(vis=False), "and nothing opens")
    shot(L, "refused", True)
    r.close()


def mitm():
    r = Rig("mitm", ["--wrong-code"])
    L = r.viewer()
    check(bool(r.seen("CODE")), "the attacker's pairing attempt really happened")
    time.sleep(0.5)
    shot(L, "mitm", True)
    check(
        bool(r.seen("END|PAIR REJECTED")) and not r.seen("PAIRED|READY", 0.3), "an interfered-with pairing is stopped"
    )
    check(not os.path.exists(os.path.join(r.home, "hosts.txt")), "and nothing is trusted")
    r.close()


if __name__ == "__main__":
    ALL = [
        "first_run",
        "sharpness",
        "resizing",
        "input_",
        "typing",
        "altgr",
        "mackeys",
        "clipboard",
        "menus",
        "hiding",
        "desktops",
        "menubar",
        "hidden_reconnect",
        "hostile",
        "unseen",
        "discovery",
        "macvideo",
        "lifecycle",
        "refused",
        "mitm",
    ]
    if sys.argv[1:] == ["--list"]:
        print(*ALL)
        sys.exit()
    t = time.time()
    sel = sys.argv[1:] or ALL
    for s in sel:
        try:
            globals()[s]()
        except Exception as e:
            import traceback

            traceback.print_exc()
            check(False, s + " crashed: " + repr(e))
    print(f"{n - len(fails)} passed, {len(fails)} failed in {time.time() - t:.0f}s")
    sys.exit(bool(fails))
