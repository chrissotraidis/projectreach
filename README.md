# HaloPad

<p align="center">
  <img src="assets/Assets.xcassets/AppIcon.appiconset/AppIcon.png" width="128" height="128" alt="HaloPad app icon">
</p>

<p align="center">
  <img alt="iOS and iPadOS 17.4 or later" src="https://img.shields.io/badge/iOS%20%2F%20iPadOS-17.4%2B-0A84FF?logo=apple">
  <img alt="macOS 14.4 or later on Apple silicon" src="https://img.shields.io/badge/macOS-14.4%2B%20Apple%20silicon-0A84FF?logo=apple">
  <img alt="Metal rendering" src="https://img.shields.io/badge/renderer-Metal-5E5CE6">
  <img alt="Decompilation port and static recompilation" src="https://img.shields.io/badge/game%20code-decomp%20port%20%2B%20static%20recompilation-FF9F0A">
  <img alt="Online matches of up to 128 players" src="https://img.shields.io/badge/online-up%20to%20128%20players-30D158">
  <img alt="Status: preview" src="https://img.shields.io/badge/status-preview-FFD60A">
  <img alt="Game data not included" src="https://img.shields.io/badge/game%20data-not%20included-FF453A">
  <a href="https://github.com/chrissotraidis/padmint"><img alt="Build HaloPad with PadMint" src="https://img.shields.io/badge/PadMint-build%20your%20own-3EB489"></a>
  <a href="https://discord.gg/xwHfUD2bxW"><img alt="Join the HaloPad Discord" src="https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?logo=discord&amp;logoColor=white"></a>
</p>

**Halo: Combat Evolved and Halo 2 on iPhone, iPad and Apple silicon Macs — original Xbox campaigns, split-screen, System Link, and online matches of up to 128 players.**
HaloPad brings touch controls, controller support with rumble, keyboard and mouse, and the
PC community's Custom Edition servers to Halo. Play with your own copy of the game.

