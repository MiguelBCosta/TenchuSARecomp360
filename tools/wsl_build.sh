#!/bin/bash
# Xbox 360 build inside WSL (or any Debian), without Docker. Called by tools/build.py.
#
#   wsl_build.sh needs-deps           exit 0 if system packages are missing
#   wsl_build.sh deps                 install them (run as root)
#   wsl_build.sh toolchain <xsdk-rev> clone xsdk and build the compiler into $HOME (first time only)
#   wsl_build.sh build [cmake flags]  build tenchu360.xex into <repo>/build-x360
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
XSDK="$HOME/xsdk"
TOOLCHAIN="$HOME/xsdk-gcc"
PACKAGES="build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev curl ca-certificates
          xz-utils patch python3 cmake ninja-build git"

case "${1:-}" in
needs-deps)
    for p in $PACKAGES; do
        dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed" || exit 0
    done
    exit 1
    ;;
deps)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends $PACKAGES
    ;;
toolchain)
    rev="$2"
    [ -d "$XSDK/.git" ] || git clone https://github.com/xenosworks/xsdk.git "$XSDK"
    if [ "$(git -C "$XSDK" rev-parse HEAD)" != "$rev" ]; then
        git -C "$XSDK" fetch origin
        git -C "$XSDK" checkout "$rev"
        rm -f "$XSDK/build/libxsdk.a"
    fi
    if [ ! -x "$TOOLCHAIN/bin/powerpc-xsdk-elf-g++" ]; then
        echo "Building the compiler. This takes a long time and about 7 GB of temporary space."
        PREFIX="$TOOLCHAIN" WORK="$HOME/xsdk-work" bash "$XSDK/tools/toolchain/build.sh"
        rm -rf "$HOME/xsdk-work"
    fi
    [ -f "$XSDK/build/libxsdk.a" ] ||
        make -C "$XSDK" -j"$(nproc)" TOOLCHAIN="$TOOLCHAIN/bin/powerpc-xsdk-elf-" build/libxsdk.a
    ;;
build)
    shift
    # Object files stay in the Linux file system, which is much faster than /mnt/<drive>.
    out="$HOME/.cache/tenchu-build/$(printf '%s' "$REPO" | sha256sum | cut -c1-12)"
    export XSDK_ROOT="$XSDK" XSDK_TOOLCHAIN="$TOOLCHAIN"
    export PATH="$TOOLCHAIN/bin:$PATH"
    cmake -S "$REPO" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$XSDK/cmake/xsdk.cmake" \
        -DXSDK_TOOLCHAIN="$TOOLCHAIN" -DTARGET_XBOX360=ON -DCMAKE_BUILD_TYPE= "$@"
    cmake --build "$out"
    mkdir -p "$REPO/build-x360"
    cp "$out/tenchu360.xex" "$REPO/build-x360/tenchu360.xex"
    ;;
*)
    echo "usage: $0 needs-deps | deps | toolchain <rev> | build [cmake flags]" >&2
    exit 2
    ;;
esac
