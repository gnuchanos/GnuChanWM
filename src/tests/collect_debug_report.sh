#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 || $# -gt 3 ]]; then
    echo "usage: $0 <test-result> [wm-log] [binary]" >&2
    exit 2
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TEST_RESULT="$1"
WM_LOG="${2-}"
WM_BINARY="${3-}"

printf 'GnuChanWM diagnostic summary\n'
printf 'Generated: %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
if git -C "$ROOT" rev-parse --short HEAD >/dev/null 2>&1; then
    printf 'Commit: %s\n' "$(git -C "$ROOT" rev-parse --short HEAD)"
else
    printf 'Commit: unavailable\n'
fi
if [[ -n "$WM_BINARY" && -f "$WM_BINARY" ]]; then
    printf 'Binary SHA256: %s\n' "$(sha256sum "$WM_BINARY" | cut -d ' ' -f 1)"
else
    printf 'Binary SHA256: unavailable\n'
fi
printf 'Test result: %s\n' "$TEST_RESULT"

if command -v xdpyinfo >/dev/null 2>&1 && xdpyinfo >/dev/null 2>&1; then
    xdpyinfo | awk '/vendor string:/ { vendor=$0 }
                   /vendor release number:/ { release=$0 }
                   /dimensions:/ && !seen { dimensions=$0; seen=1 }
                   /resolution:/ && !dpi { dpi=$0 }
                   END {
                       print "X server: " (vendor ? vendor : "unknown")
                       print "X release: " (release ? release : "unknown")
                       print "Display: " (dimensions ? dimensions : "unknown")
                       print "Scale: " (dpi ? dpi : "unknown")
                   }'
else
    printf 'X server: unavailable\nDisplay: unavailable\nScale: unavailable\n'
fi

if command -v wine >/dev/null 2>&1; then
    printf 'Wine: %s\n' "$(wine --version 2>/dev/null | head -n 1)"
else
    printf 'Wine: unavailable\n'
fi

if [[ -n "$WM_LOG" && -r "$WM_LOG" ]]; then
    printf 'WM log summary: readable; X errors=%s; warnings=%s\n' \
        "$(grep -c 'gnuchanwm: X error:' "$WM_LOG" || true)" \
        "$(grep -ci 'warning' "$WM_LOG" || true)"
else
    printf 'WM log summary: unavailable\n'
fi
