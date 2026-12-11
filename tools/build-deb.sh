#!/usr/bin/env bash
# Cross-builds the Zero Net Mon arm64 Debian package for the CardputerZero (Pi CM0, Debian trixie
# arm64) on an x86-64 PC without root, Docker or qemu:
#
#   zero-net-mon_<VERSION>_arm64.deb  - the app (LVGL fbdev + evdev), for the APPLaunch launcher
#
# Also built, not packaged: build/arm64/optic_bench_cli (the headless runner, for ssh) and
# build/arm64/optic_bench_selftest.
#
# Toolchain: Zig 0.13 (`zig cc` / `zig c++`, target aarch64-linux-gnu.2.38; libc++ linked
# statically, so no libstdc++ dependency). Sysroot: Debian trixie arm64 .debs fetched straight
# from deb.debian.org (checksums from the signed-by-Release Packages.xz) and unpacked with
# dpkg-deb -x. glibc headers/stubs come from Zig itself, so libc6-dev is NOT in the sysroot.
# fmt is built from Debian's fmtlib source tarball (deb.debian.org) and linked statically.
# The GPU test's libraries (libEGL, libgbm, libGLESv2) are opened at run time with dlopen: they
# are not in the sysroot and the package does not depend on them.
#
# Usage:   VERSION=0.1.0 VELVET=<this tree> LVGL_SRC=<lvgl v9.5 checkout> ZIG=<zig 0.13> tools/build-deb.sh
# Env:     WORK=<dir>          scratch dir (default ~/.cache/cpzdeb, shared with the other Optic
#                              CardputerZero packages: same sysroot); the .deb lands in $WORK/out
#          ZIG=<path>          zig 0.13 binary
#          LVGL_SRC=<d>        a local LVGL v9.5 checkout (optional; else fetched)
#          VELVET=<d>          the app's source tree (default: this script's parent)
#          BENCH_SERVER=<url>  the results board's address, written to /etc/optic-bench-server.conf
#          BENCH_POINTER=<url> where to ask if the board has moved (/etc/optic-bench-pointer.conf)
#          JOBS=<n>
# Nothing here needs root; nothing is published or installed.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VELVET="${VELVET:-$(cd "$HERE/.." && pwd)}"
WORK="${WORK:-$HOME/.cache/cpzdeb}"
ZIG="${ZIG:-$(command -v zig || echo zig)}"
LVGL_SRC="${LVGL_SRC:-}"   # a local LVGL v9.5 checkout; empty = CMake fetches it
JOBS="${JOBS:-$(nproc)}"
VERSION="${VERSION:-0.1.0}"   # VERSION=2.1.1~dev1 for a test build
MAINT="Zedward <273751795+zedward856-spec@users.noreply.github.com>"
TARGET=aarch64-linux-gnu.2.38
MA=aarch64-linux-gnu
DEB_MIRROR=https://deb.debian.org/debian
SUITE=trixie

DL="$WORK/dl"            # downloads only (indexes, .debs, source tarball)
SYSROOT="$WORK/sysroot"  # unpacked .debs
TC="$WORK/toolchain"     # our wrappers + CMake toolchain file
OUT="$WORK/out"
BUILD_V="$VELVET/build/arm64"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-cache" ZIG_LOCAL_CACHE_DIR="$WORK/zig-cache"

log() { printf '\n==> %s\n' "$*"; }
mkdir -p "$DL/debs" "$DL/src" "$TC" "$OUT"

