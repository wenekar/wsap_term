# SIMD dispatch

`wsap_vtcore` uses AVX2, AVX-512, and NEON kernels on hot paths to accelerate line-feed bursts and scroll operations without requiring special build flags.

## x86-64 runtime selection

On x86-64 with GCC or Clang, `wsap_vtcore` compiles each kernel level with target attributes. The first call to `wsap_vtcore_new()` probes CPU features and selects the highest supported level. `wsap_vtcore_isa()` returns the active level name, and `WSAP_VTCORE_ISA` selects a lower level without dropping below the build-time minimum target.

| Level name | CPU target |
|---|---|
| `base` | Baseline x86-64 |
| `avx2` | x86-64-v3 |
| `avx512` | x86-64-v4 with VBMI and VBMI2 |

## Build-time targets and other platforms

The Meson `arch_flag` option (such as `-march=x86-64-v3`) sets the minimum target level. Runtime level checks satisfied by that minimum target fold to compile-time constants and inline the matching kernels directly.

On aarch64, `wsap_vtcore` uses NEON unconditionally without runtime dispatch. On MSVC, builds enable only the instruction-set levels permitted by the `/arch` compiler flag.

SIMD kernel rules and compile-time target definitions are in [src/simd.h](../src/simd.h).
