# Contributing

Bug reports are useful even without a fix, especially from a Mac or PC I don't have. Say which versions of macOS and
Windows you're on.

For anything bigger than a small fix, open an issue first so we don't both spend a weekend on it.

## Where things are

| Folder | What's in it |
|---|---|
| `core` | Encryption, the connection and the messages (C++) |
| `viewer` | The Windows app (C++, plain Win32 and Direct2D) |
| `mac` | The Mac app (Swift) |
| `docs/PROTOCOL.md` | How the two talk. If you change a message, change it here as well |
| `tests` | Everything below |

## Rules

- **No third-party libraries.** Only what comes with Windows and macOS. That's half the point of the project.
- Anything that comes from the other computer can be wrong or hostile. Check sizes, counts and numbers before using them.
- Never make it reachable from the internet: no relays, no port mapping, no loosening `isNear` in
  `mac/Sources/Channel.swift`.
- AI-written code is fine, given how this was made. You're still the one who has to have tested it.

## Building

See the README. On Windows, `./build.sh` in Git Bash. On the Mac, `mac/build.sh`, or `mac/build.sh --universal` for Apple
silicon and Intel in one app.

## Tests

On Windows:

```sh
pip install pillow
tests/run_all.sh
```

That builds everything and runs the real `Porthole.exe` against a pretend Mac. The windows open off-screen and never take
the focus, so you can keep working. It takes about half a minute. One test, `python tests/e2e.py menus` for example, also
works.

Set `LAYOUTS=1` to include the AltGr test, which loads a German keyboard layout into Windows for a moment. Set
`PORTHOLE_SOFTWARE=1` to draw without the graphics card.

Some are only for running by hand:

- `python tests/realbar.py` tries real tray icons and focus. It waits until nobody is using the PC.
- `python tests/stress.py` and `python tests/repeat_open.py` do the same thing over and over.
- `build/hostprobe.exe <the Mac's address>` tries to abuse the real Mac app the way a stranger on the network could.

On the Mac, `mac/build.sh` runs a self-test each time. The checks that need permissions run inside the app, and write
their results to `~/Library/Application Support/Porthole/capture-test.txt`:

```sh
open -n mac/build/Porthole.app --args --capturetest          # sharpness and sizes
open -n mac/build/Porthole.app --args --capturetest input    # typing, clicking, finding windows
open -n mac/build/Porthole.app --args --capturetest bar      # the menu bar
```

`input` opens windows and types into them, so leave the Mac alone while it runs.

## Style

C++ goes through `clang-format` and Swift through `swift-format`, with the settings in this folder. Python is `black` with
`-l 120`. Comments say why, not what.