# ---------------------------------------------------------------------------------------------
# 1. Sysroot from trixie arm64 .debs
# ---------------------------------------------------------------------------------------------
# The package list is the one the other Optic CardputerZero packages use, X11 part included, so
# that the sysroot in the shared $WORK is the same whichever script made it. This app needs only
# the first line.
ROOT_PKGS=(
  # the app (device path: freetype, libpng, zlib; libjpeg only satisfies the CMake check, LVGL
  # decodes JPEG with its built-in TJPGD, so --as-needed drops it from NEEDED)
  libfreetype-dev libpng-dev zlib1g-dev libjpeg62-turbo-dev
  # Optic DE
  libx11-dev libxft-dev libxext-dev libxcursor-dev libxrender-dev libxcomposite-dev
  libxdamage-dev libxfixes-dev libxtst-dev libxi-dev libfontconfig-dev libdbus-1-dev
)
# never pulled into the sysroot: glibc/kernel headers + gcc runtime come from Zig, and
# tooling packages carry nothing to link against
EXCLUDE='^(libc6|libc6-dev|libc-dev-bin|libc-bin|linux-libc-dev|libgcc-s1|libstdc\+\+6|gcc-.*|cpp.*|libcrypt1|libcrypt-dev|rpcsvc-proto|libnsl.*|libtirpc.*|pkgconf.*|pkg-config|debconf.*|dpkg|perl.*|init-system-helpers|x11-common|xorg-sgml-doctools|libpython.*|python3.*|sensible-utils|tzdata|install-info|uuid-dev|libmd0|libbsd0|libbsd-dev|libmd-dev)$'

if [[ ! -s "$DL/Packages.xz" ]]; then
  log "fetch $SUITE arm64 Packages.xz + Sources.xz"
  curl -fsSL -o "$DL/Packages.xz" "$DEB_MIRROR/dists/$SUITE/main/binary-arm64/Packages.xz"
  curl -fsSL -o "$DL/Sources.xz" "$DEB_MIRROR/dists/$SUITE/main/source/Sources.xz"
fi

if [[ ! -f "$SYSROOT/.done" ]]; then
  log "resolve sysroot packages"
  # prints "<filename> <sha256>" for the root packages and their library dependencies
  python3 -I - "$DL/Packages.xz" "$EXCLUDE" "${ROOT_PKGS[@]}" > "$DL/sysroot.list" <<'PY'
import lzma, re, sys
idx, excl, roots = sys.argv[1], re.compile(sys.argv[2]), sys.argv[3:]
pk, provides, cur = {}, {}, {}
for line in lzma.open(idx, 'rt', encoding='utf-8', errors='replace').read().split('\n'):
    if not line.strip():
        if 'Package' in cur and cur['Package'] not in pk:
            pk[cur['Package']] = cur
            for p in cur.get('Provides', '').split(','):
                p = p.strip().split(' ')[0]
                if p: provides.setdefault(p, cur['Package'])
        cur = {}; continue
    if line[0] in ' \t': continue
    k, _, v = line.partition(':'); cur[k] = v.strip()
seen, todo = set(), list(roots)
while todo:
    n = todo.pop()
    if n not in pk: n = provides.get(n, n)
    if n in seen or excl.match(n): continue
    if n not in pk: sys.exit(f'missing package {n}')
    seen.add(n)
    for dep in (pk[n].get('Depends', '') + ',' + pk[n].get('Pre-Depends', '')).split(','):
        dep = dep.strip()
        if dep: todo.append(re.split(r'[ (:]', dep.split('|')[0].strip())[0])
for n in sorted(seen):
    print(pk[n]['Filename'], pk[n]['SHA256'], n, pk[n]['Version'])
