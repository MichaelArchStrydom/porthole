# Porthole

Use single Mac apps from a Windows PC. Every Mac window becomes a normal window on Windows, so you can move it, resize
it, snap it and alt-tab to it. It gets its own taskbar icon with a small Apple badge, so you can tell which ones are
really running on the Mac.

I wanted something like RustDesk, but for one window at a time instead of a whole desktop inside a box. I couldn't find
one I was happy with, so this is that. It isn't a fork of RustDesk or anything else, and it has no third-party
libraries. Encryption, video and networking all come from Windows and macOS.

![The Porthole window on the PC, with the Mac's menu bar and its apps](docs/images/apps.png)

*(The screenshots here are from the test Mac the automated tests use, which is why the apps look a bit plain.)*

This is version 0.1. I use it between my own PC and MacBook. That, plus the automated tests, is all the testing it has
had so far, so expect some rough edges.

## What it does

- Opens any Mac app, or a window that's already open, as its own window on the PC
- Right-click menus, dialogs and the app's own menus (File, Edit and so on)
- Mac shortcuts on a Windows keyboard, or Windows shortcuts inside Mac apps if you'd rather
- Copy and paste between the two (text, formatted text and pictures, not files yet)
- Shows windows from all your Mac desktops together, or one desktop at a time, and lets you name them
- Puts the Mac's menu bar on the PC: battery, Wi-Fi, Control Centre and the rest, also in the Windows system tray
- Works on your own network or over Tailscale, and nowhere else

No account, no server, no updater, no analytics.

## Will it work on my computers?

| | Tested | Should work, but I haven't tried it | Won't work |
|---|---|---|---|
| **Mac** | MacBook Pro 16" (M2 Pro), macOS 27.3 | Other Apple silicon Macs, Intel Macs, macOS 14 to 26 | macOS 13 or older |
| **PC** | Windows 11 Pro, Ryzen 7 7800X3D, RTX 3080, three monitors | Windows 10 (1809 or newer), AMD or Intel graphics, no graphics card at all, Windows on ARM | Windows 8 or older |
| **Connection** | Home Wi-Fi, Tailscale | Ethernet, a phone hotspot | The open internet |

More detail on the middle column:

- **Intel Macs:** it builds for Intel and passes its self-test through Rosetta. I don't have an Intel Mac to try the
  video on.
- **macOS 14 to 26:** it only uses features that exist in macOS 14, but the menu bar and desktops lean on things Apple
  doesn't document. Those are the parts most likely to misbehave on another version.
- **No graphics card (virtual machines and so on):** the tests pass with Windows' software drawing. It'll use more
  processor.
- **Windows N editions:** install Microsoft's free Media Feature Pack first, or it won't start.
- **Windows on ARM:** there's no ARM version, so it would run through Windows' own emulation.

It only goes one way. There's no Windows-apps-on-a-Mac, and nothing for Linux or phones. A Mac serves one PC at a time.

If you try it on something in the middle column, please open an issue and tell me how it went, even if it just worked.

## Setting it up

You need both halves: a small menu bar app on the Mac, and `Porthole.exe` on the PC.

### 1. The Mac

I'd build it yourself. It takes about a minute, and macOS complains less about apps made on the same Mac. In Terminal:

```sh
xcode-select --install        # only if you've never installed Apple's developer tools
git clone https://github.com/MichaelArchStrydom/porthole.git
cd porthole/mac
./make-signing-key.sh         # optional, see below
./build.sh
```

Then drag `mac/build/Porthole.app` into Applications and open it. It has no window, just an icon in the menu bar.

macOS will ask for some permissions, and it needs all of them:

- **Screen Recording**, to send a picture of the window
- **Accessibility**, to click, type and resize for you
- **Local Network**, and **incoming connections** if your firewall is on, so the PC can reach it

`make-signing-key.sh` makes a signing key that only exists on your Mac. Without it, macOS forgets those permissions each
time you rebuild. The downside is that any program already running under your account could use the key to pretend to be
Porthole. `./make-signing-key.sh --remove` deletes it.

<details>
<summary>Using the ready-made Mac app instead</summary>

Get `Porthole-mac.zip` from [Releases](../../releases), unzip it and move the app to Applications. It isn't signed
with a paid Apple developer account, so macOS will refuse to open it the first time. Go to System Settings, Privacy & Security,
scroll down and choose **Open Anyway**. You'll have to give it the permissions again after every update.

</details>

### 2. The PC

Download `Porthole.exe` from [Releases](../../releases) and run it. There's no installer. Windows may show a blue
"Windows protected your PC" box because the file isn't signed: choose **More info**, then **Run anyway**.

Or build it yourself with [Git for Windows](https://git-scm.com/download/win) and
[WinLibs](https://winlibs.com):

```sh
winget install Git.Git BrechtSanders.WinLibs.POSIX.UCRT
```

Open a new Git Bash window, go to this folder and run `./build.sh`. The result is `build/Porthole.exe`.

### 3. Pair them

Your Mac should show up in Porthole on the PC within a few seconds. Click it, check that both screens show the same six
digits, and say yes on both.

![Both screens show the same six digits](docs/images/pairing.png)

If it isn't listed, click Porthole's icon on the Mac to see its address and type that in. You'll need to do that with
Tailscale, because it doesn't pass on announcements.

## Using it

| On the PC | What happens |
|---|---|
| Click the icon at the left of a title bar, or press F10 | The app's own menus (File, Edit, …) |
| Right-click a title bar, or an app in the Porthole window | Like right-clicking it in the Dock: its windows, New Window, Show All, Quit. Hold Shift for Force Quit |
| Alt | ⌘ |
| Windows key | ⌥ (a quick tap still opens Start) |
| Ctrl | ⌃ |
| ⌘Space | Porthole's app search instead of Spotlight |
| ⌘M, ⌘H, ⌘\` | Minimise the window, minimise all the app's windows, next window |
| The X, or Alt+F4 | Hides the window on the PC. It stays open on the Mac |
| ⌘W | Closes the window for real |
| Alt+Tab, Win+Tab, Win+L, Win+Shift+S | Still belong to Windows |
| Right-click a Mac app in the taskbar, then Pin | Opens that Mac app directly next time |

To make the Windows key ⌘ instead, or to use Ctrl+C, Ctrl+V and friends inside Mac apps, open a Mac window's menu and
look under **Keyboard**.

**Keyboard layout.** Set the Mac to the same layout as your PC keyboard (System Settings, Keyboard, Input Sources). The
keys are sent by position, so if the two differ you'll get the Mac's letters. AltGr types the characters printed on
your keys.

**Desktops.** If the Mac has more than one, Porthole lists each with its apps. *All desktops* shows everything together
and switches the Mac over when you use a window. Picking one shows only that one. Point at a heading to rename it.

**Menu bar.** Click an item to open it on the PC, right-click to choose where it's shown. The gear button has the rest of
the settings. Windows hides new tray icons behind the ^ arrow, so drag them out if you want to see them all the time.
While there are tray icons, closing the Porthole window doesn't quit it. Right-click one and choose Quit Porthole.

**Copying from the Mac** needs one more permission on newer versions of macOS. Choose *Allow Copying to the PC…* in
Porthole's menu on the Mac.

![Settings for the Mac's menu bar](docs/images/settings.png)

## If something doesn't work

- **The PC can't find the Mac.** Check that Local Network is allowed for Porthole on the Mac (System Settings, Privacy &
  Security), and that both are on the same network. Guest Wi-Fi often keeps devices apart.
- **Windows open but stay black, or clicks do nothing.** Screen Recording or Accessibility is missing. If they're on but
  it still doesn't work, remove Porthole from those lists, add it again and reopen it.
- **"mfplat.dll was not found."** You have a Windows N edition. Install the Media Feature Pack under Optional features.
- **It connects but stops after a while.** The Mac has to be awake and unlocked. Porthole keeps the screen on while a PC
  is connected, but it can't stop a closed lid.
- **A window looks frozen.** Some apps, browsers most of all, stop drawing while their desktop isn't showing on the Mac.
  Click it.

## What's missing

- Sound
- Dragging or copying files
- Windows bigger than the Mac's own screen
- Opening Notification Centre, and typing into things opened from the menu bar

## Security

This thing can see and control your Mac, so here's the short version. [SECURITY.md](SECURITY.md) has the rest.

- Only computers on your own network or your Tailscale can connect, and only after you pair them on both screens.
- Everything is encrypted with fresh keys each time.
- A paired PC can do whatever you can do on the Mac. Only pair computers you trust.
- No security professional has looked at this. Don't use it anywhere that would be a disaster.

## AI

AI was used heavily for this project. Most of the code, the tests and these docs were written with AI. I decided
what it should do, ran it on my own machines, and sent back whatever was broken or annoying. If that puts you off, fair
enough. The code is all here to read.

## Contributing

Bug reports and pull requests are welcome. [CONTRIBUTING.md](CONTRIBUTING.md) explains how the code is laid out and how to
run the tests. [docs/PROTOCOL.md](docs/PROTOCOL.md) describes how the two halves talk, in case you want to write a third.

## Licence

[MIT](LICENSE). Do what you like with it, just keep the notice, and don't blame me if it breaks.

Apple, Mac and macOS belong to Apple. Windows belongs to Microsoft. This project has nothing to do with either of them.
