#!/usr/bin/env bash
# fw_fetch.sh — download AMD gfx1036 amdgpu firmware (Radeon 610M, RDNA2 iGPU)
#               from linux-firmware git into /Library/Radeon610M/fw/amdgpu/.
#
# Firmware fetched (Linux amdgpu names; renamed to the names the AMDRM kext
# requests; see kexts/AMDRM/AMDRM.h kPSPFirmware*/kGFXFirmware*/...):
#
#   PSP security processor : psp_*            (e.g. psp_13_0_0_sos.bin,
#                                               psp_13_0_0_ta.bin, psp_*_kdb,
#                                               psp_*_spl, psp_*_asd, ... ;
#                                               aliases psp_sos.bin, psp_ta.bin,
#                                               psp_asd.bin, psp_tos.bin, ...)
#   GFX / RLC / CP         : gfx_*            (gfx1036_*.bin -> gfx_*.bin;
#                                               gfx_pfp/gfx_me/gfx_mec/gfx_mec2/
#                                               gfx_ce/gfx_rlc/gfx_imu/gfx_rlcv)
#   System Management Unit : smu_13_0_0.bin
#   SDMA copy engine       : sdma_5_2_0.bin
#   VCN video              : vcn_3_1_0.bin
#   DCN display microcode  : dmcub_1_0_0.bin
#
# Source: linux-firmware git (amdgpu/ directory). Real downloads use `git clone`
# when git is available, otherwise raw `curl`/`wget` per file. At least one of
# git, curl, or wget is required. Run as root (or with write access to DEST).
#
# Usage:
#   sudo package/fw_fetch.sh [DEST]
#   DEST=/Library/Radeon610M/fw/amdgpu sudo -E package/fw_fetch.sh
#   FW_FETCH_MODE=raw      package/fw_fetch.sh     # skip git, use curl/wget
#   FW_FETCH_MODE=git      package/fw_fetch.sh     # require git clone
#   LW_REPO=<git url>      package/fw_fetch.sh     # override linux-firmware git
#   LW_REF=<branch/tag>    package/fw_fetch.sh     # override branch (default main)
#
set -euo pipefail

# --------------------------------------------------------------------------
# Configuration
# --------------------------------------------------------------------------
DEST="${1:-${DEST:-/Library/Radeon610M/fw/amdgpu}}"

# linux-firmware git sources. The canonical repo is kernel.org; the drm tree on
# freedesktop carries newer AMD (gfx1036) blobs. We try each in order.
LW_REPO="${LW_REPO:-https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git}"
LW_REPO_ALT="${LW_REPO_ALT:-https://gitlab.freedesktop.org/drm/linux-firmware.git}"
LW_REPO_ALT2="${LW_REPO_ALT2:-https://gitlab.freedesktop.org/drm/firmware.git}"
LW_REF="${LW_REF:-main}"

# Raw-file base (kernel.org serves unauthenticated `plain` blobs; used when git
# is unavailable or FW_FETCH_MODE=raw). AMD firmware lives in amdgpu/.
LW_RAW_BASE="${LW_RAW_BASE:-https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/amdgpu}"
LW_RAW_BASE_ALT="${LW_RAW_BASE_ALT:-https://gitlab.freedesktop.org/drm/linux-firmware/-/raw/${LW_REF}/amdgpu}"

FW_FETCH_MODE="${FW_FETCH_MODE:-auto}"   # auto | git | raw

GPU_TAG="gfx1036"                        # AMD Radeon 610M gfx1036 firmware tag
PSP_TAG="psp_13_0_0"                     # gfx1036 uses PSP 13.0.0

