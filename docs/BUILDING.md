# Building HaloPad from source

PadMint and the GitHub workflow run these commands for you. Use them only if you work on HaloPad
itself. You need an Apple silicon Mac with Xcode 26 or later. Both-edition builds also need
[Wine](INSTALL-WINE.md).

```sh
# Xbox edition only: add your disc in HaloPad after installing.
brew install cmake ninja lld llvm sdl3
scripts/builder/build.sh --xbox-only --mac --zip HaloPad-Xbox.zip
scripts/builder/build.sh --xbox-only --ipa HaloPad-Xbox.ipa

# Both editions: install Wine with the guide above, plus the PC tools.
brew install sevenzip winetricks llvm lld cmake ninja sdl3
scripts/builder/build.sh /path/to/HaloCESetup.exe --xbox --mac --zip HaloPad.zip
scripts/builder/build.sh /path/to/HaloCESetup.exe --xbox --ipa HaloPad.ipa
```

The builder downloads this release's recorded [OpenCE](https://github.com/OpenCommunityEdition/OpenCE)
engine and the pinned ANGLE renderer from their own repositories and builds them; none of that code is
part of HaloPad. For PC builds it downloads Bungie's free 1.10 update, checks the PC files by hash,
translates the game and creates your product ID locally. The first Xbox build needs about 35 GB free.
Repeated builds reuse verified work when the inputs match.

For experiments, `--xbox-latest` builds upstream's newest engine (a failure stops without substituting
another), `--xbox-release-record FILE` replays an exact saved candidate, and
`HALOPAD_XBOX_PINNED=1` keeps the older reviewed development pin. Use only one of these at a time.
[Xbox engine](XBOX-ENGINE.md) covers the tested disc (USA, maps build `01.10.12.2276`) and the
lower-level `scripts/xbox/build-ios.sh` steps.

Before committing, run `scripts/check-repo-safety.sh`. It checks that no game files, executables,
signing material or private build folders are tracked.
