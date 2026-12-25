# Cinema (0.1.0 Alpha)

In-game camera, pose, and animation editor for Skyrim Special Edition and Anniversary Edition, with optional OStim Standalone integration via **OCinema**.

> **Alpha notice:** Back up your saves and custom animation files before testing.

## Components
- **Cinema (`CinemaEngine.dll`)** - core camera, pose editor, mirror and foot-pin tools, timeline playback, and HKX/framework export presets.
- **OCinema (`OCinema.dll`, optional)** - opens the Cinema editor inside OStim Standalone scenes and adds the OStim export preset.
- **BTS (`bts/`, WIP)** - authoring layer source; not shipped as a separate DLL in 0.1.0 Alpha.

## Branches
- **`main`** - Skyrim SE 1.5.97 release source (`F4c_R7`, `CinemaEngine.dll` `4CE194B8` + `OCinema.dll` `5F4B28D0`).
- **`ae-1.6.1170`** - Skyrim AE 1.6.1170 release source (`F4c_R6_AE3`, `CinemaEngine.dll` `E0C53D41` + `OCinema.dll` `2D337170`).

## Supported Versions & Requirements
- **Skyrim SE 1.5.97** - SKSE64 2.0.20 + Address Library for 1.5.97.
- **Skyrim AE 1.6.1170** - SKSE64 for 1.6.1170 + Address Library (All-in-One for 1.6).
- **Optional:** OStim Standalone (matching game version) for OCinema.
- **Optional (HKX playback):** Animation Injector (see Known Issues below).

Do not mix SE and AE binaries.

## Installation (Release FOMOD)
Install `Cinema 0.1.0 Alpha - SE 1.5.97 and AE 1.6.1170.zip` through MO2 or Vortex:
1. Choose your Skyrim version (`SE 1.5.97` or `AE 1.6.1170`).
2. Optionally enable **OCinema** (marked Recommended if `OStim.esp` is active).
3. Enable `CinemaEngine.esp`.

Release SHA-256: `B1E3AACFAC284B08D9C88209AD2711F0DD29F5E7FCC13D862486E657348E95B2`

## Known Issues (0.1.0 Alpha)
- **Exported HKX playback:** tested only with development builds of Animation Injector. Official Animation Injector 1.1.9 does not yet expose `AnimationInjector_DrainCinemaCallbacksV1`.
- **Newly exported HKX:** requires restarting the game before the clip can be loaded and played back.
- **OStim export:** close the game, rerun Pandora, and restart after exporting a new OStim scene.
- **Mirror / Pin on SE:** thigh mirror (unnamed-node skeleton chains) and pin-root tolerance were verified in-game on AE; SE carries the same code and has not yet been re-verified in-game for those two actions.
- **Installer testing:** FOMOD logic passed simulated checks and MO2 installation locally; Vortex installation has not yet been tested.

## Source Sync Note (0.1.0 Alpha)
The 0.1.0 Alpha release DLLs were built from patched working overlays on top of the main repository tree. On each branch, the matching release overlay sources are synced into `cinema/src/` and `ocinema/src/`. Any extra flat-overlay files added during the Alpha build cycle are placed alongside their matching subdirectory paths in `cinema/src/`.

## Third-Party Notices
See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). `extern/CommonLibSSE-NG` is vendored under its MIT license (see `extern/CommonLibSSE-NG/LICENSE`).

## License
This project (**Cinema**, **OCinema**, and **BTS** source code) is licensed under the **GNU General Public License v3.0** (`GPL-3.0-or-later`). See [LICENSE](LICENSE) for the full text.

- **Third-party dependencies:** Libraries and notices in `extern/` and `THIRD_PARTY_NOTICES.md` remain under their respective licenses.
- **Animation Injector:** Not bundled in this repository or in the FOMOD installer. Integration is optional at runtime for HKX playback compatibility.
- **Game assets:** Vanilla Skyrim/Bethesda assets (including `BTSAssets` markers) are **not** included in this repository and are excluded from the GPL-3.0 license.
