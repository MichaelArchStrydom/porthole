"""By hand, while nobody is using the PC: the menu bar with real tray icons, real focus and real menus, against the fake Mac.
Unlike e2e.py this shows windows on the screen and takes the focus for about 15 seconds. It waits until the PC has been idle for
IDLE seconds (first argument, default 60), and stops as soon as somebody touches the mouse or keyboard."""

import ctypes as C, ctypes.wintypes as W, os, subprocess, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import e2e
from e2e import u, k, check, until, Rig, click, client, wrect, shot, barfiles

s32 = C.windll.shell32
u.GetForegroundWindow.restype = W.HWND


class LI(C.Structure):
    _fields_ = [("n", W.UINT), ("t", W.DWORD)]


class NI(C.Structure):
    _fields_ = [("n", W.DWORD), ("h", W.HWND), ("id", W.UINT), ("g", C.c_byte * 16)]


def lastinput():
    l = LI(8, 0)
    u.GetLastInputInfo(C.byref(l))
    return l.t


idle = lambda: ((k.GetTickCount() - lastinput()) & 0xFFFFFFFF) / 1000


class Touched(Exception):
    pass


want = float(sys.argv[1]) if len(sys.argv) > 1 else 60
end = time.time() + (float(sys.argv[2]) if len(sys.argv) > 2 else 500)
while idle() < want:
    if time.time() > end:
        print("NOT RUN: the PC was in use the whole time")
        sys.exit(3)
    time.sleep(1)
mine = lastinput()


def nudge():  # an unused key, so that Windows lets this script choose the front window
    global mine
    ok()
    u.keybd_event(0xE8, 0, 0, 0)
    u.keybd_event(0xE8, 0, 2, 0)
    time.sleep(0.05)
    mine = lastinput()


def ok():
    if lastinput() != mine:
        raise Touched()


def front(h):
    nudge()
    u.SetForegroundWindow(h)
    return until(lambda: u.GetForegroundWindow() == h, 1)


def num(key):
    f = 2166136261
    for c in key.encode():
        f = (f ^ c) * 16777619 & 0xFFFFFFFF
    return 0x100 + f % 0xF000


before = u.GetForegroundWindow()
r = Rig("realbar", ["--bar"])
CC, BAT = "com.apple.menuextra.controlcenter", "com.apple.menuextra.battery"
read = lambda f: open(os.path.join(r.home, f), encoding="utf-8").read()


def viewer():
    r.pc = subprocess.Popen(
        [os.path.join(e2e.B, "Porthole.exe"), "--connect", f"127.0.0.1:{e2e.PORT}"],
        env=dict({a: b for a, b in os.environ.items() if a != "PORTHOLE_TEST"}, PORTHOLE_HOME=r.home),
    )
    return until(r.launcher, 5)


