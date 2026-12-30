# Building HaloPad from source

PadMint and the GitHub workflow run these commands for you. Use them only if you work on HaloPad
itself. You need an Apple silicon Mac with Xcode 26 or later. Both-edition builds also need
[Wine](INSTALL-WINE.md).

```sh
# Xbox editions (Halo: CE + Halo 2): add your disc(s) in HaloPad after installing.
brew install cmake ninja lld llvm llvm@22 lld@22 sdl3
scripts/builder/build.sh --xbox-only --mac --zip HaloPad-Xbox.zip
scripts/builder/build.sh --xbox-only --ipa HaloPad-Xbox.ipa

# All three editions (PC Custom Edition + Xbox CE + Halo 2): install Wine too.
brew install sevenzip winetricks llvm lld llvm@22 lld@22 cmake ninja sdl3
scripts/builder/build.sh /path/to/HaloCESetup.exe --xbox --mac --zip HaloPad.zip
scripts/builder/build.sh /path/to/HaloCESetup.exe --xbox --ipa HaloPad.ipa
```

The builder downloads this release's recorded [OpenCE](https://github.com/OpenCommunityEdition/OpenCE)
engine and pinned ANGLE renderer, plus (whenever `llvm@22` and `lld@22` are installed, or forced with
`--halo2`; pass `--no-halo2` to omit) the pinned [halo2-decompiled](https://github.com/kirklandsig/halo2-decompiled)
engine (`config/halo2-engine.lock.json`), pinned MoltenVK (`config/halo2-moltenvk.lock.json`), and
minimal LGPL FFmpeg (`config/halo2-ffmpeg.lock.json`) from their own repositories; none of that upstream
code is committed to HaloPad. For PC builds it downloads Bungie's free 1.10 update, checks the PC files
by hash, translates the game and creates your product ID locally. The first Xbox build needs about 35 GB
free. Repeated builds reuse verified work when the inputs match.

For experiments, `--xbox-latest` builds upstream's newest OpenCE engine (a failure stops without
substituting another), `--xbox-release-record FILE` replays an exact saved candidate, and
`HALOPAD_XBOX_PINNED=1` keeps the older reviewed development pin. Use only one of these at a time.
[Xbox engine](XBOX-ENGINE.md) covers Halo: CE's tested disc (USA, maps build `01.10.12.2276`) and
lower-level `scripts/xbox/build-ios.sh` steps. [Halo 2 iOS execution](HALO2-IOS-EXECUTION.md),
[Halo 2 renderer](HALO2-RENDERER.md), and [Halo 2 status](HALO2-STATUS.md) cover Halo 2's 2004 retail
disc (`02.09.27.09809`), zero-JIT AOT pipeline (`scripts/halo2/build-apple.py`), and verification evidence.

Before committing, run `scripts/check-repo-safety.sh`. It checks that no game files, executables,
signing material or private build folders are tracked.
