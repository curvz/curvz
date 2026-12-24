#!/usr/bin/env bash
# Curvz build script
#
# Usage:
#   ./build.sh        — production build
#   ./build.sh --deps — only check what the build needs
#
# s219 m1: the --diagnostic flag and CURVZ_DIAGNOSTIC option are gone.
# The Scripter window and all scripting TUs compile unconditionally;
# whether the Scripter opens at runtime is the user preference
# AppPreferences::scripter_enabled, surfaced as Developer ▸ Scripting
# in the hamburger menu and Application ▸ Developer in the inspector.
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# ── Dependencies ──────────────────────────────────────────────────────────────
# If something the build needs is missing, say what it is and print the line
# that installs it. This never installs anything itself.
#   ./build.sh --deps        only check; lists the optional extras too
#   SKIP_DEPS=1 ./build.sh   build without checking
# req/opt | test (any one passing will do) | what it is | Fedora | Debian/Ubuntu | Arch
DEPS=(
    "req|cmd:cmake|cmake (runs the build)|cmake|cmake|cmake"
    "req|cmd:clang++|clang (the C++ compiler)|clang|clang|clang"
    "req|cmd:make,cmd:ninja|make|make|make|make"
    "req|cmd:pkg-config|pkg-config (finds libraries)|pkgconf-pkg-config|pkg-config|pkgconf"
    "req|cmd:glib-compile-resources|GLib tools (pack the icons)|glib2-devel|libglib2.0-dev-bin|glib2-devel"
    "req|pc:gtkmm-4.0 >= 4.14|gtkmm 4.14 or newer (the windows and buttons)|gtkmm4.0-devel|libgtkmm-4.0-dev|gtkmm-4.0"
    "req|pc:cairomm-1.16|cairomm (drawing)|cairomm1.16-devel|libcairomm-1.16-dev|cairomm-1.16"
    "req|pc:pangomm-2.48|pangomm (text)|pangomm2.48-devel|libpangomm-2.48-dev|pangomm-2.48"
    "req|pc:libpng|libpng (PNG images)|libpng-devel|libpng-dev|libpng"
    "req|pc:fontconfig|fontconfig (finds fonts)|fontconfig-devel|libfontconfig-dev|fontconfig"
    "req|pc:freetype2|FreeType (fonts)|freetype-devel|libfreetype-dev|freetype2"
    "req|pc:spdlog,hdr:spdlog/spdlog.h|spdlog (logging)|spdlog-devel|libspdlog-dev|spdlog"
    "req|pc:nlohmann_json,hdr:nlohmann/json.hpp|nlohmann json (file formats)|json-devel|nlohmann-json3-dev|nlohmann-json"
    "req|hdr:cmark.h,cmd:git|git (fetches cmark, the manual reader)|git|git|git"
    "opt|hdr:hyphen.h,hdr:hyphen/hyphen.h|libhyphen (automatic hyphenation)|hyphen-devel|libhyphen-dev|hyphen"
)

dep_found() {   # dep_found "kind:name,kind:name" -- true if any one is here
    local t m IFS=,
    for t in $1; do
        case $t in
            cmd:*)  if command -v "${t#cmd:}" >/dev/null 2>&1; then return 0; fi ;;
            pc:*)   if pkg-config --exists "${t#pc:}" >/dev/null 2>&1; then return 0; fi ;;
            hdr:*)  if echo "#include <${t#hdr:}>" | "${CXX:-c++}" -E -x c++ - >/dev/null 2>&1; then return 0; fi ;;
            perl:*) m="${t#perl:}"
                    if perl -e "use ${m// /; use };" >/dev/null 2>&1; then return 0; fi ;;
        esac
    done
    return 1
}

check_deps() {   # check_deps req|opt -- lists what's missing; true if nothing is
    local want=$1 col=0 tool="" ids="" row need test what fed deb arch pkg
    local lacking=() pkgs=()
    if [ -r /etc/os-release ]; then ids=" $(. /etc/os-release; echo "${ID:-} ${ID_LIKE:-}") "; fi
    case $ids in
        *" fedora "*|*" rhel "*)   tool="sudo dnf install"; col=1 ;;
        *" debian "*|*" ubuntu "*) tool="sudo apt install"; col=2 ;;
        *" arch "*)                tool="sudo pacman -S --needed"; col=3 ;;
    esac
    for row in "${DEPS[@]}"; do
        IFS='|' read -r need test what fed deb arch <<< "$row"
        if [ "$need" != "$want" ] || dep_found "$test"; then continue; fi
        case $col in 1) pkg=$fed ;; 2) pkg=$deb ;; 3) pkg=$arch ;; *) pkg="-" ;; esac
        if [ $col != 0 ] && [ "$pkg" = "-" ]; then what="$what -- not packaged for this system"; fi
        lacking+=("$what")
        if [ "$pkg" != "-" ] && [[ " ${pkgs[*]-} " != *" $pkg "* ]]; then pkgs+=("$pkg"); fi
    done
    if [ ${#lacking[@]} -eq 0 ]; then return 0; fi
    echo ""
    if [ "$want" = req ]; then echo "Curvz needs these before it can build:"
    else echo "Optional -- Curvz builds without these, but does more with them:"; fi
    echo ""
    printf '    %s\n' "${lacking[@]}"
    echo ""
    if [ ${#pkgs[@]} -gt 0 ]; then
        echo "To install:"
        echo ""
        echo "    $tool ${pkgs[*]}"
        echo ""
    elif [ $col = 0 ]; then
        echo "Install the development packages for these with your system's package manager."
        echo ""
    fi
    return 1
}

if [ "${1:-}" = "--deps" ]; then
    ok=0
    if check_deps req; then echo "Curvz: everything needed to build is installed."; else ok=1; fi
    check_deps opt || true
    exit $ok
elif [ "${SKIP_DEPS:-0}" != 1 ] && ! check_deps req; then
    echo "Then run this again. (Nothing was installed or built."
    echo "To build without this check: SKIP_DEPS=1 ./build.sh)"
    exit 1
fi
# ──────────────────────────────────────────────────────────────────────────────


# ── Parse args ────────────────────────────────────────────────────────────────
for arg in "$@"; do
    case "$arg" in
        --help|-h)
            echo "Usage: $0 [--deps]"
            echo ""
            echo "No build flags — Scripter is a runtime preference now"
            echo "(toggle in Developer > Scripting from the hamburger menu, or"
            echo "in the Application > Developer subsection of the inspector)."
            exit 0
            ;;
        *)
            echo "Unknown argument: $arg" >&2
            echo "Try: $0 --help" >&2
            exit 1
            ;;
    esac
done

# ── Clean build directory ─────────────────────────────────────────────────────
rm -rf build
mkdir build
cd build

# ── Configure + build ─────────────────────────────────────────────────────────
CXX=clang++ cmake ..
cmake --build . -- -j"$(nproc)"

echo ""
echo "Build complete: ./build/curvz"