# --------------------------------------------------------------------------
# Helpers
# --------------------------------------------------------------------------
log()  { printf 'fw_fetch: %s\n' "$*" >&2; }
die()  { printf 'fw_fetch: error: %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

# sudo handling for installing into a root-owned location.
SUDO=""
if [ "$(id -u 2>/dev/null || echo 0)" != "0" ]; then
    if have sudo; then SUDO="sudo"; fi
fi

# --------------------------------------------------------------------------
# Downloader: real `curl`, fall back to real `wget`.
# --------------------------------------------------------------------------
DL_TOOL=""
if have curl; then
    DL_TOOL="curl"
elif have wget; then
    DL_TOOL="wget"
fi

# dl URL OUT  -> download URL to OUT; return non-zero on failure.
dl() {
    url="$1"; out="$2"
    if [ "$DL_TOOL" = "curl" ]; then
        # -f: fail on HTTP error; -S: show errors; -L: follow redirects;
        # --retry: transient network resilience; --create-dirs.
        curl -fSL --retry 3 --retry-delay 1 --connect-timeout 30 \
             --create-dirs -o "$out" "$url"
    elif [ "$DL_TOOL" = "wget" ]; then
        wget --tries=3 --timeout=30 -O "$out" "$url"
    else
        return 1
    fi
}

# --------------------------------------------------------------------------
# Source directory resolution
# --------------------------------------------------------------------------
SRC_DIR=""                 # directory containing amdgpu/*.bin
TMPDIR_WORK=""

cleanup() { [ -n "$TMPDIR_WORK" ] && rm -rf "$TMPDIR_WORK" 2>/dev/null || true; }
trap cleanup EXIT

make_tmp() {
    if have mktemp; then mktemp -d 2>/dev/null || mktemp -d -t lw.XXXXXX; else
        d="${TMPDIR:-/tmp}/lw_fw.$$"; mkdir -p "$d"; printf '%s' "$d"
    fi
}

clone_linux_firmware() {
    have git || return 1
    TMPDIR_WORK="$(make_tmp)"
    local dest="$TMPDIR_WORK/linux-firmware"

    # Try canonical kernel.org repo first, then the drm freedesktop trees.
    for repo in "$LW_REPO" "$LW_REPO_ALT" "$LW_REPO_ALT2"; do
        [ -n "$repo" ] || continue
        log "cloning linux-firmware from $repo (ref=$LW_REF)..."
        if git clone --depth 1 --branch "$LW_REF" "$repo" "$dest" 2>/dev/null \
           || git clone --depth 1 "$repo" "$dest" 2>/dev/null; then
            if [ -d "$dest/amdgpu" ]; then
                SRC_DIR="$dest/amdgpu"
                return 0
            fi
        fi
        rm -rf "$dest" 2>/dev/null || true
    done
    return 1
}

# Raw mode: download a known set of gfx1036/PSP/... blobs with curl/wget.
fetch_raw() {
    [ -n "$DL_TOOL" ] || die "no downloader: need git, curl, or wget"
    TMPDIR_WORK="$(make_tmp)"
    local src="$TMPDIR_WORK/amdgpu"
    mkdir -p "$src"

    # Firmware names to try (linux-firmware amdgpu naming; gfx1036 tag first,
    # then shared fallbacks). Missing names are skipped (404 tolerated).
    local names="
        ${GPU_TAG}_pfp.bin ${GPU_TAG}_me.bin ${GPU_TAG}_mec.bin ${GPU_TAG}_mec2.bin
        ${GPU_TAG}_ce.bin ${GPU_TAG}_rlc.bin ${GPU_TAG}_rlcv.bin ${GPU_TAG}_imu.bin
        gfx1030_pfp.bin gfx1030_me.bin gfx1030_mec.bin gfx1030_mec2.bin gfx1030_ce.bin gfx1030_rlc.bin
        ${PSP_TAG}_sos.bin ${PSP_TAG}_sos_kicker.bin ${PSP_TAG}_ta.bin ${PSP_TAG}_ta_kicker.bin
        ${PSP_TAG}_asd.bin ${PSP_TAG}_tos.bin ${PSP_TAG}_kdb.bin ${PSP_TAG}_spl.bin
        ${PSP_TAG}_sysdrv.bin ${PSP_TAG}_soc_drv.bin ${PSP_TAG}_sec_dbg.bin ${PSP_TAG}_rl.bin
        psp_13_0_0_sos.bin psp_13_0_0_ta.bin psp_13_0_0_asd.bin psp_13_0_0_tos.bin
        smu_13_0_0.bin sdma_5_2_0.bin vcn_3_1_0.bin dmcub_1_0_0.bin
    "
    local name
    for name in $names; do
        local base
        base="$(raw_base_for "$name")"
        # try primary raw base, then alt
        if dl "$base/$name" "$src/$name" 2>/dev/null; then
            :
        elif dl "$LW_RAW_BASE_ALT/$name" "$src/$name" 2>/dev/null; then
            :
        else
            rm -f "$src/$name" 2>/dev/null || true
        fi
    done

    if [ -z "$(ls -A "$src" 2>/dev/null)" ]; then
        die "raw download found no firmware (network/names); try FW_FETCH_MODE=git"
    fi
    SRC_DIR="$src"
}

raw_base_for() { printf '%s' "$LW_RAW_BASE"; }

# --------------------------------------------------------------------------
# Resolve source
# --------------------------------------------------------------------------
resolve_source() {
    case "$FW_FETCH_MODE" in
        git)
            clone_linux_firmware || die "git clone of linux-firmware failed"
            ;;
        raw)
            fetch_raw
            ;;
        auto|*)
            if clone_linux_firmware; then
                :
            else
                log "git clone unavailable; falling back to raw curl/wget"
                fetch_raw
            fi
            ;;
    esac
    [ -n "$SRC_DIR" ] && [ -d "$SRC_DIR" ] || die "no linux-firmware amdgpu/ source"
}

