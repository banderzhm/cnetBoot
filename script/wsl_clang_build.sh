#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="$root/backend"
build_dir="${CNETBOOT_BUILD_DIR:-$source_dir/build-clang}"
cnetmod_dir="$root/3rdparty/wsl-clang/lib/cmake/cnetmod"
default_jobs="$(nproc 2>/dev/null || echo 4)"
jobs="${CNETBOOT_JOBS:-$default_jobs}"
build_testing="${CNETBOOT_BUILD_TESTING:-OFF}"
build_type="${CNETBOOT_BUILD_TYPE:-Release}"
sanitizers="${CNETBOOT_SANITIZERS:-}"

for tool in cmake ninja clang++; do
    command -v "$tool" >/dev/null || { echo "Missing required tool: $tool" >&2; exit 1; }
done
[[ -f "$cnetmod_dir/cnetmodConfig.cmake" ]] || {
    echo "cnetmod is not installed. Run ./script/wsl_clang_3rdparty_build.sh first." >&2
    echo "Missing: $cnetmod_dir/cnetmodConfig.cmake" >&2
    exit 1
}
cnetmod_prefix="$(cd "$cnetmod_dir/../../.." && pwd)"

need_configure=0
if [[ "${CNETBOOT_FRESH:-0}" == 1 ]] || [[ ! -f "$build_dir/build.ninja" ]]; then
    need_configure=1
elif ! grep -q "^BUILD_TESTING:BOOL=${build_testing}$" "$build_dir/CMakeCache.txt" 2>/dev/null; then
    need_configure=1
fi

if [[ "$need_configure" == 1 ]]; then
    fresh=()
    if [[ "${CNETBOOT_FRESH:-0}" == 1 ]]; then fresh+=(--fresh); fi
    cmake_extra=()
    if [[ -n "${CNETBOOT_CXX_LAUNCHER:-}" ]]; then
        cmake_extra+=("-DCMAKE_CXX_COMPILER_LAUNCHER=${CNETBOOT_CXX_LAUNCHER}")
    fi
    if [[ -n "$sanitizers" ]]; then
        cmake_extra+=(
            "-DCMAKE_CXX_FLAGS=-fsanitize=${sanitizers} -fno-omit-frame-pointer"
            "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=${sanitizers}"
            "-DCNETBOOT_STRIP_RELEASE=OFF"
        )
    fi
    cmake "${fresh[@]}" -S "$source_dir" -B "$build_dir" -G Ninja \
        -DCMAKE_BUILD_TYPE="$build_type" \
        -DCMAKE_CXX_COMPILER="$(command -v clang++)" \
        "${cmake_extra[@]}" \
        -DBUILD_TESTING="$build_testing" \
        -DCMAKE_PREFIX_PATH="$cnetmod_prefix" \
        -Dcnetmod_DIR="$cnetmod_dir"
fi
cmake --build "$build_dir" --parallel "$jobs"
