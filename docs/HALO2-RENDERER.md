# HaloPad + Halo 2 Renderer Decision (H6)

Status: **PASS — MoltenVK (v1.4.2, Apache-2.0) + HaloPad `H2MetalView` (`CAMetalLayer`) selected and verified byte-for-byte against software reference (`HALO2_PORT_GRAPHICS_CHECK=1`: 0 differing pixels) and visually matched against H2 reference on Main Menu & Campaign Level 1.**

## Options Compared

### Option 1: Vulkan via MoltenVK + HaloPad Metal Presentation (Selected)

- **How Halo 2 renders (`ref/halo2-decompiled/port/graphics/` & `port/window/window_backend.h`):**
  - Halo 2 has **two** backends: Vulkan (`port/graphics/graphics_vulkan.c`, `port/graphics/vulkan/`) and a CPU software rasterizer (`port/graphics/graphics_software.c`). It has **no OpenGL ES backend**.
  - Crucially, Halo 2's Vulkan backend renders **off-screen** and hands completed BGRA8 frames to `struct port_window_backend::show(pixels, width, height, pitch, picture)` (`port/window/window_backend.h:63`). It does **not** require a Vulkan swapchain (`VK_EXT_metal_surface`) when hosted inside HaloPad.
  - On Apple Silicon, MoltenVK (`libMoltenVK.dylib`, v1.4.2) translates Halo 2's SPIR-V shaders and Vulkan commands directly to Apple Metal.
  - Upstream's `port/macos/host/metal_source.c` hooks `MTLDevice`'s `newLibraryWithSource:options:completionHandler:` to replace `[[clang::optnone]]` on MoltenVK's `spvFMul`/`spvFAdd`/`spvFSub`/`spvMulExtended` helpers with `inline __attribute__((always_inline))` plus `#pragma METAL fp math_mode(safe)` and `#pragma METAL fp contract(off)`, giving full GPU speed while keeping exact Xbox rounding.
  - HaloPad's `port/halo2/h2_apple_window.m` implements `port_window_library_backend` directly on a `CAMetalLayer`-backed `UIView`, uploading each completed BGRA8 frame to an `MTLTexture` and presenting an aspect-fit quad — **zero SDL2 dependency**, identical on Mac Catalyst and iOS.
- **License:** MoltenVK is **Apache-2.0** (`/opt/homebrew/Cellar/molten-vk/1.4.2/LICENSE`), compatible with both MIT (HaloPad) and GPL-3.0-or-later (`halo2-decompiled`).

### Option 2: Port Halo 2 to HaloPad's ANGLE / Metal Path (Rejected)

- HaloPad's OpenCE renderer (`docs/XBOX-ENGINE.md`) translates OpenGL ES 3.0 calls through ANGLE onto Metal (`port/xbox/xg_gl.c`).
- Halo 2's `port/graphics/` has **no OpenGL ES backend** — its NV2A combiner/shader generator outputs SPIR-V directly for Vulkan (`port/graphics/vulkan/`).
- Porting Halo 2 to ANGLE/GLES would require writing and maintaining a brand-new NV2A->GLSL/GLES3 backend (thousands of lines of shader translation, render-pass state, stencil/depth/combiner parity) only to translate GLES *back* to Metal via ANGLE, losing parity with upstream Vulkan fixes and risking shader precision bugs.

### Option 3: CPU Software Path (Fallback & Reference Only)

- `HALO2_PORT_GRAPHICS=software` runs Halo 2's CPU rasterizer (`port/graphics/graphics_software.c`).
- Useful as a deterministic visual reference and as an iOS Simulator / driver-debugging fallback when MoltenVK isn't available or a shader defect is suspected, but far too slow for real-time campaign play on mobile devices.

## Decision

**Use MoltenVK (Apache-2.0) for Halo 2's Vulkan off-screen renderer, paired with HaloPad's native `CAMetalLayer` Metal presentation (`port/halo2/h2_apple_window.m`) and upstream's strict-FP `metal_source.c` shader inlining.** Keep `HALO2_PORT_GRAPHICS=software` available as a diagnostic fallback and reference.

## Visual Parity Evidence (Verified With Retail Disc)

| Scene | H2 Reference (`Halo 2 Port.app`) | H5/H6 HaloPad Mac Catalyst | Verdict |
| --- | --- | --- | --- |
| Main Menu (`screen:0x6`) | `docs/artifacts/2026-12-29/halo2/H2/mainmenu_ref.png` (also `mainmenu_vc0.png`) | `docs/artifacts/2026-12-29/halo2/H5/mainmenu_halopad.png` | **PASS** (exact match; `HALO2_PORT_GRAPHICS_CHECK=1`: **0 differing pixels**) |
| Campaign Level 1 (`00a_introduction.map`) | `docs/artifacts/2026-12-29/halo2/H2/level1_ref.png` | `docs/artifacts/2026-12-29/halo2/H6/level1_halopad.png` (68,098 tris, 389 draws) | **PASS** (exact visual parity via MoltenVK → Metal) |

### Key Catalyst / iOS Bundle Finding

When `libMoltenVK.dylib` / `MoltenVK.framework` is `dlopen`'d inside a Mac Catalyst or iOS app bundle (rather than upstream's standalone macOS CLI loader), MoltenVK defaulted `MVK_CONFIG_SHADER_CONVERSION_FLIP_VERTEX_Y=0`, `MVK_CONFIG_FAST_MATH_ENABLED=0`, and `MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0`, causing positive-Y clip coordinates to miss Metal's inverted-Y viewport. Setting all three environment variables to `"1"` in `h2_ios_start()` (`port/halo2/h2_apple_window.m`) before `dlopen` restored exact upstream MSL codegen and achieved **0 differing pixels byte-for-byte** under `HALO2_PORT_GRAPHICS_CHECK=1`.
