#!/bin/bash
# Entrypoint for the PicoGUS build image: builds one or more firmware variants
# from the repo bind-mounted at /src and copies the resulting .uf2 files to /out.
#
# Usage:  docker run --rm -v "$PWD:/src" -v "$PWD/out:/out" picogus-build [TYPE...]
set -euo pipefail

SRC=/src
OUT=/out
BUILD_ROOT=${BUILD_ROOT:-/build}

# Firmware variant -> .uf2 basename, mirroring the FW_TARGET names in
# sw/CMakeLists.txt. Keep in sync if a new PROJECT_TYPE is added there.
uf2_name_for() {
    case "$1" in
        MULTIFW)       echo picogus ;;
        GUS)           echo pg-gus ;;
        SB_EMU8950)    echo pg-sb-emu8950 ;;
        SB_YMF262)     echo pg-sb-ymf262 ;;
        SB_YM3812)     echo pg-sb-ym3812 ;;
        SB_DBOPL3)     echo pg-sb-dbopl3 ;;
        ADLIB)         echo pg-adlib ;;
        ADLIB_YMF262)  echo pg-adlib-ymf262 ;;
        ADLIB_YM3812)  echo pg-adlib-ym3812 ;;
        ADLIB_DBOPL3)  echo pg-adlib-dbopl3 ;;
        MPU)           echo pg-mpu ;;
        PSG)           echo pg-psg ;;
        USB)           echo pg-usb ;;
        NE2K)          echo pg-ne2k ;;
        ANALYZER)      echo pg-analyzer ;;
        *)             echo "" ;;
    esac
}

if [ ! -f "$SRC/sw/CMakeLists.txt" ]; then
    echo "error: no PicoGUS checkout at $SRC." >&2
    echo "       Bind-mount the repo root, e.g. -v \"\$PWD:/src\"" >&2
    exit 1
fi

if [ ! -d "$OUT" ]; then
    echo "error: no output directory mounted at $OUT." >&2
    echo "       Bind-mount one, e.g. -v \"\$PWD/out:/out\"" >&2
    exit 1
fi

# The bind-mounted repo is owned by the host user, not by whoever we run as.
git config --global --add safe.directory '*' 2>/dev/null || true

# The vendored TinyUSB fork is mandatory — an SDK-TinyUSB build would compile
# against the wrong stack. Init submodules if the working copy allows it.
if [ ! -f "$SRC/sw/tinyusb/src/tusb.h" ]; then
    echo "==> Submodules missing; initialising"
    if ! git -C "$SRC" submodule update --init --recursive; then
        echo "error: could not init submodules (is $SRC mounted read-only?)." >&2
        echo "       Run 'git submodule update --init --recursive' on the host." >&2
        exit 1
    fi
fi

TYPES=("$@")
if [ ${#TYPES[@]} -eq 0 ]; then
    # shellcheck disable=SC2206
    TYPES=(${PROJECT_TYPE:-USB})
fi

for TYPE in "${TYPES[@]}"; do
    UF2=$(uf2_name_for "$TYPE")
    if [ -z "$UF2" ]; then
        echo "error: unknown PROJECT_TYPE '$TYPE'" >&2
        exit 1
    fi

    BUILD_DIR="$BUILD_ROOT/$TYPE"
    CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=Release -DPROJECT_TYPE="$TYPE")

    # Ninja everywhere except MULTIFW. MULTIFW builds uf2create via
    # ExternalProject_Add, which declares no BYPRODUCTS, so Ninja fails with
    # "'uf2create/uf2create', missing and no known rule to make it". CI doesn't
    # hit this because it uses the default Makefiles generator — so do the same
    # here. Drop this special case if FindUF2CREATE.cmake ever gains BYPRODUCTS.
    GENERATOR=${CMAKE_GENERATOR:-Ninja}
    if [ "$TYPE" = "MULTIFW" ] && [ -z "${CMAKE_GENERATOR:-}" ]; then
        GENERATOR="Unix Makefiles"
    fi

    # NE2K is Pico W only; CI passes this board explicitly. Other variants use
    # the picogus2 default unless the caller overrides PICO_BOARD.
    BOARD=${PICO_BOARD:-}
    if [ -z "$BOARD" ] && [ "$TYPE" = "NE2K" ]; then
        BOARD=picow_fast
    fi
    if [ -n "$BOARD" ]; then
        CMAKE_ARGS+=(-DPICO_BOARD="$BOARD")
    fi

    # Debug logging over UART0 (DBG_PRINTF/DBG_PUTS) — off unless asked for.
    if [ "${PGDEBUG:-}" = "ON" ]; then
        CMAKE_ARGS+=(-DPGDEBUG=ON)
    fi

    if command -v ccache >/dev/null && [ -d "$CCACHE_DIR" ]; then
        CMAKE_ARGS+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache
                     -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
    fi

    echo "==> Configuring $TYPE${BOARD:+ (board: $BOARD)} [$GENERATOR]"
    cmake -S "$SRC/sw" -B "$BUILD_DIR" -G "$GENERATOR" "${CMAKE_ARGS[@]}"

    echo "==> Building $TYPE"
    cmake --build "$BUILD_DIR" --parallel "$(nproc)"

    if [ ! -f "$BUILD_DIR/$UF2.uf2" ]; then
        echo "error: build finished but $UF2.uf2 was not produced" >&2
        exit 1
    fi

    cp "$BUILD_DIR/$UF2.uf2" "$OUT/"
    # We build as root, so hand the artifact to whoever owns the mounted output
    # dir — otherwise it lands root-owned on the host. busybox chown has no
    # --reference, hence the stat.
    chown "$(stat -c '%u:%g' "$OUT")" "$OUT/$UF2.uf2" 2>/dev/null || true
    echo "==> $OUT/$UF2.uf2"
done

echo "==> Done. Built: ${TYPES[*]}"
ls -l "$OUT"
