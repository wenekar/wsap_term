# Compatibility

The `0.1` release series of `wsap_vtcore` does not guarantee a stable ABI across releases.

Public headers expose struct layouts, enums, constants, and inline functions, so any struct layout change breaks binary compatibility. Call `wsap_vtcore_version()` to query the compiled numeric library version matching `WSAP_VTCORE_VERSION`.

The Meson dependency supplies matching headers and library artifacts from a single build, and the amalgamation generator emits a matching C source file and header. Keep headers and library binaries from the same source revision; never mix headers from one release with a library from another.

`wsap_vtcore` implements standard terminal protocols without promising complete parity with every terminal emulator. Internal parse and render structures do not form a stable ABI; read screen state through the public snapshot interface.
