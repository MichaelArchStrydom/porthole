# Security

## Reporting a problem

Please don't open a public issue for something that could let a stranger in. Use **Report a vulnerability** under this
repository's Security tab instead. I do this in my spare time, so it may take me a few days to answer.

Only the newest version gets fixes.

## What it protects against

**People on the internet.** The Mac only answers computers on a network it has joined itself, by Wi-Fi or cable, and
Tailscale devices while Tailscale is running. Everyone else is dropped before a byte is read. That includes other VPNs
and the router, because some routers make forwarded internet connections look like their own. If the Mac can't tell what
networks it's on, it answers nobody. The PC won't call an internet address either, and neither side asks the router to
open a port.

**People on your network.** The Mac refuses computers it doesn't know unless you've just chosen *Pair a New Computer…*.
Pairing shows six digits on both screens, and someone in the middle gets a one in a million guess at making them match.
After that both sides remember each other's key, and the PC warns you if a different computer answers. Until a computer
has proved who it is, it can only send small messages and gets cut off if it stalls.

**Someone listening in.** Connections use the Noise protocol (`Noise_XX_25519_AESGCM_SHA256`) with new keys every time.

**Programs on the Mac itself.** The Mac never answers itself. Otherwise a program without permission to record the screen
or type could borrow Porthole's.

**Typing into the wrong place.** What you type goes to the window you typed it in or nowhere.

**Passwords on the clipboard.** Anything a password manager marks as private isn't shared.

## What it doesn't protect against

- **A paired PC.** It can do anything you can do in the Mac's apps. You can remove one under *Paired Computers* in the
  Mac's menu.
- **Someone controlling your PC**, through malware or a remote control program. They get Porthole along with everything
  else.
- **A tunnel or remote control program inside your network** that makes an outsider look local. They would still have to
  pair.
- **Shared Wi-Fi.** In a café or a hotel, everybody there counts as local. They can reach the Mac but can't get in without
  pairing.
- **An unlocked Mac.** The screen stays on while a PC is connected, so the Mac doesn't lock itself. Lock it by hand (⌃⌘Q)
  if other people can get to it.
- **Malware already running under your account**, on either computer.

Nobody outside the project has reviewed any of this, and most of the code was written with AI. The tests include
attempts to break both sides (`tests/hostprobe.cpp`, and the `hostile` and `mitm` tests in `tests/e2e.py`), but that isn't
the same as an audit.