def spot(key):
    try:
        return next(
            (
                ((int(a) + int(c)) // 2, (int(b) + int(d)) // 2)
                for a, b, c, d, n in (l.split(" ", 4) for l in read("hits.txt").splitlines())
                if n == key
            ),
            None,
        )
    except OSError:
        return None


try:
    barfiles(r.home)
    open(os.path.join(r.home, "settings.txt"), "w").write("clipboard=off\n")
    L = viewer()
    r.seen(r"CODE (\d{6})", 6)
    time.sleep(0.5)
    d = u.GetDpiForWindow(L) / 96
    click(L, 100 * d, 288 * d)
    check(bool(r.seen("BARWATCH 7", 5)), "connected")
    ok()
    T = r.wins("PortholeTray")[0]

    def where(key):
        n = NI(C.sizeof(NI), T, num(key))
        q = W.RECT()
        return (q.left, q.top, q.right, q.bottom) if s32.Shell_NotifyIconGetRect(C.byref(n), C.byref(q)) == 0 else None

    check(until(lambda: where(CC) and where(BAT), 5), "Windows has both tray icons", str((where(CC), where(BAT))))
    print("      they are at", where(BAT), where(CC))
    panel = lambda: next((h for h in r.remote("") if client(h)[1] > 300), None)
    event = lambda key, e, x=0, y=0: u.PostMessageW(T, 0x8000 + 60, (y & 0xFFFF) << 16 | x & 0xFFFF, num(key) << 16 | e)
    check(front(L), "the page can be brought to the front")
    p = until(lambda: spot("b:" + CC), 3)
    click(L, *p)
    P = until(panel, 4)
    check(bool(P) and until(lambda: u.GetForegroundWindow() == P, 1), "a panel opened from the page takes the focus")
    time.sleep(0.3)
    shot(P, "real_panel")
    ok()
    front(L)
    check(bool(r.seen("BARCLOSE")) and until(lambda: not u.IsWindow(P), 3), "a click on another window closes it")
    time.sleep(0.7)
    ok()
    event(CC, 0x400)
    P = until(panel, 4)
    check(bool(P) and until(lambda: u.GetForegroundWindow() == P, 1), "a panel opened from the tray takes the focus")
    q = wrect(P)
    a = where(CC)
    wa = W.RECT()
    u.SystemParametersInfoW(0x30, 0, C.byref(wa), 0)
    print("      panel", q, "icon", a, "free screen", (wa.left, wa.top, wa.right, wa.bottom))
    check(
        q[0] >= wa.left and q[1] >= wa.top and q[0] + q[2] <= wa.right and q[1] + q[3] <= wa.bottom,
        "it's all on the screen, clear of the taskbar",
    )
    u.PostMessageW(P, 0x100, 27, 1)
    check(until(lambda: not u.IsWindow(P), 3), "Escape closes it")
    time.sleep(0.7)
    ok()
    if before and u.IsWindow(before) and front(before):
        event(BAT, 0x400)
        P = until(panel, 4)
        check(bool(P), "it opens while another program is in front, too")
        time.sleep(0.4)
        print("      and took the focus:", u.GetForegroundWindow() == P)
        check(u.IsWindow(P) and u.IsWindowVisible(P), "and stays open")
        u.PostMessageW(P, 0x10, 0, 0)
        check(until(lambda: not u.IsWindow(P), 3), "until closed")
        time.sleep(0.7)
        ok()
    u.PostMessageW(L, 0x10, 0, 0)
    check(until(lambda: not u.IsWindowVisible(L), 2) and r.pc.poll() is None, "closing the page leaves it in the tray")
    nudge()

    def menus():
        out = []

        @C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
        def cb(h, _):
            b = C.create_unicode_buffer(16)
            u.GetClassNameW(h, b, 16)
            p = W.DWORD()
            u.GetWindowThreadProcessId(h, C.byref(p))
            if b.value == "#32768" and p.value == r.pc.pid and u.IsWindowVisible(h):
                out.append(h)
            return True

        u.EnumWindows(cb, 0)
        return out

    a = where(BAT)
    event(BAT, 0x7B, a[0], a[1])
    M = until(menus, 3)
    check(bool(M), "the tray icon's menu opens")
    time.sleep(0.3)
    M and shot(M[0], "real_menu", True)
    # up to the last one, Quit Porthole
    for vk in (0x26, 0x0D):
        u.PostMessageW(T, 0x100, vk, 1)
        time.sleep(0.1)
    check(until(lambda: r.pc.poll() is not None, 4) and r.pc.returncode == 0, "Quit Porthole quits it")
    check(where(BAT) is None, "and takes its icons along")
except Touched:
    print("STOPPED: somebody started using the PC")
finally:
    if r.pc and r.pc.poll() is None:  # quit properly, or its tray icons stay behind
        for w in r.wins("PortholeLauncher"):
            u.PostMessageW(w, 0x10, 0, 0)
        time.sleep(0.3)
        for w in r.wins("PortholeTray"):
            u.PostMessageW(w, 0x1F, 0, 0)
            u.PostMessageW(w, 0x8000 + 60, 0, num(BAT) << 16 | 0x7B)
            time.sleep(0.6)
            [(u.PostMessageW(w, 0x100, vk, 1), time.sleep(0.1)) for vk in (0x26, 0x0D)]
        until(lambda: r.pc.poll() is not None, 3)
    if before and u.IsWindow(before) and lastinput() == mine:
        nudge()
        u.SetForegroundWindow(before)
    r.close()
    print(f"{e2e.n - len(e2e.fails)} passed, {len(e2e.fails)} failed")
