#!/usr/bin/env bash
# build_radv.sh — real Mesa RADV macOS build + radv-macos.patch.
#
# Builds Mesa RADV (Vulkan for AMD) for macOS backed by the HeavenlyRadeon
# AMDRM kext. Applies radv/radv-macos.patch (real patch hunks) to a Mesa
# 26.0.0 checkout, then meson + ninja.
#
# Requirements (macOS): Xcode command line tools, meson, ninja, python3,
# cmake, pkg-config, and a Mesa source (cloned or tarball). git is used to
# clone Mesa + `git apply`; falls back to `patch -p1`. IOKit/CoreFoundation
# come from the macOS SDK (appleframeworks). No libdrm on macOS.
#
# Usage:
#   build/build_radv.sh
#   MESA_VER=26.0.0 OUT=build/out/radv build/build_radv.sh
#   MESA_SRC=/path/to/mesa build/build_radv.sh
#   NO_FETCH=1 MESA_SRC=/path/to/mesa build/build_radv.sh
#   SKIP_PATCH=1 build/build_radv.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

MESA_VER="${MESA_VER:-26.0.0}"
MESA_SRC="${MESA_SRC:-$ROOT/build/mesa-$MESA_VER}"
MESA_REPO="${MESA_REPO:-https://gitlab.freedesktop.org/mesa/mesa.git}"
OUT="${OUT:-$ROOT/build/out/radv}"
PATCH="${PATCH:-$ROOT/radv/radv-macos.patch}"
BUILD_DIR="${BUILD_DIR:-build-macos}"
NO_FETCH="${NO_FETCH:-0}"
SKIP_PATCH="${SKIP_PATCH:-0}"

log() { printf 'build_radv: %s\n' "$*" >&2; }
die() { printf 'build_radv: error: %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

# --------------------------------------------------------------------------
# Toolchain checks (macOS)
# --------------------------------------------------------------------------
if [ "$(uname -s 2>/dev/null || echo unknown)" != "Darwin" ]; then
    log "warning: not macOS; this script targets macOS RADV. Continuing anyway."
fi
have clang || die "clang not found (install Xcode command line tools)"
have meson || die "meson not found (brew install meson)"
have ninja || die "ninja not found (brew install ninja)"
have python3 || die "python3 not found"

mkdir -p "$OUT"

# --------------------------------------------------------------------------
# Fetch Mesa source
# --------------------------------------------------------------------------
if [ ! -d "$MESA_SRC" ]; then
    [ "$NO_FETCH" = "1" ] && die "Mesa source not found at $MESA_SRC (NO_FETCH=1)"
    log "fetching Mesa $MESA_VER into $MESA_SRC..."
    if have git; then
        git clone --depth 1 --branch "mesa-$MESA_VER" "$MESA_REPO" "$MESA_SRC" \
            || git clone --depth 1 "$MESA_REPO" "$MESA_SRC"
    elif have curl; then
        # tarball fallback (real download)
        tb="$ROOT/build/mesa-$MESA_VER.tar.xz"
        curl -fSL --retry 3 -o "$tb" \
            "https://mesa.freedesktop.org/archive/mesa-$MESA_VER.tar.xz"
        mkdir -p "$MESA_SRC"
        # extract stripping top-level dir
        if have tar; then
            tar -xJf "$tb" -C "$MESA_SRC" --strip-components=1
        else
            die "tar not found; cannot extract $tb"
        fi
    elif have wget; then
        tb="$ROOT/build/mesa-$MESA_VER.tar.xz"
        wget -O "$tb" "https://mesa.freedesktop.org/archive/mesa-$MESA_VER.tar.xz"
        mkdir -p "$MESA_SRC"
        tar -xJf "$tb" -C "$MESA_SRC" --strip-components=1
    else
        die "need git, curl, or wget to fetch Mesa"
    fi
fi

[ -f "$MESA_SRC/meson.build" ] || die "no Mesa source at $MESA_SRC"

# --------------------------------------------------------------------------
# Apply radv-macos.patch (real hunks; git apply, fallback patch -p1)
# --------------------------------------------------------------------------
if [ "$SKIP_PATCH" != "1" ] && [ -f "$PATCH" ]; then
    log "applying $PATCH..."
    applied=0
    if have git && [ -d "$MESA_SRC/.git" ]; then
        # already-applied check
        if git -C "$MESA_SRC" apply --check "$PATCH" 2>/dev/null; then
            git -C "$MESA_SRC" apply "$PATCH"; applied=1
        elif git -C "$MESA_SRC" apply --reverse --check "$PATCH" 2>/dev/null; then
            log "patch already applied; skipping"; applied=1
        fi
    fi
    if [ "$applied" = "0" ]; then
        if have git; then
            # `git apply` works on non-repo trees too
            git -C "$MESA_SRC" apply --check "$PATCH" 2>/dev/null \
                && git -C "$MESA_SRC" apply "$PATCH" && applied=1 || true
        fi
    fi
    if [ "$applied" = "0" ]; then
        if have patch; then
            ( cd "$MESA_SRC" && patch -p1 --forward < "$PATCH" ) && applied=1 || true
        fi
    fi
    if [ "$applied" = "0" ]; then
        # already applied?
        if have patch; then
            ( cd "$MESA_SRC" && patch -p1 -R --dry-run < "$PATCH" ) >/dev/null 2>&1 \
                && log "patch already applied; skipping" || die "failed to apply $PATCH"
        else
            die "failed to apply $PATCH (need git or patch)"
        fi
    fi
fi

# --------------------------------------------------------------------------
# Ensure radv_macos.c/h are present in the Mesa tree (patch adds them; copy
# from HeavenlyRadeon as a fallback).
# --------------------------------------------------------------------------
if [ ! -f "$MESA_SRC/src/amd/vulkan/radv_macos.c" ]; then
    cp "$ROOT/radv/radv_macos.c" "$MESA_SRC/src/amd/vulkan/radv_macos.c"
fi
if [ ! -f "$MESA_SRC/src/amd/vulkan/radv_macos.h" ]; then
    cp "$ROOT/radv/radv_macos.h" "$MESA_SRC/src/amd/vulkan/radv_macos.h"
fi

# --------------------------------------------------------------------------
# Meson setup + ninja
# --------------------------------------------------------------------------
log "meson setup $MESA_SRC/$BUILD_DIR ..."
meson setup "$MESA_SRC/$BUILD_DIR" "$MESA_SRC" \
    -Dvulkan-drivers=amd \
    -Dgallium-drivers= \
    -Dplatforms=macos \
    -Dbuildtype=release \
    -Dglx=disabled \
    -Degl=disabled \
    -Dgles1=disabled \
    -Dgles2=disabled \
    -Dopengl=false \
    -Dprefix="$OUT" \
    ${MESON_EXTRA_ARGS:-}

ninja -C "$MESA_SRC/$BUILD_DIR"
ninja -C "$MESA_SRC/$BUILD_DIR" install

# --------------------------------------------------------------------------
# Emit ICD manifest hint
# --------------------------------------------------------------------------
log "RADV built -> $OUT"
log "Set VK_ICD_FILENAMES=$OUT/share/vulkan/icd.d/radeon_icd.*.json (or install/)."
log "kext firmware: package/fw_fetch.sh -> /Library/Radeon610M/fw/amdgpu"
