#!/usr/bin/env bash
set -ex

mkdir -p build
cd build

EXTRA_CMAKE_FLAGS=()
if [ "${GITHUB_REF_TYPE:-}" = "tag" ]; then
    EXTRA_CMAKE_FLAGS+=(-DENABLE_QT_UPDATE_CHECKER=ON)
fi
if [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
    # The bundle step reads the CMake variable, not the environment variable.
    EXTRA_CMAKE_FLAGS+=("-DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}")
fi

cmake .. -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache \
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DENABLE_QT_TRANSLATION=ON \
    -DUSE_DISCORD_PRESENCE=ON \
    "${EXTRA_CMAKE_FLAGS[@]}"
ninja
ninja bundle

# Replace the FFmpeg DLLs that windeployqt deploys from Qt with the matching
# set from the FFmpeg package that was used for linking.
IFS=';' read -r -a prefix_paths <<< "${CMAKE_PREFIX_PATH:-}"
ffmpeg_bin=""
for prefix in "${prefix_paths[@]}"; do
    if compgen -G "${prefix}/bin/avcodec-*.dll" >/dev/null; then
        ffmpeg_bin="${prefix}/bin"
        break
    fi
done
if [ -z "${ffmpeg_bin}" ]; then
    echo "Could not find the FFmpeg runtime DLLs." >&2
    exit 1
fi
for dll in "${ffmpeg_bin}"/av*.dll "${ffmpeg_bin}"/sw*.dll "${ffmpeg_bin}"/postproc*.dll; do
    [ -f "${dll}" ] || continue
    cp -f "${dll}" bundle/
    cmp "${dll}" "bundle/$(basename "${dll}")"
done

# Copy the MSVC runtime DLLs next to the executables, so the build runs
# without a separately installed Visual C++ Redistributable.
if [ -n "${VCToolsRedistDir:-}" ]; then
    redist_root="$(cygpath -u "${VCToolsRedistDir}")"
else
    redist_root="$(cygpath -u "${VCINSTALLDIR:-}")/Redist/MSVC"
fi
crt_dir="$(find "${redist_root}" -maxdepth 3 -type d -path '*/x64/Microsoft.VC*.CRT' 2>/dev/null | sort -V | tail -n 1)"
if [ -z "${crt_dir}" ]; then
    echo "Could not find the MSVC runtime DLLs." >&2
    exit 1
fi
cp -f "${crt_dir}"/*.dll bundle/

if command -v strip >/dev/null 2>&1; then
    strip -s bundle/*.exe
fi

ccache -s -v

ctest -VV -C Release || echo "::error ::Test error occurred on Windows build"
