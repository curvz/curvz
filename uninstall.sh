#!/usr/bin/env bash
# Curvz uninstall script
#
# Usage:
#   ./uninstall.sh                     remove the per-user install from ~/.local
#   ./uninstall.sh --prefix /usr/local remove a system-wide install (with sudo)
#
# Removes the binary, desktop entry, metainfo, MIME type, app icon, and the
# bundled share/curvz/{scripts,welcome}, then refreshes the desktop, MIME, and
# icon caches. Settings in ~/.config/curvz and the log in ~/.local/share/curvz
# are left alone.
#
# Needs no build directory: the file list lives in cmake/CurvzUninstall.cmake,
# so this works even after build.sh has wiped build/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

PREFIX="$HOME/.local"

usage() { sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; }

# ── Parse args ────────────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)    PREFIX="${2:?--prefix needs a path}"; shift 2 ;;
        --prefix=*)  PREFIX="${1#*=}"; shift ;;
        --help|-h)   usage; exit 0 ;;
        *)
            echo "Unknown argument: $1" >&2
            echo "Try: $0 --help" >&2
            exit 1
            ;;
    esac
done

# App ID comes from CMakeLists.txt, its single source of truth.
APP_ID="$(sed -n 's/^set(CURVZ_APP_ID "\(.*\)")/\1/p' CMakeLists.txt)"
if [[ -z "$APP_ID" ]]; then
    echo "Couldn't read CURVZ_APP_ID from CMakeLists.txt" >&2
    exit 1
fi

if [[ -d "$PREFIX" && ! -w "$PREFIX" ]]; then
    echo "Can't write to $PREFIX. Run:" >&2
    echo "  sudo $0 --prefix $PREFIX" >&2
    exit 1
fi

cmake -DPREFIX="$PREFIX" -DAPP_ID="$APP_ID" -P cmake/CurvzUninstall.cmake
