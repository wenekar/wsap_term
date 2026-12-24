# shellcheck shell=bash
# Selects the compiler and archive tools of a CI build, and defines ci_build.
# Source this file from the repository root.

if [[ "$(uname -s)" == Darwin ]]; then
    llvm_bin="$(brew --prefix llvm)/bin"
    export PATH="$llvm_bin:$PATH"
    export CC="$llvm_bin/clang"
    export CXX="$llvm_bin/clang++"
    export OBJC="$llvm_bin/clang"
    export OBJCXX="$llvm_bin/clang++"
    export AR="$llvm_bin/llvm-ar"
    export NM="$llvm_bin/llvm-nm"
    export MACOSX_DEPLOYMENT_TARGET=14.0
elif [[ "$(uname -s)" == Linux ]]; then
    if command -v gcc-14 >/dev/null 2>&1; then
        export CC="${CC:-gcc-14}"
        export CXX="${CXX:-g++-14}"
        export AR="${AR:-gcc-ar-14}"
        export NM="${NM:-gcc-nm-14}"
    fi
    export PKG_CONFIG_PATH="${PKG_CONFIG_PATH:+$PKG_CONFIG_PATH:}/usr/local/lib/pkgconfig:/usr/local/lib/x86_64-linux-gnu/pkgconfig"
fi

unset LD_PRELOAD DYLD_INSERT_LIBRARIES
export WSAP_NO_PRELOAD=1

# ci_build DIR [SETUP_ARGS...]: configures and compiles a portable release
# build. With LTO, each test binary would get a whole-program link. -k0 reports
# every compile error in one run.
ci_build() {
    local dir=$1
    shift
    meson setup --wipe "$dir" --buildtype=release -Disa= -Db_lto=false "$@"
    meson compile --ninja-args=-k0 -C "$dir"
}
