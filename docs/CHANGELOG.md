# HaloPad release notes

Player-facing changes by release. Validation for each release is in the
[status log](STATUS.md).

- **Unreleased (main): Halo 2 (2004 original Xbox) edition preview.** Adds **Halo 2**
  as a third card on the edition picker beside **Halo: Combat Evolved (Xbox)** and
  **Halo Custom Edition (PC)**. Imports your own 2004 retail Halo 2 original Xbox disc
  image (`.iso` or `.xiso`, build `02.09.27.09809`, no title updates) into an isolated
  `Documents/Halo 2` folder with strict `default.xbe` SHA-256 and map-checksum checks.
  Runs `kirklandsig/halo2-decompiled` (`d46f161d`, GPL-3.0-or-later) ahead of time on
  native Apple ARM64 with zero JIT, Metal via MoltenVK 1.4.2 (Apache-2.0), and minimal
  LGPL-2.1 FFmpeg 7.1.1 for Bink intro films and WMA music. Includes Widescreen 16:9
  and Classic 4:3 framing, live **⋯ › Fill Screen**, **⋯ › System Link…** (LAN
  discovery and manual peer IPs), 4-controller split-screen with CoreHaptics rumble,
  keyboard/mouse support on Mac Catalyst, sub-pixel touch aiming, isolated saves with
  automatic pre-update backups, and background thread/audio parking. Halo: Combat
  Evolved (OpenCE 410) and Halo Custom Edition (PC) remain unchanged. See
  [Halo 2 status](HALO2-STATUS.md) and [Halo 2 licensing](HALO2-LICENSING.md).
- **0.3.18: OpenCE 410, network version 44.** Updates the Xbox engine to current
  OpenCE. Hosts send maps to joiners faster, co-op cutscenes are fixed (including
  on dedicated servers and when skipped), public games a player hosts have text
  chat, the server browser sorts by players, and AI is removed from units marked
  dead. Overshield colors and the first-person shield effect are fixed. OpenCE's
  new Steam Workshop sign-in is Android-only; on HaloPad its screen lists nothing.
  The PC Custom Edition engine is unchanged.
- **0.3.17: right on a TV.** When an iPad shows HaloPad on a TV or monitor as an
  extended display, the game comes up the right way up and fills the screen.
- **0.3.16: OpenCE 359, network version 44.** Updates the Xbox engine for current
  OpenCE multiplayer: players can stand on and ride moving vehicles, Map Sharing
  offers MCC map packages automatically, and dedicated servers support `!switch`
  team changes. Upstream also fixes Xbox spatial audio, Android multiplayer geometry
  and several renderer state and out-of-memory cases; HaloPad's own renderer host
  gets the matching frame-buffer reuse fix. HaloPad also reports window
  focus so input keeps working on OpenCE's newer engines, sizes the game from its
  own window (Split View, Stage Manager, external displays), and adds **Show Touch
  Controls** to bring touch back while a controller is connected. The PC Custom
  Edition engine is unchanged.
- **0.3.15: OpenCE 343, network version 41.** Updates the Xbox engine
  for current OpenCE multiplayer, including its newer server admission and voting
  messages. Updates HaloPad's graphics and native host adapters while retaining
  Original/Sharper rendering. The PC Custom Edition engine is unchanged.
- **0.3.14: builds finish when Apple's icon tool crashes.** On some Macs, Xcode's
  `actool` crashed while compiling HaloPad's Mac app icon and stopped the build at
  its last step ([padmint#220](https://github.com/chrissotraidis/padmint/issues/220)).
  HaloPad now falls back to a plain app icon and finishes. The Xbox engine is
  unchanged: still OpenCE 294, network version 39.
- **0.3.13: OpenCE 294 and network version 39.** Adds native HTTPS
  support for OpenCE's dedicated server browser. Includes upstream's fix for plasma
  rifles and plasma pistols that could not fire in Gun Game, plus the Recon and
  Fishsticks controller layouts. See [validation status](STATUS.md) for tested paths.
- **0.3.12: OpenCE 273 and network version 38.** Updates the Xbox engine
  for current multiplayer compatibility, with upstream game-mode, co-op, texture
  and visibility fixes. See [validation status](STATUS.md) for tested paths.
- **0.3.11: OpenCE 244 and current multiplayer compatibility.** Updates the Xbox edition
  to network version 32, with upstream co-op, rendering, audio and map-sharing fixes.
  Files now accepts discs reported as generic disk images, and copied read-only resources
  no longer stop signing during a build. Rebuild and install over your current app.
- **0.3.10: current OpenCE multiplayer and automatic map downloads.** The Xbox edition uses
  OpenCE 208 (network version 29), downloads missing custom maps and resources from sharing
  peers, and finds compatible HaloPad games on the same local network automatically. The
  compatibility policy now requires the engine's actual protocol. Includes upstream's voice
  packet and postgame-menu fixes. Rebuild through PadMint or sync your GitHub fork and run
  the workflow again; install over your existing app to keep its data.
- **0.3.9: building both editions works again.** 0.3.8 stopped at its last step, packaging the
  Custom Edition game files, when you chose the PC installer. Xbox-only builds were not affected.
- **0.3.8: OpenCE updates no longer break your build.** Each HaloPad release builds the exact OpenCE
  engine it was tested with. Online compatibility follows the corrected rules in
  [Updating HaloPad](PLAYER_GUIDE.md#updating-halopad). The Xbox edition also builds
  [without a Mac](PLAYER_GUIDE.md#on-windows-linux-or-any-computer).
- **0.3.6: corrected Wine setup.** Homebrew disabled its Wine package; follow the
  [Wine installation guide](INSTALL-WINE.md).

Earlier changes are on the [releases page](https://github.com/chrissotraidis/projectreach/releases).
