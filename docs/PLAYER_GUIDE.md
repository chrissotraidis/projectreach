# HaloPad player guide

Everything a player needs to build, install, update and play HaloPad. The
[README](../README.md) has the short version.

![HaloPad at Halo's main menu in the iPad Simulator, with the HaloPad three-dot menu button in the corner](images/halopad-menu.jpg)

*HaloPad at Halo's own main menu. iPhone 14, iPad Pro and Apple silicon Mac builds play local and online.*

## What you need

HaloPad plays three editions of Halo: **Halo: Combat Evolved (Xbox)**, **Halo 2 (Xbox)**, and **Halo Custom Edition (PC)**. **Start with an Xbox edition.** It has the full campaign, builds on any computer (CE), and needs only your own retail disc image.

### Xbox edition: one disc image file

You need a disc image of **Halo: Combat Evolved for the original Xbox**, the 2001 game for the
first Xbox console.

| | |
| --- | --- |
| **The game** | Halo: Combat Evolved, original Xbox (2001) |
| **The file** | Ends in `.iso` or `.xiso`. Use it as it is. If it came inside a `.zip`, `.7z` or `.rar`, unpack it first |
| **Best choice** | The USA (NTSC) version, often named `Halo - Combat Evolved (USA)`. This is the one tested on iPhone, iPad and Mac |
| **Other regions** | OpenCE, the engine HaloPad uses, says European (PAL) and other versions work. HaloPad has only been tested with the USA version |
| **Free space** | About 2 GB on the device you play on for the maps HaloPad copies out, plus room for the file itself while you add it |

**These will not work for the Halo: Combat Evolved Xbox edition:** Halo for PC, Halo: Custom Edition, Halo: Combat Evolved Anniversary,
the Master Chief Collection, Halo 2 (use the **Halo 2** edition card instead) or any later Halo, and versions for Xbox 360, Xbox One or
Xbox Series consoles.

### Halo 2 edition: one original Xbox (2004) retail disc image

You need a disc image of **Halo 2 for the original Xbox (2004 retail, no title updates)**.

| | |
| --- | --- |
| **The game** | Halo 2, original Xbox (2004 retail, build `02.09.27.09809`, no title updates) |
| **The file** | Trimmed `.xiso` or full Redump `.iso`, added directly on the Halo 2 card |
| **Required files copied** | `default.xbe`, `maps/` (including `maps/fonts/`), and `bink/` into `Documents/Halo 2` |
| **Free space** | About 4 to 5 GB on the device you play on, plus space for the image while importing |

**These will not work for Halo 2:** Halo: Combat Evolved, Halo 2 title updates / other builds, Halo 2 for Vista/PC, Xbox 360, or the Master Chief Collection. HaloPad checks the retail `default.xbe` SHA-256 and map build before copying. Choose **Widescreen 16:9** or **Classic 4:3** on the Halo 2 card, and use **⋯ → Fill Screen** for live edge-to-edge display or **⋯ → System Link…** to see this device's IP address and add remote peer IPs across routers/VPNs. Controllers support up to 4-player split-screen with native dual-motor rumble (`CoreHaptics`). Halo 2 saves (`save/u`) stay in `Documents/Halo 2/save` and are backed up automatically before an engine pin change (excluding transient scratch caches). When `llvm@22` and `lld@22` are installed (`brew install llvm@22 lld@22`), `scripts/builder/build.sh --xbox-only` builds and caches Halo 2, MoltenVK, and minimal LGPL FFmpeg (for Bink intro films and WMA music) automatically alongside OpenCE.

Make the disc image from a Halo disc you own. If you already play Halo in the xemu Xbox emulator,
the file you use there works here too. HaloPad checks the file when you add it: a message that it
is "not an Xbox disc image" or "not Halo: Combat Evolved" means you picked the wrong file.

### PC edition (optional): Custom Edition

Add this only if you also want to join the Halo PC community's Custom Edition servers. It needs an
Apple silicon Mac to build, and these files in one folder:

- `HaloCESetup.exe`, the original Halo Custom Edition 1.00 installer. Do not use the 1.10 update
  patch; HaloPad downloads Bungie's free update for you.
- `product-key.txt`, a text file holding your Halo PC product key. Halo will not start without it.
- [Wine](INSTALL-WINE.md) installed on your Mac.

The retail Halo PC game (`halo.exe`) and the Master Chief Collection are not supported.

### A device to play on

- **iPhone or iPad** with iOS or iPadOS 17.4 or later. Installing your own app on it requires
  Apple signing; the [install guide](INSTALL-IPHONE.md) explains it.
- **Mac** with Apple silicon (M1 or newer) and macOS 14.4 or later. No Apple account needed.

## Build and install

Pick the path for the computer you have. Both are free.

| Your computer | What you can build | How |
| --- | --- | --- |
| Mac with Apple silicon | Xbox edition, or both editions | [PadMint](#on-an-apple-silicon-mac) |
| Windows, Linux, an Intel Mac, or anything else | Xbox edition | [GitHub, in your browser](#on-windows-linux-or-any-computer) |

[HaloPad 0.3.18](https://github.com/chrissotraidis/projectreach/releases/tag/v0.3.18)
builds OpenCE 410 (network version 44), with dedicated server browsing through native HTTPS.
Custom Edition 1.10 remains available in combined builds. See the
[status log](STATUS.md) for validation and untested coverage.

### On an Apple silicon Mac

1. Install **Xcode** (version 26 or later) from the Mac App Store and open it once to finish setup.
2. Download [PadMint](https://github.com/chrissotraidis/padmint/releases/latest) (0.4.12 or later)
   and open it.
3. Select **HaloPad**, then choose where you will play: iPhone/iPad or Mac.
4. Choose your game file:
   - **Xbox edition only:** your `.iso` or `.xiso`. No PC installer, product key or Wine needed.
   - **Both editions:** `HaloCESetup.exe`, with `product-key.txt` in the same folder.
5. Let PadMint build. It tells you if a tool is missing and how to install it. The first build
   needs about 35 GB of free space and takes the longest.
6. **Mac:** unzip the app and open it. **iPhone/iPad:** sign and install the IPA with the
   [install guide](INSTALL-IPHONE.md).
7. [Add your Xbox disc](#add-your-xbox-disc) inside the app.

If you built both editions, PadMint also makes a **HaloPad game data** folder. Copy its
`Halo-CE.halopad.zip` to your device, open HaloPad, choose Custom Edition, then
**Choose Prepared Package…**.

**Your build is yours alone.** It contains Halo game code, so never share or upload it.

### On Windows, Linux or any computer

The Xbox edition can be built without your game files. You add your disc inside the app after
installing it, so GitHub can build the app for you on its free Mac computers. This works for
iPhone, iPad and Mac. Custom Edition still needs an Apple silicon Mac.

1. Sign in to GitHub and **Fork** this repository. Your copy is public, like this one.
2. In your fork, open **Actions**, enable workflows if asked, choose **Build HaloPad (Xbox edition)**
   and click **Run workflow**. It takes about 15 minutes.
3. Open the finished run and download its artifact. It holds the versioned HaloPad iOS IPA,
   Mac ZIP and `SHA256SUMS`, and GitHub keeps it for 7 days.
4. Install the IPA with [Sideloadly](https://sideloadly.io) (Windows or Mac) or another tool that
   signs with your own Apple ID, or follow the [install guide](INSTALL-IPHONE.md). On a Mac,
   unzip the Mac app and open it.
5. [Add your Xbox disc](#add-your-xbox-disc) inside the app.

The build uses the OpenCE engine recorded for this release, and no secrets, accounts or game files.

### Add your Xbox disc

You do this once per Xbox edition, after installing.

1. Put your `.iso` or `.xiso` where HaloPad can reach it. On iPhone or iPad, copy it into the
   **Files** app. On a Mac, anywhere works.
2. Open HaloPad. On the edition picker, choose **Add Your Xbox Disc** (for Halo: Combat Evolved)
   or **Add Your Halo 2 Disc** (for Halo 2), then **Choose Disc Image**, and select your file.
3. Wait while HaloPad verifies and copies the game files (about 2 GB for Halo: CE, about 4 to 5 GB
   for Halo 2). Then press **Play Xbox** or **Play Halo 2**.

HaloPad keeps its own copy of the files in separate folders (`Documents/Xbox` and `Documents/Halo 2`),
so you can delete the disc image afterward to save space. If your build has only the Xbox editions,
Custom Edition shows **Not included in this build**; **Add Custom Edition…** explains how to build
Custom Edition later.

### Updating HaloPad

**Always install the new version over the old app. Never delete HaloPad first:** deleting it
deletes your saves, profiles and imported maps. On iPhone and iPad, sign the update with the same
identity or Apple ID you used before.

- **PadMint:** update the HaloPad recipe, build again with the same game file you chose before,
  and install over the existing app.
- **GitHub:** press **Sync fork** on your fork, run the workflow again, and install the new IPA
  over the old one.

If you already play Custom Edition, rebuild **both editions** to keep it available.
The device install script now stops an Xbox-only replacement when it finds your
Custom Edition game files; other signing tools may not perform this check.

**Online play requires compatible game engines.** Each HaloPad release builds the OpenCE
revision recorded in `config/xbox-release.json`. HaloPad 0.3.18 builds OpenCE
410, network version 44. **Updates…** on the edition picker shows your installed
engine and network version.

HaloPad 0.3.16 and 0.3.17 also use network version 44, so they still play with
0.3.18 and current OpenCE games. OpenCE 410 additionally plays with network
version 43 outside MCC maps. Updating from 0.3.15 or earlier requires a rebuilt
app; refreshing the signed network policy cannot upgrade an older engine.

HaloPad's corrected policy keeps each engine on its actual network version. A signed compatibility
file cannot add features such as custom-map downloading or make an older engine understand a changed
protocol. If another player uses a different network version, both players need builds with matching
versions. Install a HaloPad update to get its newer engine and features. The campaign never expires;
Xbox checkpoints may need a level restart after an engine change.

## What is HaloPad?

HaloPad (the codebase is Project Reach) brings three editions of Halo to iPhone, iPad
and Apple silicon Macs: **Halo: Combat Evolved (Xbox)**, **Halo 2 (Xbox)**, and **Halo Custom Edition (PC)**.
At launch it opens a picker so you can choose which edition to play.

| | Halo: Combat Evolved (Xbox) | Halo 2 (Xbox) | Halo Custom Edition (PC) |
| --- | --- | --- | --- |
| Your files | Your original Xbox (2001) disc image (`.iso` or `.xiso`), added in the app | Your original Xbox (2004 retail) disc image (`.iso` or `.xiso`), added in the app | Your Custom Edition installer and product key |
| Campaign | The original Xbox campaign | The original Xbox campaign (all 15 missions) + 2-player co-op | No |
| Multiplayer | Internet and system link games of up to 128 players (OpenCE) | 12 multiplayer maps, up to 4-player split-screen, and System Link LAN (auto discovery + manual peer IPs) | Community-run Custom Edition servers and LAN, alongside PC players |
| Runs on | iPhone, iPad and Mac | Apple silicon Mac, iPad and iPhone (Simulators verified; device build audited) | iPhone, iPad and Mac |
| Build on | Any computer: PadMint on a Mac, or GitHub | Any computer: PadMint on a Mac, or GitHub (`llvm@22` + `lld@22`) | An Apple silicon Mac with PadMint |
| How it runs | [OpenCE](https://github.com/OpenCommunityEdition/OpenCE), drawn with Metal through ANGLE | [halo2-decompiled](https://github.com/kirklandsig/halo2-decompiled), zero-JIT AOT ARM64 + NEON vertex engine, drawn with Metal through MoltenVK + LGPL FFmpeg (Bink/WMA) | Your own `haloce.exe` 1.10, translated from x86 to native ARM64 ahead of time |

For Custom Edition, HaloPad supplies the Windows services the game expects: Direct3D 9 rendered through
Metal, DirectInput mapped to touch and controllers, audio, files, the registry and Winsock networking.
Nothing is compiled on the device, so none of the editions need JIT. All three editions share the touch
controls and the ⋯ menu, and each keeps its own saves and data folder.

## Playing

Create a Halo profile, then play Campaign, Split-Screen, or Multiplayer through the game's own menus.

- **⋯ menu:** shared across all three editions: touch settings, controller guide, display options,
  **Report a Problem**, **Share Diagnostic Log** and **Switch Edition**. Custom Edition adds keyboard
  and chat, join by address and custom maps; both Xbox editions add **System Link…**, and Halo 2 adds
  a live **Fill Screen** toggle
- **Touch:** move and resize the overlay; tune look speed in **Controls › Look Speed & Touch Settings**.
  Halo 2 uses direct 1:1 sub-pixel touch aiming (`HALO2_PORT_WINDOW_MOUSE_AIM=1`)
- **Mac:** keyboard and mouse as on a PC. The pointer locks while you play. In Custom Edition **Esc**
  opens Halo's menu and frees it; in both Xbox editions **F12** frees or recaptures it. Then click ⋯
  for the menu, including **Switch Edition**. Aim too fast or slow? **⋯ › Controls › Mouse Speed**
- **Controllers:** connect before opening HaloPad for the most reliable result. Up to 4 controllers work
  simultaneously in Halo 2 split-screen, with native dual-motor `CoreHaptics` rumble. In menus the D-pad
  moves, **A** selects, **B** goes back and **Menu** pauses. Halo: CE's "Button 6" pickup is **RB**
- **Leaving a match:** **⋯ › Open Leave Game Menu…**, then **Leave Game** (or Pause → Save and Quit / End Game in Halo 2)
- **Display & widescreen:** in Halo: CE, 800 × 600 (4:3) is default and 1280 × 720 is widescreen; in
  Halo 2, pick **Widescreen 16:9** (default) or **Classic 4:3** on the Halo 2 card and toggle **⋯ › Fill Screen** anytime
- **Recording:** play a warm-up match on the same map first, so new effects don't hitch on camera
