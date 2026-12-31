#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Source before configuring a hosted Debug build. Use CMake's linker
# selection only when a disposable program builds with that toolchain.
# This keeps the project's own machines on their normal system linker.
adi_ci_linker() {
  local kind tool pattern dir
  [ "${RUNNER_ENVIRONMENT:-}" = github-hosted ] || return 0
  case "${RUNNER_OS:-}" in
    Windows) kind=LLD; tool=lld-link; pattern='lld-link' ;;
    Linux)
      if command -v mold >/dev/null; then
        kind=MOLD; tool=mold; pattern='-fuse-ld=mold'
      else
        kind=LLD; tool=ld.lld; pattern='-fuse-ld=lld'
      fi ;;
    *) return 0 ;;
  esac
  if command -v "$tool" >/dev/null; then
    dir=$(mktemp -d "$RUNNER_TEMP/link-test.XXXXXXXX")
    printf '%s\n' 'cmake_minimum_required(VERSION 3.29)' 'project(LinkCheck CXX)' \
                  'add_executable(probe main.cpp)' > "$dir/CMakeLists.txt"
    printf '%s\n' 'int main() { return 0; }' > "$dir/main.cpp"
    if cmake -S "$dir" -B "$dir/out" -DCMAKE_BUILD_TYPE=Debug \
             -DCMAKE_LINKER_TYPE="$kind" "${small[@]}" > "$dir/log" 2>&1 &&
       cmake --build "$dir/out" --config Debug --verbose >> "$dir/log" 2>&1 &&
       grep -qi -- "$pattern" "$dir/log"; then
      small+=("-DCMAKE_LINKER_TYPE=$kind")
      echo "CI linker: $kind ($tool passed a C++ link)"
      return 0
    fi
    echo "$tool did not pass the link probe"
  fi
  echo "CI linker: system default"
}
adi_ci_linker
