#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The suites that once failed only under the Linux sanitizers (DF-E123), run
# under them: clang, RelWithDebInfo, AddressSanitizer and UndefinedBehavior-
# Sanitizer with no recovery, LeakSanitizer on.
#
#     bash adi_daw/tools/run_sanitizers.sh [build-folder]
#
# The build folder defaults to adi_daw/build-sanitize and is reused: a second
# run configures nothing and builds only what changed. It needs clang with its
# sanitizer runtime (Debian and Ubuntu: libclang-rt-<version>-dev) and the Pd
# sources (bash adi_daw/tools/fetch_external.sh --build-only). CI's `sanitizers`
# job runs this script.
#
# The suites, 30 of them, counted so a renamed suite cannot drop out unseen:
#   adi_launch_midi_tests          the alloc-dealloc mismatch of DF-E123 (1)
#   adi_native_plugin_host_tests   the remote CLAP host, with the fixture it
#                                  loads (adi_native_host_clap_fixture)
#   every Pure Data suite (28)     UBSan inside libpd, DF-E123 (3); see the
#                                  note beside libpd_static in CMakeLists.txt
#
# tools/sanitizers/lsan.supp names the one leak of the third-party Pd library
# the fuzz of patch text reaches. Nothing of ADI's is suppressed.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
build=${1:-$root/build-sanitize}
san='-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined'
suites='^adi_(launch_midi|native_plugin_host|pd(_[a-z]+)*|[a-z_]+_pd)_tests$'
expected=30
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)

launcher=()
if command -v ccache >/dev/null 2>&1; then
    launcher=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

if [ ! -f "$build/CMakeCache.txt" ]; then
    cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
          -DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF \
          -DCMAKE_C_COMPILER="${CC:-clang}" -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
          "${launcher[@]}" \
          "-DCMAKE_C_FLAGS=$san" "-DCMAKE_CXX_FLAGS=$san" \
          "-DCMAKE_EXE_LINKER_FLAGS=$san" "-DCMAKE_SHARED_LINKER_FLAGS=$san" \
          "-DCMAKE_MODULE_LINKER_FLAGS=$san"
fi

# The suites' targets are the tests' own names; the CLAP fixture comes with
# the native host suite (add_dependencies).
mapfile -t names < <(ctest --test-dir "$build" -N -R "$suites" | sed -n 's/^ *Test *#[0-9]*: *//p')
if [ "${#names[@]}" -ne "$expected" ]; then
    echo "error: expected $expected suites to match $suites, found ${#names[@]}" >&2
    printf '  %s\n' "${names[@]}" >&2
    exit 1
fi
cmake --build "$build" --parallel "$jobs" --target "${names[@]}" adi_native_host_clap_fixture

export ASAN_OPTIONS=detect_leaks=1
export UBSAN_OPTIONS=print_stacktrace=1
export LSAN_OPTIONS="suppressions=$here/sanitizers/lsan.supp:print_suppressions=0"
ctest --test-dir "$build" -R "$suites" --output-on-failure --no-tests=error \
      --parallel "$jobs" --timeout 600