HaloPad (the codebase is Project Reach) plays three editions. The Halo: Combat Evolved
Xbox edition runs [OpenCE](https://github.com/OpenCommunityEdition/OpenCE), the port of
the Xbox decompilation, built for Apple devices and drawn with Metal through
[ANGLE](https://chromium.googlesource.com/angle/angle). The experimental **Halo 2** Xbox
edition runs [halo2-decompiled](https://github.com/kirklandsig/halo2-decompiled) (pinned
commit, zero-JIT ahead-of-time ARM64 translation, Metal via [MoltenVK](https://github.com/KhronosGroup/MoltenVK),
and minimal LGPL FFmpeg for Bink intro films and WMA music). The optional PC edition
translates your own Halo Custom Edition 1.10 from x86 to native ARM64 ahead of time
with [SR](https://github.com/M-HT/SR), and HaloPad supplies the Windows services it
expects, including Direct3D 9 rendered through Metal. Nothing is compiled on the
device, so none of the editions need JIT. The touch overlay and ⋯ menu are adapted from
[SunPad](https://github.com/chrissotraidis/sunpad). See [full credits](docs/CREDITS.md)
and [Halo 2 licensing & architecture notes](docs/HALO2-LICENSING.md).

> [!IMPORTANT]
> **HaloPad does not include Halo, and there is no app to download.** You bring your own copy of
> the game and build the app yourself, for free. For most people that means one file, the Xbox
> disc image described below, and a build that mostly runs by itself. HaloPad is a preview:
> playable on real hardware, with frame pacing and some Xbox graphics still being tuned.

> [!NOTE]
> **AI disclosure:** HaloPad is developed with substantial AI assistance. The
> [status log](docs/STATUS.md) records what has actually been checked, and on which device.

<a id="build-and-install"></a>
## Get HaloPad

Start with the Xbox editions (**Halo: Combat Evolved** and **Halo 2**). They include both full
campaigns, build on any computer through GitHub Actions or on your Mac with PadMint, and need only
your own retail disc images.

You need:

- **For Halo: Combat Evolved (Xbox):** a disc image of **Halo: Combat Evolved for the original Xbox**
  (2001), ending in `.iso` or `.xiso` (USA/NTSC is the tested version), and about 2 GB free on the
  device you play on.
- **For Halo 2 (Xbox):** a disc image of **Halo 2 for the original Xbox** (2004 retail, build
  `02.09.27.09809`, no title updates), trimmed `.xiso` or full Redump `.iso`, and about 4 to 5 GB
  free on the device you play on. Make it from a disc you own; the file you use in xemu works too.
- an iPhone or iPad on iOS or iPadOS 17.4 or later, or an Apple silicon Mac on
  macOS 14.4 or later.

Halo for PC, Custom Edition, Anniversary, Halo 2 Vista/PC, Halo 2 title updates, Xbox 360/One/Series
versions and the Master Chief Collection don't work as Xbox disc images. The optional PC edition, for
Custom Edition servers, needs an Apple silicon Mac, the original `HaloCESetup.exe` 1.00 installer,
your product key and Wine. The [player guide](docs/PLAYER_GUIDE.md#what-you-need) has the full
requirements.

**On an Apple silicon Mac:** install Xcode 26 or later and open it once. Download
[PadMint](https://github.com/chrissotraidis/padmint/releases/latest) (0.4.12 or
later), select **HaloPad**, choose iPhone/iPad or Mac, and choose your `.iso` or
`.xiso` (or `HaloCESetup.exe` for both editions). The first build needs about
35 GB free. Unzip and open the Mac app, or sign and install the IPA with the
[install guide](docs/INSTALL-IPHONE.md).

<a id="on-windows-linux-or-any-computer"></a>
**On Windows, Linux or any computer:** fork this repository, open **Actions** in your
fork and run **Build HaloPad (Xbox edition)**. After about 15 minutes, download the
run's artifact, which holds the iOS IPA, the Mac ZIP and `SHA256SUMS` for 7 days.
Install the IPA with [Sideloadly](https://sideloadly.io) or another tool that signs
with your own Apple ID. Custom Edition still needs an Apple silicon Mac.

**Add your disc:** on iPhone or iPad, copy your disc image into the **Files** app.
Open HaloPad, choose **Add Your Xbox Disc** (for Halo: Combat Evolved) or **Add Your Halo 2 Disc**
(for Halo 2), pick your disc image, and wait while HaloPad verifies and copies what the game needs.
Then press **Play Xbox** or **Play Halo 2**. You can delete the disc image afterward. Each edition
keeps its own separate data folder and saves.

Your build contains Halo game code. Keep it for yourself and never share or upload it.

**Updating:** always install the new version over the old app. Never delete HaloPad
first, because that deletes your saves, profiles and imported maps. On iPhone and
iPad, sign the update with the same identity or Apple ID. With PadMint, build again
with the same game file. With GitHub, press **Sync fork** and run the workflow again.
If you play Custom Edition, rebuild both editions to keep it.

**Online play needs matching network versions.** HaloPad 0.4.0 builds OpenCE 410,
network version 44, so it plays with 0.3.16, 0.3.17, 0.3.18 and current OpenCE games.
**Updates…** on the edition picker shows your engine and network version. Updating
from 0.3.15 or earlier requires a rebuilt app. See
[updating HaloPad](docs/PLAYER_GUIDE.md#updating-halopad).

Every step, the GitHub route and Custom Edition setup are in the
[player guide](docs/PLAYER_GUIDE.md).

## Current status

**HaloPad 0.4.0** adds the **Halo 2 (2004 original Xbox)** edition alongside
OpenCE 410 (network version 44) and Halo Custom Edition 1.10. Halo 2 brings all 15
Campaign missions, all 12 Multiplayer maps, 2-player co-op & 4-player split-screen,
System Link LAN, Bink intro films & WMA music (minimal LGPL FFmpeg 7.1.1), Widescreen
16:9 / Classic 4:3, live Fill Screen, keyboard & mouse, CoreHaptics rumble, and sub-pixel
touch aiming with zero JIT. Both Mac Catalyst and iPhoneOS packages built and audited
cleanly on GitHub Actions (`macos-15`), and live Halo 2 gameplay passed on Apple silicon
Mac Catalyst and the iPad Pro 13-inch (M5) and iPhone 17 Pro Simulators; physical
iPhone/iPad testing for Halo 2 is pending. [HaloPad 0.3.18](https://github.com/chrissotraidis/projectreach/releases/tag/v0.3.18)
remains the latest published tag until `v0.4.0` is tagged.

| Area | Where it stands |
| --- | --- |
| **iPad** | iPad Pro 12.9" (6th gen) plays both editions, local and online |
| **iPhone** | iPhone 14 plays local matches, including 1280 × 720 widescreen. Slower in loading and busy scenes. Online play not fully tested |
| **Mac** | Both editions run on Apple silicon Macs with keyboard and mouse. Custom Edition lists public servers, and the Xbox edition imports your disc and plays the campaign |
| **Online** | Custom Edition joins public PC servers. The Xbox edition joins internet games through the decompilation's game browser |
| **Custom maps** | `.map` files import from the ⋯ menu. DLL mods (Chimera, OpenSauce, HAC2) do not load |
| **Xbox edition (Halo: CE)** | Preview. Campaign and multiplayer run on a physical iPad. Some textures and effects differ from the original |
| **Halo 2 edition (Xbox)** | Preview. All 15 Campaign missions, all 12 Multiplayer maps, 4-player split-screen, Bink intro films & WMA music, System Link LAN, keyboard/mouse, CoreHaptics rumble, 16:9 Widescreen and Fill Screen verified at 30 FPS on Apple silicon Mac Catalyst and iPad/iPhone Simulators (zero JIT). Physical iPhone/iPad testing pending |

**Known issues:** the first time a map, weapon or effect appears, play can hitch for
up to a second. Some Xbox textures look softer or different from the original. A few
players have seen a controller stop responding after reconnecting it. If that happens,
please share the diagnostic log. Changing Halo's resolution is tested on iPhone and
not yet on iPad, so 800 × 600 is the safest choice there. One player reports a crash
with Xbox **Original** graphics on an iPhone 17 Pro Max running iOS 27.2, where
**Sharper** works. It has not reproduced on the tested M2 iPad and remains unresolved.

See the [status log](docs/STATUS.md), [release notes](docs/CHANGELOG.md) and
[controls and menus](docs/PLAYER_GUIDE.md#playing).

## Frequently asked questions

<details>
<summary><strong>Which Halo file do I need?</strong></summary>

For **Halo: Combat Evolved (Xbox)**, a `.iso` or `.xiso` disc image of the 2001 original Xbox game
(ideally USA/NTSC). For **Halo 2 (Xbox)**, a `.iso` or `.xiso` disc image of the 2004 original Xbox
retail game (build `02.09.27.09809`, no title updates). For the **PC edition**, the original
`HaloCESetup.exe` Custom Edition installer plus your product key. Full details are
in [What you need](docs/PLAYER_GUIDE.md#what-you-need).

</details>

<details>
<summary><strong>Can I download an IPA?</strong></summary>

No public HaloPad IPA exists today. PadMint builds a personal IPA on your Mac, and
on any other computer GitHub can build the Xbox edition's IPA in your own fork
([steps](docs/PLAYER_GUIDE.md#on-windows-linux-or-any-computer)). The IPA is the app
only. Your disc image is added afterward and never goes inside it.

A simpler **download, install, add your disc, play** route is being evaluated. The
Xbox app still contains a compiled engine derived from the game, so leaving out the
maps does not settle the distribution question, and a public download also needs a
verified signing and installation route. Progress is tracked in
[installation delivery](docs/STATUS.md#installation-delivery).

</details>

<details>
<summary><strong>Do I need a paid Apple developer account?</strong></summary>

Not for the Mac app. On iPhone and iPad, HaloPad asks for the **Extended Virtual
Addressing** and **Increased Memory Limit** capabilities, because it reserves Halo's
full 32-bit address space. Sign with an Apple development profile that allows both.

The Xbox edition may not need them. On an iPad Pro (12.9-inch, 6th generation), the
same build signed without either capability opened and played its campaign. A free
Apple ID through Sideloadly or AltStore may be enough for the Xbox edition, but that
route and iPhones are not tested yet.

</details>

<details>
<summary><strong>Can I play online with people on PC?</strong></summary>

Yes. Custom Edition joins the community-run PC servers in Halo's own lobby. The Xbox
edition plays with other OpenCE players on PC, Linux and Android, up to 128 per
match. The two editions cannot play each other. OpenCE's voice chat works in
listen-only mode. You hear other players, but HaloPad does not use your microphone yet.

</details>

<details>
<summary><strong>Why can't I join someone's Xbox game?</strong></summary>

Check **Updates…** on the edition picker and compare your OpenCE network version with
the host's. HaloPad requires matching network versions. Reopening the app checks for
a newer signed policy, but cannot update the engine or add map downloading. If the
versions differ, install a HaloPad build with the matching engine. An OpenCE player
may also need to update. The server browser finds games through OpenCE's public
brokers. There is no HaloPad game server.

</details>

<details>
<summary><strong>Does it run on iPhone and Mac?</strong></summary>

Yes. An iPhone 14 has imported the game and played local matches, including in
widescreen. Loading and busy scenes are slower than on iPad for now. On Apple silicon
Macs with macOS 14.4 or later it is the same app as on iPad, with the same edition
picker and ⋯ menu, and it needs no Apple account.

</details>

<details>
<summary><strong>Is this an emulator?</strong></summary>

Not in the usual sense. Custom Edition's x86 code is translated to ARM64 ahead of time
and runs natively, with no JIT. Both Xbox editions are native ahead-of-time ARM64 ports of the
decompiled games (**OpenCE** for Halo: CE via ANGLE on Metal; **halo2-decompiled** for Halo 2 via
MoltenVK on Metal, with a zero-JIT NEON vertex evaluator). HaloPad supplies the input, audio,
windowing and networking services they call into.

</details>

<details>
<summary><strong>Can I use mods and custom maps?</strong></summary>

Custom `.map` files, yes: **⋯ › Add Custom Maps…**. The Xbox edition also downloads
missing custom maps and their resource maps from a sharing host and other players.
Downloading is on by default. **Settings › Network Setup › Map Sharing** controls it,
and the host must enable **Server Setup › Map Sharing › Share Maps**. Windows DLL mods
such as Chimera, OpenSauce and HAC2 cannot load into a translated game.

</details>

<details>
<summary><strong>Will updates keep my profile and saves?</strong></summary>

Yes, when you install over the existing app with the same signing. Never delete
HaloPad to update.

</details>

## Report a problem

Open **⋯ › Help › Report a Problem…**, which fills in your device and app build, or
[open an issue](https://github.com/chrissotraidis/projectreach/issues/new/choose) with
your device, iOS version, build, controls and what you did. Add the diagnostic log
from **⋯ › Help › Share Diagnostic Log…** or **Files › HaloPad › HaloPad Logs**. It
records controller, display, stall and crash events, never typed text, names, chat
or server addresses.

Never attach game files, maps, product keys, saved profiles, app packages or signing
material.

## Build and contribute

PadMint and the GitHub workflow run the build for you. To work on HaloPad itself,
use an Apple silicon Mac with Xcode 26 or later:

```sh
brew install cmake ninja lld llvm llvm@22 lld@22 sdl3
scripts/builder/build.sh --xbox-only --mac --zip HaloPad-Xbox.zip
```

The builder downloads this release's recorded OpenCE engine, pinned ANGLE renderer, pinned
`halo2-decompiled` commit, pinned MoltenVK, and minimal LGPL FFmpeg from their own repositories.
Run `scripts/check-repo-safety.sh` before committing.

[Build instructions](docs/BUILDING.md) · [Xbox engine](docs/XBOX-ENGINE.md) ·
[Halo 2 execution](docs/HALO2-IOS-EXECUTION.md) · [Halo 2 renderer](docs/HALO2-RENDERER.md) ·
[Halo 2 status](docs/HALO2-STATUS.md) · [Halo 2 licensing](docs/HALO2-LICENSING.md) ·
[Status](docs/STATUS.md) · [Journal](docs/JOURNAL.md) · [Execution model](docs/EXECUTION-MODEL.md) ·
[Graphics contract](docs/GRAPHICS-CONTRACT.md) · [D3D9 inventory](docs/D3D9-INVENTORY.md) ·
[Runtime and networking](docs/G3-RUNTIME.md)

## Community and support

[Join the Discord](https://discord.gg/xwHfUD2bxW) for setup help, testing and news.
It is shared with HaloPad's sibling projects, such as KartPad, BlueWake and MeleePad.

Found a bug? [Open an issue](https://github.com/chrissotraidis/projectreach/issues/new/choose)
with your device, its OS version and the steps that led to it.

## License

HaloPad's own code is released under the MIT License. See [LICENSE](LICENSE).
Upstream projects keep their own licenses and notices, and the license grants no
rights to Halo content. This repository does not claim a blanket license over
upstream work or Halo content. See [rights status](docs/RIGHTS-STATUS.md).

## Legal

HaloPad is an independent fan project. It is not affiliated with or endorsed by
Microsoft, Xbox or Halo Studios. Halo and Halo: Custom Edition are trademarks of
their respective owners. HaloPad grants no rights to Halo content. You need your own
legitimate copy and are responsible for the laws that apply to it. Upstream notes
that parts of the Xbox decompilation were reconstructed with help from leaked Bungie
material. The Xbox edition currently remains a personal build.
