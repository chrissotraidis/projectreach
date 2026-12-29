# HaloPad + Halo 2 Performance Optimization Report (P2)

Measured on Apple M2 (Mac Catalyst sandboxed `HaloPad.app`, retail Halo 2 disc, Armory `01a_tutorial.map`, 300 heavy 3D frames, `HALO2_PORT_GRAPHICS_TIMES`).

## Optimizations Applied

1. **Fast-path host indirect calls (`port/halo2/pass/h2_host_bias.cpp`):**
   - Split `rewrite_indirect_call` into a predicted-hot host branch (`MD_prof` weight 1000:1) and a cold guest branch. Host function pointers (thousands of Vulkan `vkCmd*`, FFmpeg, and CoreAudio calls per frame) execute directly with zero `_h2_dispatch_lookup(0)` call and zero `x28` inline-asm save/restore barriers.
2. **Triple-buffered `MTLStorageModeShared` presentation ring (`port/halo2/h2_apple_window.m`):**
   - Replaced single `MTLTexture` with a 3-slot `MTLStorageModeShared` ring (`H2_TEX_RING = 3`), set `maximumDrawableCount = 3` and `displaySyncEnabled = NO` (Mac Catalyst) so Halo 2's own Xbox frame pacing never stalls on redundant layer vsync or GPU/CPU texture hazards.
3. **Host `-O3` & P-core QoS (`scripts/halo2/build-apple.py`, `port/halo2/h2_apple_window.m`):**
   - Compiled all 176 Apple host objects at `-O3` (preserving `-ffp-contract=off -fno-strict-aliasing -fwrapv` for bit-exact FP) without DWARF bloat, shrinking `libhalopad-halo2.a` from **21 MiB → 13 MiB (-38%)**.
   - Pinned the Halo 2 game thread to `QOS_CLASS_USER_INTERACTIVE` so Apple Silicon schedules it on Performance cores.
4. **Evaluated and rejected `HALO2_PORT_SECOND_THREAD=1`:**
   - Measured worse on Apple Silicon M2 (mean 23.9 FPS, p95 76.5 ms vs 30.0 FPS / 33.9 ms single-threaded) due to cross-core contention. Kept `HALO2_PORT_SECOND_THREAD=0`.

## Measured Before vs. After (Heavy 3D Armory Frames, n = 300)

| Metric | Baseline (`clean_base`) | Optimized (`opt_cool`) | Improvement |
| --- | ---: | ---: | ---: |
| **Frame Rate (median / mean)** | 30.0 / 29.9 FPS | **30.0 / 30.0 FPS** | Locked 30 FPS |
| **Total CPU / frame (median)** | 16.48 ms | **13.17 ms** | **-20.1%** |
| **Total CPU / frame (p95)** | 24.77 ms | **14.99 ms** | **-39.5%** |
| **Vulkan draw recording (`record`)** | 2.63 ms | **1.69 ms** | **-35.7%** |
| **Metal present (`present`, med / p95)** | 0.43 ms / 0.88 ms | **0.30 ms / 0.45–0.75 ms** | **-30.2% med / up to -48.9% p95** |
| **Vertex interpreter (`vertex`)** | 8.19 ms | **6.76 ms** | **-17.5%** |
| **Game AOT CPU (`game`)** | 2.43 ms | **1.75 ms** | **-28.0%** |
| **Archive size (`libhalopad-halo2.a`)** | 21 MiB | **13 MiB** | **-38.1%** |
| **`HALO2_PORT_GRAPHICS_CHECK=1`** | 0 differing pixels | **0 differing pixels** | Byte-for-byte exact |

Raw CSVs & logs: `docs/artifacts/2026-12-29/halo2-polish/P2/{clean_base,second_thread,opt_cool,opt_light}_times.txt` and `opt_check.log`.
