<p align="center">
  <img src="assets/mrl_logo.png" alt="MRL Pad's logo" width="520"/>
</p>

<h1 align="center">MRL Pad's</h1>
<p align="center">
  <b>Use PS5, Xbox, Switch, PC and Buzz! controllers on a jailbroken PS4.</b><br>
  A background daemon plus a companion app for GoldHEN.<br>
  Made by <b>Moryle</b> · <a href="https://discord.gg/4rtd39HbH">Join the Discord</a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Version-1.4.2-blueviolet?style=for-the-badge" alt="Version 1.4.2"/>
  <img src="https://img.shields.io/badge/GoldHEN-2.4b18.10%2B-0070D1?style=for-the-badge" alt="GoldHEN 2.4b18.10+"/>
  <img src="https://img.shields.io/badge/Platform-PS4-blue?style=for-the-badge" alt="PS4"/>
  <img src="https://img.shields.io/badge/License-MIT-orange?style=for-the-badge" alt="MIT"/>
  <a href="https://discord.gg/4rtd39HbH"><img src="https://img.shields.io/badge/Discord-Join%20the%20server-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Join the Discord"/></a>
</p>

---

## Contents

1. [What it does](#what-it-does)
2. [Screenshots](#screenshots)
3. [Supported controllers](#supported-controllers)
4. [What you need](#what-you-need)
5. [Install, step by step](#install-step-by-step)
6. [Using your controllers](#using-your-controllers)
7. [Buzz! controllers](#buzz-controllers)
8. [Updating](#updating)
9. [Troubleshooting](#troubleshooting)
10. [Uninstalling](#uninstalling)
11. [Building from source](#building-from-source)
12. [Community & help](#community--help)
13. [Credits](#credits)
14. [License](#license)

---

## What it does

MRL Pad's runs in the background on your PS4 and makes other controllers look
like real PS4 controllers (DualShock 4). That means they work **everywhere**: the
home screen, the quick menu, sign-in, settings and every game.

- **Plug and play:** connect a controller and it works. No game patches.
- **Several players:** each controller becomes its own player, with its own
  PS4 profile.
- **Companion app:** see what's connected, test every button, set colours for
  DualSense lightbars, adjust deadzones and remap buttons.
- **Pop-ups with pictures:** when a controller connects or disconnects you see
  which kind it is (Buzz!, PS5, PS4, Xbox or Switch).
- **Updates itself:** new versions download automatically from GitHub.

---

## Screenshots

<p align="center">
  <b>PS4 Home Screen</b><br>
  <img src="assets/screenshots/mrl_ps4_home.jpg" width="85%" alt="MRL Pad's on the PS4 home screen"/>
</p>

<p align="center">
  <b>Your Controllers & Live Buzz! Tester</b><br>
  <img src="assets/screenshots/mrl_controllers.jpg" width="85%" alt="Controllers screen with a Buzz! hub, a DualSense and an Xbox controller"/>
</p>

<p align="center">
  <b>Color Studio (DualSense Lightbar)</b><br>
  <img src="assets/screenshots/mrl_color_studio.jpg" width="85%" alt="Color Studio tab"/>
</p>

<p align="center">
  <b>Settings (Applied Live)</b><br>
  <img src="assets/screenshots/mrl_settings.jpg" width="85%" alt="Settings tab"/>
</p>

<p align="center">
  <b>Input Tester & Stick-Drift Calibration</b><br>
  <img src="assets/screenshots/mrl_input_tester.jpg" width="85%" alt="Input Tester tab"/>
</p>

<p align="center">
  <b>System Info</b><br>
  <img src="assets/screenshots/mrl_system_info.jpg" width="85%" alt="System info tab"/>
</p>

---

## Supported controllers

| Controller | Connection | Notes |
| :--- | :---: | :--- |
| **PS5 DualSense / DualSense Edge** | Bluetooth | Lightbar, battery, adaptive triggers, speaker, motion. FW 9.00 or newer. |
| **Xbox Series X\|S, Xbox One, Xbox 360** | USB | Official and most third-party pads (PowerA, PDP, 8BitDo, Razer, Hori…). |
| **PC gamepads (XInput / DirectInput)** | USB | Logitech F310/F710, 8BitDo, generic USB pads. Buttons can be remapped in the app. |
| **Nintendo Switch Pro and Switch pads** | USB | Positional or by-letter button layout. Motion supported. |
| **PS3 DualShock 3** | USB | |
| **Google Stadia** | USB | |
| **Sony Buzz! buzzers** (wired and wireless hubs) | USB | Up to 4 buzzers per hub, each its own handset. See [Buzz! controllers](#buzz-controllers). |

---

## What you need

| | |
| :--- | :--- |
| **PS4** | Jailbroken, firmware 5.05 up to 13.52 and newer. |
| **GoldHEN** | **2.4b18.10 or newer** (2.4b18.12 or newer recommended). Older versions can't start background payloads properly. |
| **GoldHEN setting** | *Settings → GoldHEN → PayLoader → Enable AutoRun* switched **on**, so MRL Pad's starts with the console. |

USB controllers work on every supported firmware. The DualSense over Bluetooth
needs firmware 9.00 or newer.

---

## Install, step by step

1. **Download** `MRL_Pads.pkg` from the [Releases](../../releases) page.
2. **Copy it to your PS4**, either way:
   - **USB stick:** put `MRL_Pads.pkg` in the root of a FAT32/exFAT stick and plug
     it into the PS4, **or**
   - **FTP:** with GoldHEN's FTP server on, upload it to `/data/pkg/`
     (for example with FileZilla, port `2121`).
3. **Install it:** on the PS4 open *Settings → GoldHEN → Package Installer*
   (or *Debug Settings → Game → Package Installer*) and pick `MRL_Pads.pkg`.
4. **Open MRL Pad's** from the home screen. The first time, it sets itself up:
   it copies the background daemon to `/data/payloads/morylepad.bin` and adds it
   to GoldHEN's auto-start list.
5. **Restart the PS4 completely** (not Rest Mode).
6. A pop-up **"MorylePad Daemon v1.4.2 Active"** appears after boot. Plug in or pair
   your controllers. Done.

> [!TIP]
> **Pairing a PS5 DualSense:** with the controller off, hold **Create** + **PS**
> until the light flashes, then on the PS4 go to *Settings → Devices →
> Bluetooth Devices* and pick *Wireless Controller*.

---

## Using your controllers

- **New controller:** press its PS button (or any button) and pick a profile on
  the PS4's *"Who is using this controller?"* screen, just like a real DualShock 4.
- **No PS button?** On pads without one, **Share + D-Pad Down** works as the PS
  button, and **Share + D-Pad Up** clicks the touchpad (on Xbox pads, Share is
  the Back/View button).
- **The app's tabs:**
  - **Controllers** – everything connected, battery levels and per-controller settings.
  - **Color Studio / DualSense Pro** – lightbar colours, brightness, triggers and speaker.
  - **Settings** – deadzones, trigger threshold, bumper/trigger swap, Switch layout,
    back-button action, pop-ups.
  - **Tester** – live view of sticks, triggers and buttons, rumble test and stick-drift
    calibration. Press **L2** for the Buzz! tester.
- Changes in the app apply right away; no restart needed.

---

## Buzz! controllers

<p align="center">
  <img src="assets/screenshots/mrl_buzz_tester.jpg" width="85%" alt="Buzz! tester with four buzzers"/>
</p>

- Plug in the Buzz! USB hub (wired or wireless), then **press any button on a
  buzzer** to make it join. Buzzers without batteries simply stay out.
- Buzzers join the profile that's already signed in, **without** the profile
  picker, so they never take that profile away from your normal controller.
  Unplugging the hub doesn't affect your other controllers.
- **Test them:** in the app, select the Buzz! row on *Controllers* (or press **L2**
  on *Tester*). Each buzzer lights up the colour you press.

**Button map** (what the PS4 sees):

| Buzzer | PS4 button |
| :--- | :--- |
| Red (big buzzer) | Cross ✕ |
| Blue | D-Pad Left |
| Orange | D-Pad Right |
| Green | D-Pad Up |
| Yellow | D-Pad Down |
| Red + Blue + Yellow | PS button |
| Blue + Yellow | Circle ○ (back) |
| Blue + Green | Options |

**For PS2 Buzz! games in the PS4's PS2 emulator:** those games read the buzzers
directly, which the emulator can't pass through. MRL Pad's writes every buzzer's
state to `/data/morylepad/buzz.state` so a game's emulator script can read each
buzzer separately:

```
MRLBUZZ1 seq=<n> word=<hex> conn=<hex>
```

- `word`: 20 bits, buzzer *h* in bits *h×5 … h×5+4* (red, yellow, green, orange, blue).
- `conn`: bit *h* is set when buzzer *h* has joined.
- `seq`: goes up on every write (every change, and every 250 ms). If it stops
  moving, the daemon isn't running.

---

## Updating

**Automatic:** every time you open MRL Pad's it starts with **"Checking for
updates…"**. If nothing is new (or you're offline) it goes straight in. If there
is a new version, it shows a download screen with a progress bar, saves the
update to `/data/pkg/MRL_Pads.pkg`, and tells you when it's ready. Then:

1. Open GoldHEN's **Package Installer** and install `MRL_Pads.pkg`.
2. Open MRL Pad's once (it copies the new daemon).
3. **Restart the PS4.** The background daemon only changes on a restart.

**By hand:** download `MRL_Pads.pkg` from [Releases](../../releases) and follow the
same three steps.

---

## Troubleshooting

| Problem | What to do |
| :--- | :--- |
| No "Daemon Active" pop-up after boot | Check that *PayLoader → Enable AutoRun* is on, and that GoldHEN is 2.4b18.10 or newer. Open the app once more and restart. |
| A new feature isn't working after an update | The old daemon is still running. Restart the PS4 completely (not Rest Mode). |
| Controller not detected | Try another cable or port. Then send the log (below) with your controller's name in an issue. |
| Pop-ups show a blank icon | Add `notification_icons = 0` under `[General]` in `/data/morylepad/morylepad.ini`. |
| Stick drifts | *Tester* tab → stick-drift calibration, or raise the deadzone in *Settings*. |

**Logs and settings** are in `/data/morylepad/` on the PS4 (reachable over FTP):

- `morylepad.log` – what the daemon did this boot (`morylepad.prev.log` is the boot before).
- `morylepad.ini` – settings.
- `controllers/<VID>_<PID>.ini` – button mappings for PC/HID pads.

Need help? Ask in the [Discord server](https://discord.gg/4rtd39HbH), or open an
[issue](../../issues). Either way, attach `morylepad.log`.

---

## Uninstalling

1. Delete the **MRL Pad's** app from the PS4 home screen.
2. Over FTP, delete `/data/payloads/morylepad.bin` and remove the
   `morylepad.bin` line from `/data/GoldHEN/payloads.ini`.
3. Optionally delete the `/data/morylepad/` folder (settings and logs).
4. Restart the PS4.

---

## Building from source

**You need (Windows):**

- [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)
- LLVM (`clang`, `ld.lld`)
- .NET 8 SDK or newer (for `PkgTool.Core`)
- Python 3

By default the build scripts look for the toolchain in
`%USERPROFILE%\.tools\ps4\OpenOrbis\PS4Toolchain` and LLVM in
`%USERPROFILE%\.tools\llvm18\bin`. Set `OO_PS4_TOOLCHAIN` and `LLVM_BIN` to use
other folders.

```powershell
# Daemon only -> bin\morylepad.bin
.\build_daemon.ps1

# Daemon + app -> bin\MRL_Pads.pkg (builds the daemon too)
.\build_app.ps1
```

The version number lives in `version.properties` (`set_version.ps1` updates it).

**Project layout:**

| Folder | What's in it |
| :--- | :--- |
| `daemon/` | The background daemon (USB, Bluetooth, virtual DualShock 4, Buzz!). |
| `app/` | The companion app and its PS4 package files. |
| `profiles/` | Ready-made button mappings for many USB pads. |
| `tools/ui_preview/` | Renders the app's screens on a PC, for working on the UI without a PS4. |

---

## Community & help

Come hang out, show your setup, ask questions or get help with problems on the
**[MRL Pad's Discord server](https://discord.gg/4rtd39HbH)**. Everyone's welcome.

Bugs and controller requests are also welcome as [GitHub issues](../../issues).

---

## Credits

- **MRL Pad's** is made by **Moryle** (Discord: `moryle__`).
- It is built on [**OneFamily**](https://github.com/ChiricoG/OneFamily)
  by **Gianmarco Chirico**, released under the MIT License. Most of the controller
  support comes from that project.
- **[Diram1x](https://github.com/Diramix)** – research on PS4 Bluetooth allowlist
  patching and DualSense wireless communication.
- The [OpenOrbis](https://github.com/OpenOrbis) toolchain and the GoldHEN team.

---

## License

MIT License – see [LICENSE](LICENSE). Keep the license file and these credits if
you share or change this project.
