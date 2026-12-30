# SIMD dispatch

`wsap_vtcore` provides AVX2, AVX-512, and NEON kernels on hot code paths to accelerate line feed bursts and scroll operations. Building the library does not require special compiler flags.

## x86-64 runtime selection

On x86-64 with GCC or Clang, `wsap_vtcore` compiles each kernel level with target attributes. The first call to `wsap_vtcore_new()` detects CPU features and selects the highest supported level. `wsap_vtcore_isa()` returns the active level name, and setting the `WSAP_VTCORE_ISA` environment variable selects a lower level without dropping below the minimum target set at build time.

| Level name | CPU target |
|---|---|
| `base` | Baseline x86-64 |
| `avx2` | x86-64-v3 |
| `avx512` | x86-64-v4 with VBMI and VBMI2 |

## Build-time targets and other platforms

The Meson `arch_flag` option (such as `-march=x86-64-v3`) sets the minimum target level. Level checks at or below that minimum target evaluate as compile-time constants and inline the matching kernels directly.

On aarch64, `wsap_vtcore` uses NEON unconditionally without runtime selection. On MSVC, builds enable only the instruction-set levels specified by the `/arch` compiler flag.

See [src/simd.h](../src/simd.h) for the SIMD kernel rules and compile-time target definitions.
