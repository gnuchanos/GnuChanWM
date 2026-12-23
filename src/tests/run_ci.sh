#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT

CC="${CC:-gcc}"
read -r -a X_CFLAGS <<< "$(pkg-config --cflags x11 xft)"
COMMON_FLAGS=(-std=c99 -Wall -Wextra -Wno-unused-parameter -D_DEFAULT_SOURCE
              -ffunction-sections -fdata-sections -I"$ROOT" "${X_CFLAGS[@]}")
COMMON_LIBS=(-Wl,--gc-sections -lX11)

"$CC" "${COMMON_FLAGS[@]}" \
    "$ROOT/tests/test_screenshot_bindings.c" \
    "$ROOT/wm_config_parser.c" "$ROOT/wm_config_file.c" \
    "$ROOT/wm_config_apply.c" "$ROOT/wm_core.c" "$ROOT/wm_frame.c" \
    "$ROOT/wm_frame_geometry.c" "$ROOT/wm_style.c" \
    "${COMMON_LIBS[@]}" -lm -o "$BUILD_DIR/test_screenshot_bindings"
"$BUILD_DIR/test_screenshot_bindings" "$ROOT/config/config.conf"
echo "PASS test_screenshot_bindings"

if ! command -v xvfb-run >/dev/null 2>&1; then
    echo "error: xvfb-run is required for the remaining X11 tests" >&2
    exit 2
fi

for name in test_state_atom test_protocol_updates; do
    "$CC" "${COMMON_FLAGS[@]}" \
        "$ROOT/tests/$name.c" "$ROOT/wm_core.c" \
        "${COMMON_LIBS[@]}" -o "$BUILD_DIR/$name"
    xvfb-run -a "$BUILD_DIR/$name"
    echo "PASS $name"
done

mapfile -t WM_SOURCES < <(find "$ROOT" -maxdepth 1 -type f -name '*.c' \
    ! -name 'GnuChanWM.c' -print | sort)
read -r -a WM_LIBS <<< "$(pkg-config --libs x11 xft xcursor imlib2 \
    xcomposite xdamage xrender xrandr xscrnsaver xext xfixes gl)"
WM_LIBS+=(-lm)
for name in test_manage_configure test_frame_move_redraw; do
    "$CC" -std=c99 -Wall -Wextra -Wno-unused-parameter -D_DEFAULT_SOURCE \
        -I"$ROOT" "${X_CFLAGS[@]}" "$ROOT/tests/$name.c" \
        "${WM_SOURCES[@]}" "${WM_LIBS[@]}" -o "$BUILD_DIR/$name"
    if [[ "$name" == test_manage_configure ]]; then
        GNUCHANWM_TEST_CONFIG="$ROOT/config/config.conf" \
            xvfb-run -a "$BUILD_DIR/$name"
    else
        xvfb-run -a "$BUILD_DIR/$name"
    fi
    echo "PASS $name"
done

"$CC" "${COMMON_FLAGS[@]}" \
    "$ROOT/tests/test_transient_minimize.c" \
    "$ROOT/wm_core.c" "$ROOT/wm_frame.c" \
    "$ROOT/wm_frame_geometry.c" "$ROOT/wm_style.c" \
    "${COMMON_LIBS[@]}" -lXtst -o "$BUILD_DIR/test_transient_minimize"
xvfb-run -a "$BUILD_DIR/test_transient_minimize"
echo "PASS test_transient_minimize"

PYTHONPYCACHEPREFIX="$BUILD_DIR/pycache" python3 -m py_compile "$ROOT/makefile.py"
git -C "$ROOT/.." diff --check