# --------------------------------------------------------------------------
# Install helpers
# --------------------------------------------------------------------------
ensure_dest() {
    if [ ! -d "$DEST" ]; then
        if ! mkdir -p "$DEST" 2>/dev/null; then
            $SUDO mkdir -p "$DEST" || die "cannot create $DEST"
        fi
    fi
    if [ ! -w "$DEST" ] && [ -n "$SUDO" ]; then
        $SUDO chmod 0755 "$DEST" 2>/dev/null || true
    fi
}

# install SRC -> DEST/NAME (uses sudo if needed).
install_file() {
    src="$1"; name="$2"
    if ! cp "$src" "$DEST/$name" 2>/dev/null; then
        $SUDO cp "$src" "$DEST/$name" || die "cannot install $name to $DEST"
    fi
    chmod 0644 "$DEST/$name" 2>/dev/null || $SUDO chmod 0644 "$DEST/$name" 2>/dev/null || true
}

# alias SRCNAME -> DESTNAME if SRCNAME exists in source and DESTNAME missing.
alias_fw() {
    srcname="$1"; destname="$2"
    [ -f "$SRC_DIR/$srcname" ] || return 0
    if [ ! -f "$DEST/$destname" ]; then
        install_file "$SRC_DIR/$srcname" "$destname"
    fi
}

count_matching() { ls "$DEST" 2>/dev/null | grep -c "$1" || true; }

# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------
main() {
    if [ -z "$DL_TOOL" ] && ! have git; then
        die "need git, curl, or wget (none found)"
    fi

    log "destination: $DEST"
    resolve_source
    ensure_dest

    # ---- PSP (security processor) : psp_* ----
    # linux-firmware ships psp_<ip>_<ver>_*.bin; copy everything PSP and add
    # kext-friendly aliases used by AMDRM (kPSPFirmware*).
    local f
    for f in "$SRC_DIR"/psp_*; do
        [ -e "$f" ] || continue
        install_file "$f" "$(basename "$f")"
    done
    # Aliases for names the kext requests explicitly.
    alias_fw "${PSP_TAG}_sos.bin"            "psp_sos.bin"
    alias_fw "psp_13_0_0_sos.bin"            "psp_sos.bin"
    alias_fw "${PSP_TAG}_sos_kicker.bin"     "psp_sos_kicker.bin"
    alias_fw "${PSP_TAG}_ta.bin"             "psp_ta.bin"
    alias_fw "psp_13_0_0_ta.bin"             "psp_ta.bin"
    alias_fw "${PSP_TAG}_ta_kicker.bin"      "psp_ta_kicker.bin"
    alias_fw "${PSP_TAG}_asd.bin"            "psp_asd.bin"
    alias_fw "${PSP_TAG}_tos.bin"            "psp_tos.bin"
    alias_fw "${PSP_TAG}_kdb.bin"            "psp_kdb.bin"
    alias_fw "${PSP_TAG}_spl.bin"            "psp_spl.bin"
    alias_fw "${PSP_TAG}_sysdrv.bin"         "psp_sysdrv.bin"
    alias_fw "${PSP_TAG}_soc_drv.bin"        "psp_soc_drv.bin"
    alias_fw "${PSP_TAG}_sec_dbg.bin"        "psp_sec_dbg.bin"
    alias_fw "${PSP_TAG}_rl.bin"             "psp_rl.bin"

    # ---- GFX / RLC / CP : gfx_* ----
    # gfx1036 upstream name is gfx1036_*.bin; kext requests gfx_*.bin.
    for f in "$SRC_DIR"/gfx_*.bin "$SRC_DIR"/${GPU_TAG}_*.bin; do
        [ -e "$f" ] || continue
        install_file "$f" "$(basename "$f")"
    done
    # Aliases: gfx1036_me.bin -> gfx_me.bin, etc. (strip the "1036" tag).
    alias_fw "${GPU_TAG}_pfp.bin"   "gfx_pfp.bin"
    alias_fw "${GPU_TAG}_me.bin"    "gfx_me.bin"
    alias_fw "${GPU_TAG}_mec.bin"   "gfx_mec.bin"
    alias_fw "${GPU_TAG}_mec2.bin"  "gfx_mec2.bin"
    alias_fw "${GPU_TAG}_ce.bin"    "gfx_ce.bin"
    alias_fw "${GPU_TAG}_rlc.bin"   "gfx_rlc.bin"
    alias_fw "${GPU_TAG}_rlcv.bin"  "gfx_rlcv.bin"
    alias_fw "${GPU_TAG}_imu.bin"   "gfx_imu.bin"
    # shared fallbacks if gfx1036 variants are absent
    alias_fw "gfx1030_pfp.bin"   "gfx_pfp.bin"
    alias_fw "gfx1030_me.bin"    "gfx_me.bin"
    alias_fw "gfx1030_mec.bin"   "gfx_mec.bin"
    alias_fw "gfx1030_mec2.bin"  "gfx_mec2.bin"
    alias_fw "gfx1030_ce.bin"    "gfx_ce.bin"
    alias_fw "gfx1030_rlc.bin"   "gfx_rlc.bin"

    # ---- SMU / SDMA / VCN / DMCUB ----
    for name in smu_13_0_0.bin sdma_5_2_0.bin vcn_3_1_0.bin dmcub_1_0_0.bin; do
        if [ -f "$SRC_DIR/$name" ]; then
            install_file "$SRC_DIR/$name" "$name"
        fi
    done

    # ---- verify ----
    local psp_n gfx_n
    psp_n="$(count_matching '^psp_')"
    gfx_n="$(count_matching '^gfx')"
    log "installed PSP blobs: $psp_n ; GFX blobs: $gfx_n"

    # Required-ish pieces (warn, don't hard-fail, since upstream naming varies).
    local need
    for need in smu_13_0_0.bin sdma_5_2_0.bin vcn_3_1_0.bin dmcub_1_0_0.bin; do
        if [ ! -f "$DEST/$need" ]; then
            log "warning: $need not found in source (left uninstalled)"
        fi
    done
    if [ "$psp_n" = "0" ]; then log "warning: no psp_* installed"; fi
    if [ "$gfx_n" = "0" ]; then log "warning: no gfx* installed"; fi

    log "done -> $DEST"
    log "expected names: psp_*  gfx_*  smu_13_0_0.bin  sdma_5_2_0.bin  vcn_3_1_0.bin  dmcub_1_0_0.bin"
}

main "$@"
