# Compatibility targets for the Meson build, test, install, and release commands.
ifeq ($(shell uname -s),Darwin)
# Meson picks `cc` and `c++` for C and C++, but `clang` for Objective-C. With
# Homebrew LLVM in PATH, that mixes Apple clang and Homebrew clang, and LTO
# fails at link time. Set every compiler from one toolchain. The linker loads
# the LTO library of the compiler that links, and llvm-ar indexes the bitcode.
BUILD_DIR ?= build-homebrew
LLVM_BIN ?= $(shell brew --prefix llvm 2>/dev/null)/bin
MESON_ENV ?= CC=$(LLVM_BIN)/clang CXX=$(LLVM_BIN)/clang++ \
	OBJC=$(LLVM_BIN)/clang OBJCXX=$(LLVM_BIN)/clang++ \
	AR=$(LLVM_BIN)/llvm-ar NM=$(LLVM_BIN)/llvm-nm
TOOLCHAIN_CHECK = @test -x "$(LLVM_BIN)/clang" || { \
	echo "Homebrew LLVM not found at $(LLVM_BIN). Run 'brew install llvm', or set LLVM_BIN."; \
	exit 1; }
DIST_PREFIX ?= /usr/local
# MemorySanitizer does not support macOS.
HOST_SANITIZERS = asan tsan
else
BUILD_DIR ?= build
MESON_ENV ?=
TOOLCHAIN_CHECK = @:
# GCC has no MemorySanitizer. Clang links the sanitizer runtime only into
# executables, so the MSan build allows undefined symbols in shared libraries.
MSAN_ENV ?= CC=clang CXX=clang++
DIST_PREFIX ?= /usr
HOST_SANITIZERS = asan msan tsan
endif
MESON_SETUP = $(MESON_ENV) meson setup
PREFIX ?= $(HOME)/.local
MESON_SETUP_FLAGS ?= --prefix=$(PREFIX) --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
TEST_BUILD_DIR ?= $(BUILD_DIR)-test
TEST_SETUP_FLAGS ?= $(MESON_SETUP_FLAGS) -Dtests=true -Dbenchmarks=false -Db_sanitize=none
DIST_BUILD_DIR ?= $(BUILD_DIR)-dist
DIST_ISA ?= $(if $(filter x86_64 amd64,$(shell uname -m)),x86-64-v2,)
# A packaged app must not look for themes, fonts, or terminfo in the source tree,
# the build tree, or the home directory of the build machine.
DIST_SETUP_FLAGS ?= $(filter-out -Disa=% --prefix=%,$(MESON_SETUP_FLAGS)) \
	--prefix=$(DIST_PREFIX) -Ddev_paths=false --force-fallback-for=accesskit-c \
	-Dtests=true -Dbenchmarks=false -Disa=$(DIST_ISA)
ifeq ($(shell uname -s),Linux)
TEST_SETUP_FLAGS += -Dintegration_tests=true -Dkitty_tests=true
endif

SAN_SETUP_FLAGS ?= --buildtype=debugoptimized -Db_lto=false -Disa=native
SANITIZERS = asan tsan msan
SANITIZE_asan = address,undefined
SANITIZE_tsan = thread
SANITIZE_msan = memory -Db_lundef=false
SANITIZE_ENV_msan = $(MSAN_ENV)

.PHONY: all release test test-fuzz install dist dist-local clean $(SANITIZERS:%=test-%) test-sanitizers analyze analyze-deep

all: $(BUILD_DIR)/build.ninja
	meson compile -C $(BUILD_DIR)

$(BUILD_DIR)/build.ninja:
	$(TOOLCHAIN_CHECK)
	$(MESON_SETUP) $(BUILD_DIR) $(MESON_SETUP_FLAGS)

test: $(TEST_BUILD_DIR)/build.ninja
	meson test -C "$(TEST_BUILD_DIR)" --print-errorlogs

test-fuzz: $(TEST_BUILD_DIR)/build.ninja
	meson compile -C "$(TEST_BUILD_DIR)" write-fuzz-test
	env -u LD_PRELOAD -u DYLD_INSERT_LIBRARIES WSAP_NO_PRELOAD=1 "$(TEST_BUILD_DIR)/subprojects/term/tests/write-fuzz-test" 50000

$(TEST_BUILD_DIR)/build.ninja:
	$(TOOLCHAIN_CHECK)
	$(MESON_SETUP) "$(TEST_BUILD_DIR)" $(TEST_SETUP_FLAGS)

release: $(BUILD_DIR)/build.ninja
	meson compile -C $(BUILD_DIR) install-targets

# Setup flags apply only to a new build directory, so give an existing one the
# prefix that the prompt shows. Configure only on a change: meson configure
# always regenerates the build, and the prefix is compiled into the binary.
# Install only what install-targets built. Without --no-rebuild, meson install
# builds all targets, tests included. The app links yasl and wsap_vtcore
# statically, so their libraries and headers are not installed.
install: $(BUILD_DIR)/build.ninja
	@current=$$(meson introspect --buildoptions "$(BUILD_DIR)" | \
		python3 -c 'import json, sys; print(next(o["value"] for o in json.load(sys.stdin) if o["name"] == "prefix"))'); \
	if [ "$$current" != "$(abspath $(PREFIX))" ]; then \
		echo "Change the prefix of $(BUILD_DIR) from $$current to $(abspath $(PREFIX))."; \
		meson configure "$(BUILD_DIR)" --prefix="$(abspath $(PREFIX))"; \
	fi
	meson compile -C $(BUILD_DIR) install-targets
	@printf "Install wsap_term locally to %s? [y/N] " "$(abspath $(PREFIX))"; \
	read confirm || confirm=; \
	case "$$confirm" in \
		[yY]|[yY][eE][sS]) meson install -C "$(BUILD_DIR)" --no-rebuild --skip-subprojects ;; \
		*) echo "Installation cancelled."; exit 1 ;; \
	esac

# meson dist configures the archive again, so it needs the compilers too.
dist: $(DIST_BUILD_DIR)/build.ninja
	meson compile -C "$(DIST_BUILD_DIR)" install-targets
	$(MESON_ENV) meson dist -C "$(DIST_BUILD_DIR)"

$(DIST_BUILD_DIR)/build.ninja:
	$(TOOLCHAIN_CHECK)
	$(MESON_SETUP) "$(DIST_BUILD_DIR)" $(DIST_SETUP_FLAGS)

dist-local: $(DIST_BUILD_DIR)/build.ninja
	meson compile -C "$(DIST_BUILD_DIR)" install-targets
	meson dist -C "$(DIST_BUILD_DIR)" --allow-dirty --no-tests

$(SANITIZERS:%=test-%): test-%: $(BUILD_DIR)-%/build.ninja
	env -u LD_PRELOAD -u DYLD_INSERT_LIBRARIES meson test -C $(BUILD_DIR)-$* --setup=$*

$(SANITIZERS:%=$(BUILD_DIR)-%/build.ninja): $(BUILD_DIR)-%/build.ninja:
	$(TOOLCHAIN_CHECK)
	$(SANITIZE_ENV_$*) $(MESON_SETUP) "$(BUILD_DIR)-$*" $(SAN_SETUP_FLAGS) -Db_sanitize=$(SANITIZE_$*)

test-sanitizers: $(HOST_SANITIZERS:%=test-%)

analyze:
	./tools/analyze.sh

analyze-deep:
	./tools/analyze.sh --deep

clean:
	rm -rf $(BUILD_DIR) $(TEST_BUILD_DIR) $(DIST_BUILD_DIR) $(SANITIZERS:%=$(BUILD_DIR)-%) dist
