#!/usr/bin/env bash
# Builds the SMB and NFS client libraries Outplay links in (both LGPL-2.1), for TVs that can't mount
# shares themselves (not rooted):
#   tools/build-deps.sh tv     → build-deps/tv/{include,lib}     (static, for the package)
#   tools/build-deps.sh host   → build-deps/host/{include,lib}   (for the laptop preview and tests)
set -euo pipefail
cd "$(dirname "$0")/.."
TARGET=${1:-tv}
TC=${WEBOS_TOOLCHAIN:-$HOME/webos-toolchain/arm-webos-linux-gnueabi_sdk-buildroot}
OUT=$PWD/build-deps/$TARGET

fetch() { # name version sha256 url
    local tarball=third_party/src/$1-$2.tar.gz
    mkdir -p third_party/src
    [[ -f $tarball ]] || curl -sSfL -o "$tarball" "$4"
    echo "$3  $tarball" | sha256sum -c --quiet
    rm -rf "build-deps/src/$1" && mkdir -p "build-deps/src/$1"
    tar -xzf "$tarball" -C "build-deps/src/$1" --strip-components=1
}

fetch libsmb2 6.3 5011003fd091513f897e1ebbb8e1a40af634386df7199716348b7f77569a2790 \
    https://github.com/sahlberg/libsmb2/archive/refs/tags/libsmb2-6.3.tar.gz
fetch libnfs 7.0.3 35604a0b8003fccdca2de842813cfcb89973771d748c9319d0081b378861f468 \
    https://github.com/sahlberg/libnfs/archive/refs/tags/libnfs-7.0.3.tar.gz

CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
            -DCMAKE_INSTALL_PREFIX="$OUT" -DCMAKE_INSTALL_LIBDIR=lib)
[[ $TARGET == tv ]] && CMAKE_ARGS+=(-DCMAKE_TOOLCHAIN_FILE="$TC/share/buildroot/toolchainfile.cmake")

# NTLM only: Kerberos would need libraries the TVs don't have
cmake -S build-deps/src/libsmb2 -B "build-deps/$TARGET-libsmb2" "${CMAKE_ARGS[@]}" \
    -DENABLE_LIBKRB5=OFF -DENABLE_GSSAPI=OFF -DENABLE_EXAMPLES=OFF >/dev/null
cmake --build "build-deps/$TARGET-libsmb2" -j"$(nproc)" >/dev/null
cmake --install "build-deps/$TARGET-libsmb2" >/dev/null

cmake -S build-deps/src/libnfs -B "build-deps/$TARGET-libnfs" "${CMAKE_ARGS[@]}" \
    -DENABLE_TESTS=OFF -DENABLE_DOCUMENTATION=OFF -DENABLE_UTILS=OFF -DENABLE_EXAMPLES=OFF >/dev/null
cmake --build "build-deps/$TARGET-libnfs" -j"$(nproc)" >/dev/null
cmake --install "build-deps/$TARGET-libnfs" >/dev/null

ls -la "$OUT/lib"