PY
  log "download $(wc -l < "$DL/sysroot.list") .debs from $DEB_MIRROR"
  rm -rf "$SYSROOT"; mkdir -p "$SYSROOT"
  while read -r fn sha name ver; do
    f="$DL/debs/$(basename "$fn")"
    [[ -s "$f" ]] || curl -fsSL -o "$f" "$DEB_MIRROR/$fn"
    echo "$sha  $f" | sha256sum -c --quiet - || { echo "checksum mismatch: $f" >&2; exit 1; }
    dpkg-deb -x "$f" "$SYSROOT"
  done < "$DL/sysroot.list"
  # make absolute symlinks (e.g. lib*.so -> /usr/lib/...) relative to the sysroot
  find "$SYSROOT" -type l | while read -r l; do
    t="$(readlink "$l")"
    if [[ "$t" == /* ]]; then ln -sfn "$SYSROOT$t" "$l"; fi
  done
  touch "$SYSROOT/.done"
fi

# fmt: Debian's fmtlib source, built static by the app's CMake (FetchContent source override)
FMT_TGZ="$DL/src/fmtlib_10.1.1+ds1.orig.tar.gz"
FMT_SHA=7000f214d2628f04174822f8048c573f1608194408d7931121595a03f1c18a17
if [[ ! -s "$FMT_TGZ" ]]; then
  log "fetch fmtlib source"
  curl -fsSL -o "$FMT_TGZ" "$DEB_MIRROR/pool/main/f/fmtlib/$(basename "$FMT_TGZ")"
fi
echo "$FMT_SHA  $FMT_TGZ" | sha256sum -c --quiet -
FMT_SRC="$WORK/fmt-src"
if [[ ! -f "$FMT_SRC/CMakeLists.txt" ]]; then
  rm -rf "$FMT_SRC"; mkdir -p "$FMT_SRC"
  tar -xzf "$FMT_TGZ" -C "$FMT_SRC" --strip-components=1
fi

# ---------------------------------------------------------------------------------------------
# 2. Zig wrappers, pkg-config setup, CMake toolchain file
# ---------------------------------------------------------------------------------------------
SYS_INC="-isystem $SYSROOT/usr/include/$MA -isystem $SYSROOT/usr/include"
SYS_LIB="-L$SYSROOT/usr/lib/$MA -L$SYSROOT/lib/$MA"
for t in cc c++; do
  cat > "$TC/zig-$t" <<EOF
#!/bin/sh
exec "$ZIG" $t -target $TARGET "\$@"
EOF
done
for t in ar ranlib; do
  printf '#!/bin/sh\nexec "%s" %s "$@"\n' "$ZIG" "$t" > "$TC/zig-$t"
done
chmod +x "$TC"/zig-*

cat > "$TC/aarch64-zig.cmake" <<EOF
# generated by build-cpz-debs.sh
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CM0_MULTIARCH $MA CACHE STRING "")
set(CM0_SDK_ROOT "$SYSROOT" CACHE PATH "")
set(CMAKE_C_COMPILER "$TC/zig-cc")
set(CMAKE_CXX_COMPILER "$TC/zig-c++")
set(CMAKE_AR "$TC/zig-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "$TC/zig-ranlib" CACHE FILEPATH "")
set(CMAKE_C_FLAGS_INIT "-isystem $SYSROOT/usr/include/$MA")
set(CMAKE_CXX_FLAGS_INIT "-isystem $SYSROOT/usr/include/$MA")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-Wl,--as-needed -Wl,--allow-shlib-undefined")
set(CMAKE_FIND_ROOT_PATH "$SYSROOT")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF

export PKG_CONFIG_SYSROOT_DIR="$SYSROOT"
export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/$MA/pkgconfig:$SYSROOT/usr/share/pkgconfig"
export PKG_CONFIG_PATH=

check_elf() {  # aarch64 + every NEEDED lib exists in the trixie sysroot (or is glibc)
  local f="$1" n
  file "$f" | grep -q 'ARM aarch64' || { echo "NOT aarch64: $f" >&2; return 1; }
  for n in $(readelf -d "$f" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p'); do
    case "$n" in libc.so.6|libm.so.6|libdl.so.2|libpthread.so.0|librt.so.1|ld-linux-aarch64.so.1) continue ;; esac
    [[ -e "$SYSROOT/usr/lib/$MA/$n" || -e "$SYSROOT/lib/$MA/$n" ]] || { echo "$f needs $n, not in sysroot" >&2; return 1; }
  done
  local g; g=$(readelf -V "$f" | grep -o 'GLIBC_2\.[0-9]*' | sort -Vu | tail -1)
  echo "  ok $(basename "$f"): $(readelf -d "$f" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | tr '\n' ' ')(max ${g:-none})"
}

# Debian package(s) shipping the given sonames, looked up in the unpacked sysroot's file index
soname_pkgs() {
  local n p out=()
  if [[ ! -s "$DL/files.idx" ]]; then
    while read -r fn sha name ver; do
      dpkg-deb -c "$DL/debs/$(basename "$fn")" | awk -v p="$name" '{f=$6; sub(/^\./,"",f); print p, f}'
    done < "$DL/sysroot.list" > "$DL/files.idx"
  fi
  for n in "$@"; do
    case "$n" in libc.so.6|libm.so.6|libdl.so.2|libpthread.so.0|librt.so.1|ld-linux-aarch64.so.1) out+=(libc6); continue ;; esac
    p=$(awk -v n="$n" '$2 ~ ("/" n "$") {print $1; exit}' "$DL/files.idx")
    [[ -n "$p" ]] || { echo "no package ships $n" >&2; return 1; }
    out+=("$p")
  done
  printf '%s\n' "${out[@]}" | sort -u
}

build_deb() {  # <stage> <outfile>
  find "$1" -type d -exec chmod 0755 {} +
  find "$1" -path "$1/DEBIAN" -prune -o -type f -perm /111 -exec chmod 0755 {} + \
       -o -type f -exec chmod 0644 {} +
  find "$1/DEBIAN" -type f ! -name 'post*' ! -name 'pre*' -exec chmod 0644 {} +
  dpkg-deb --root-owner-group -Zxz -b "$1" "$2" >/dev/null
  echo "built $2 ($(du -h "$2" | cut -f1))"
}

# ---------------------------------------------------------------------------------------------
# 3. The package
# ---------------------------------------------------------------------------------------------
V_PKG=zero-net-mon
V_APPDIR=/usr/share/APPLaunch/apps/$V_PKG
log "zero-net-mon: configure $BUILD_V"
cmake -S "$VELVET" -B "$BUILD_V" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$TC/aarch64-zig.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DUSE_DESKTOP=OFF -DAPP_USE_DRM=OFF \
  -DCM0_SDK_ROOT="$SYSROOT" \
  -DCM0_ALLOW_FETCH_DEPS=ON \
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  ${LVGL_SRC:+"-DFETCHCONTENT_SOURCE_DIR_LVGL=$LVGL_SRC"} \
  -DFETCHCONTENT_SOURCE_DIR_FMT="$FMT_SRC" \
  -DFETCHCONTENT_BASE_DIR="$BUILD_V/_deps" \
  -DAPP_NAME=zero_net_mon \
  -DAPP_ASSETS_ROOT="$V_APPDIR" \
  -DAPP_CONFIG_FILE=/etc/zero-net-mon.conf \
  -DAPP_DISPLAY_NAME=ZeroNetMon \
  -DZNM_VERSION="$VERSION" \
  -DAPP_INSTALL_SYSTEMD_SERVICE=OFF \
  -DPTHREAD_LIBRARY=pthread -DM_LIBRARY=m \
  -DBUILD_SHARED_LIBS=OFF -Wno-dev >"$WORK/zero-net-mon-configure.log"
log "zero-net-mon: build"
cmake --build "$BUILD_V" --target zero_net_mon zero-net-mon-wifiscan -j "$JOBS" >"$WORK/zero-net-mon-build.log" \
  || { tail -n 40 "$WORK/zero-net-mon-build.log"; exit 1; }

VS="$WORK/stage-zero-net-mon"; rm -rf "$VS"
mkdir -p "$VS/DEBIAN" "$VS/usr/share/APPLaunch/bin" "$VS/usr/share/APPLaunch/applications" \
         "$VS/usr/share/APPLaunch/share/images" "$VS/usr/bin" "$VS/etc" "$VS/usr/share/doc/$V_PKG"
"$ZIG" objcopy --strip-all "$BUILD_V/zero_net_mon" "$VS/usr/share/APPLaunch/bin/$V_PKG" 2>/dev/null \
  || cp "$BUILD_V/zero_net_mon" "$VS/usr/share/APPLaunch/bin/$V_PKG"
chmod 0755 "$VS/usr/share/APPLaunch/bin/$V_PKG"
install -m 755 "$VELVET/tools/zero-net-mon-hid" "$VS/usr/bin/zero-net-mon-hid"
"$ZIG" objcopy --strip-all "$BUILD_V/zero-net-mon-wifiscan" "$VS/usr/bin/zero-net-mon-wifiscan" 2>/dev/null \
  || cp "$BUILD_V/zero-net-mon-wifiscan" "$VS/usr/bin/zero-net-mon-wifiscan"
chmod 0755 "$VS/usr/bin/zero-net-mon-wifiscan"
install -m 644 "$VELVET/brand/icon-100.png" "$VS/usr/share/APPLaunch/share/images/$V_PKG.png"
install -m 644 "$VELVET/config/zero-net-mon.conf" "$VS/etc/zero-net-mon.conf"
[[ -f "$VELVET/LICENSE" ]] && install -m 644 "$VELVET/LICENSE" "$VS/usr/share/doc/$V_PKG/copyright"
# The built-in Wi-Fi chip's listening firmware (Flint's nexmon build; third_party/nexmon/README.md).
# Only put in place when the user turns it on (MONSCN: N); checked against the pinned checksums.
NX="$VELVET/third_party/nexmon"
( cd "$NX" && sha256sum -c --quiet - ) <<'SUMS'
172701f3902511e279ef7fc9ea99c6276418543af0dd7b4c365c9cb20d45f414  cyfmac43439-sdio.49-nexmon.bin
e712b3d218e8b1e2747b092e03b8b0afcb8c8c8e355d2a4a0d47b493800f3f89  cyfmac43439-sdio.49-nexmon.clm_blob
b131777afe1607aff2eabed6d123b80f85247c18e7dd18eab8a2ebc45a067fde  nexutil
SUMS
mkdir -p "$VS/usr/lib/$V_PKG/nexmon"
install -m 644 "$NX/cyfmac43439-sdio.49-nexmon.bin" "$NX/cyfmac43439-sdio.49-nexmon.clm_blob" "$VS/usr/lib/$V_PKG/nexmon/"
install -m 755 "$NX/nexutil" "$VS/usr/lib/$V_PKG/nexmon/nexutil"
install -m 644 "$NX/README.md" "$VS/usr/share/doc/$V_PKG/README.nexmon.md"
cat >> "$VS/usr/share/doc/$V_PKG/copyright" <<'NOTE'

----
/usr/lib/zero-net-mon/nexmon/: nexmon (https://nexmon.org, Secure Mobile Networking Lab, TU
Darmstadt), GPL-3.0, as built by Flint for the CardputerZero: source at
https://github.com/flintdevices/nexmon (branch flint-cpz, release cpz-7.95.49-cba75c9a). The
firmware is Cypress/Infineon CYW43439 7.95.49 with nexmon's monitor-mode patch.
NOTE
# Removing the app must not leave the chip on the listening firmware without the tool to undo it.
cat > "$VS/DEBIAN/prerm" <<'PRERM'
#!/bin/sh
set -e
if [ "$1" = remove ] || [ "$1" = purge ]; then
    /usr/bin/zero-net-mon-wifiscan nexmon off >/dev/null 2>&1 || true
fi
exit 0
PRERM
chmod 0755 "$VS/DEBIAN/prerm"
cat > "$VS/usr/share/APPLaunch/applications/$V_PKG.desktop" <<EOF
[Desktop Entry]
Name=Zero Net Mon
Exec=/usr/share/APPLaunch/bin/$V_PKG
Terminal=false
Sysplause=true
Icon=share/images/$V_PKG.png
Type=Application
EOF
echo /etc/zero-net-mon.conf > "$VS/DEBIAN/conffiles"

log "zero-net-mon: verify ELF"
check_elf "$VS/usr/share/APPLaunch/bin/$V_PKG"
check_elf "$VS/usr/bin/zero-net-mon-wifiscan"
mapfile -t V_NEEDED < <(readelf -d "$VS/usr/share/APPLaunch/bin/$V_PKG" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p')
V_DEPS="$(soname_pkgs "${V_NEEDED[@]}" | paste -sd, | sed 's/,/, /g')"
cat > "$VS/DEBIAN/control" <<EOF
Package: $V_PKG
Version: $VERSION
Architecture: arm64
Maintainer: $MAINT
Section: APPLaunch
Priority: optional
Depends: $V_DEPS
Recommends: network-manager, iw, bluez, fonts-dejavu-core, fonts-droid-fallback
Description: Zero Net Mon - network monitor for the CardputerZero
 Organised by the device's own ports (Ethernet, Wi-Fi, USB-A, USB-C): link
 and uplink check (NETSCN), subnet device discovery with names and makers
 (SUBSCN), TCP port scan with banners (PRTSCN) and a plain-words analysis of
 every open port (PRTANL), nearby Wi-Fi networks and their encryption
 (AIRSCN), live traffic, USB device analysis, and a USB keyboard mode for a
 PC on the device port. Only private networks are scanned.
EOF
build_deb "$VS" "$OUT/${V_PKG}_${VERSION}_arm64.deb"
log "done: $OUT/${V_PKG}_${VERSION}_arm64.deb"
