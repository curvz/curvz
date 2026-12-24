#!/usr/bin/env bash
# Curvz install script
#
# Usage:
#   ./install.sh                     build if needed, install per-user to ~/.local
#   ./install.sh --release   build an optimised copy in build-release/, install that
#   ./install.sh --rebuild           run a clean ./build.sh first
#   ./install.sh --prefix /usr/local system-wide (run with sudo; build first
#                                    as your own user so build/ isn't root-owned)
#
# Installs the binary, desktop entry, metainfo, MIME type, app icon, and the
# bundled share/curvz/{scripts,welcome}, then refreshes the desktop, MIME, and
# icon caches (the post-install hook in CMakeLists.txt does that part).
# Undo with ./uninstall.sh, using the same --prefix if you gave one here.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# --release (see above) may go anywhere on the line: note it, drop it from the
# options the rest of this script reads.
RELEASE=0
BUILD_TREE=build
rel_args=()
for a in "$@"; do
    if [ "$a" = --release ]; then RELEASE=1; BUILD_TREE=build-release; else rel_args+=("$a"); fi
done
set -- ${rel_args[@]+"${rel_args[@]}"}

# A build-release/ made in another folder (the project moved) makes CMake refuse.
# It is only a build folder: start it fresh.
if [ "$RELEASE" = 1 ] && [ -f build-release/CMakeCache.txt ]; then
    was="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' build-release/CMakeCache.txt)"
    if [ "$(realpath -m "$was")" != "$(realpath .)" ]; then
        echo "build-release/ was made for $was -- starting it fresh"
        rm -rf build-release
    fi
fi

BUILD_DIR="$BUILD_TREE"
PREFIX=""
REBUILD=0

usage() { sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; }

# ── Parse args ────────────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)    PREFIX="${2:?--prefix needs a path}"; shift 2 ;;
        --prefix=*)  PREFIX="${1#*=}"; shift ;;
        --rebuild)   REBUILD=1; shift ;;
        --help|-h)   usage; exit 0 ;;
        *)
            echo "Unknown argument: $1" >&2
            echo "Try: $0 --help" >&2
            exit 1
            ;;
    esac
done

# ── Build ─────────────────────────────────────────────────────────────────────
# No configured build (or --rebuild): full clean build via build.sh.
# Otherwise an incremental build so the install never ships a stale binary.
if [[ $REBUILD -eq 1 || ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    if [[ $EUID -eq 0 && -n "${SUDO_USER:-}" ]]; then
        echo "No build yet. Run ./build.sh (or ./install.sh) as your own user" >&2
        echo "first, then re-run this with sudo." >&2
        exit 1
    fi
    if [[ $RELEASE -eq 1 ]]; then
        [[ "${SKIP_DEPS:-0}" == 1 ]] || ./build.sh --deps
        rm -rf "$BUILD_DIR"
        CXX=clang++ cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
        cmake --build "$BUILD_DIR" -- -j"$(nproc)"
    else
        ./build.sh
    fi
else
    # An older build-release/ may not have been configured as a release.
    if [[ $RELEASE -eq 1 ]]; then cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release; fi
    cmake --build "$BUILD_DIR" -- -j"$(nproc)"
fi

# ── Install ───────────────────────────────────────────────────────────────────
INSTALL_ARGS=(--install "$BUILD_DIR")
[[ -n "$PREFIX" ]] && INSTALL_ARGS+=(--prefix "$PREFIX")

TARGET="${PREFIX:-$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' "$BUILD_DIR/CMakeCache.txt")}"
mkdir -p "$TARGET" 2>/dev/null || true
if [[ ! -w "$TARGET" ]]; then
    echo "Can't write to $TARGET. For a system prefix, run:" >&2
    echo "  sudo $0 --prefix $TARGET" >&2
    exit 1
fi

cmake "${INSTALL_ARGS[@]}"

echo ""
echo "Curvz installed to $TARGET"
if [[ "$TARGET" == "$HOME/.local" ]] && [[ ":$PATH:" != *":$HOME/.local/bin:"* ]]; then
    echo "Note: ~/.local/bin is not on your PATH. The launcher entry works"
    echo "regardless; add it to PATH to run 'curvz' from a terminal."
fi
