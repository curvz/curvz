cmake_minimum_required(VERSION 3.20)

# ── Policy: CMP0135 — FetchContent extract-timestamp behaviour ────────────────
# CMake 3.24+ prefers extraction-time timestamps over archive timestamps for
# URL-based FetchContent so that dependents rebuild whenever the URL changes.
# Setting NEW silences the per-configure dev warning and gives us the saner
# behaviour. The if(POLICY ...) guard makes this a no-op on older CMakes
# (we still target a 3.20 minimum).
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# ── Compilers — set BEFORE project() so CMake's auto-detection picks them up
# on first configure. Setting them after project() triggers a "variables have
# changed" cache invalidation loop on subsequent configures, which manifests
# as CMake endlessly re-running itself.
#
# Default to clang on systems where it's the natural choice (Fedora aarch64
# dev box), but yield to anything the build environment has already set —
# either via CC/CXX env vars or via a prior cache entry. This lets the same
# CMakeLists work natively under clang AND inside the GNOME Flatpak SDK
# (which ships GCC, not clang).
if(NOT DEFINED CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    set(CMAKE_C_COMPILER   "/usr/bin/clang"   CACHE STRING "C compiler")
endif()
if(NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    set(CMAKE_CXX_COMPILER "/usr/bin/clang++" CACHE STRING "C++ compiler")
endif()

project(curvz VERSION 0.9.0 LANGUAGES C CXX)

# ── Application identity ──────────────────────────────────────────────────────
# Single source of truth for the freedesktop application ID. Used at install
# time to name the .desktop file, metainfo, MIME XML, and the hicolor app icon.
# Must match the string passed to Gtk::Application(...) in src/Application.cpp.
set(CURVZ_APP_ID "io.github.curvz.Curvz")

# ── Install prefix — default to the per-user ~/.local (s361) ──────────────────
# Matches the other gtkmm apps: `cmake --install build` needs no sudo and
# lands in ~/.local/{bin,share}, which GNOME already searches for launchers,
# MIME types, and icons. Only applies when no prefix was given — an explicit
# -DCMAKE_INSTALL_PREFIX (or flatpak-builder's /app) still wins.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local" CACHE PATH "Install prefix" FORCE)
endif()
message(STATUS "Install prefix: ${CMAKE_INSTALL_PREFIX}")

# ── Parallel build — use all available cores by default ───────────────────────
include(ProcessorCount)
ProcessorCount(CPU_COUNT)
if(CPU_COUNT GREATER 1)
    set(CMAKE_BUILD_PARALLEL_LEVEL ${CPU_COUNT} CACHE STRING "Parallel build jobs")
endif()

# ── Build type — default to Debug for development ─────────────────────────────
# Override at configure time with: cmake -B build -DCMAKE_BUILD_TYPE=Release
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

# s219 m1 — the CURVZ_DIAGNOSTIC option is gone. The Scripter window,
# its listener, the model Scriptables (LayersScriptable / GuidesScriptable),
# and the panel-as-Scriptable (StylesPanelScriptable) now compile into
# every build unconditionally. Whether the Scripter actually opens at
# runtime is a user preference (AppPreferences::scripter_enabled), wired
# to a "Developer ▸ Scripting" menu item and an Application ▸ Developer
# inspector switch. Production users who never flip the toggle pay
# nothing beyond the binary size of a few extra TUs.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# s135 m3: silence GCC's -Wpsabi advisory notes. These fire when GCC's
# calling convention for a particular type differs between compiler
# versions (e.g. std::pair<double,double> changed in GCC 10.1 to match
# C++14 even when C++17 is enabled). The note is purely informational
# and aimed at distro maintainers shipping ABI-stable libraries who mix
# objects across compiler versions. Curvz is built and shipped as a
# single binary (native or Flatpak) where every translation unit is
# compiled by the same compiler — there is no ABI boundary where this
# matters. Targeted suppression keeps the rest of the warning set live;
# the next dev shouldn't have to re-derive why this one was silenced.
# Clang doesn't emit -Wpsabi so the flag is GCC-only.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wno-psabi)
endif()

# ── Dependencies ──────────────────────────────────────────────────────────────
find_package(PkgConfig REQUIRED)

pkg_check_modules(GTKMM    REQUIRED gtkmm-4.0)
pkg_check_modules(CAIRO    REQUIRED cairo)
pkg_check_modules(CAIROMM  REQUIRED cairomm-1.16)
pkg_check_modules(PANGOMM    REQUIRED pangomm-2.48)
pkg_check_modules(PANGOCAIRO REQUIRED pangocairo)
pkg_check_modules(PANGOFT2   REQUIRED pangoft2)
pkg_check_modules(FREETYPE   REQUIRED freetype2)
pkg_check_modules(FONTCONFIG REQUIRED fontconfig)
pkg_check_modules(PNG      REQUIRED libpng)
pkg_check_modules(GIO      REQUIRED gio-2.0)

# nlohmann/json — try system package first, fall back to FetchContent
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# spdlog — try system package first, fall back to FetchContent
find_package(spdlog QUIET)
if(NOT spdlog_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        spdlog
        URL https://github.com/gabime/spdlog/archive/refs/tags/v1.15.3.tar.gz
        URL_HASH SHA256=f89ffd9604b98e4b4c78e95f29e92c31cda4bdb94a1fa6e5b22b4bfee12ac47d
    )
    set(SPDLOG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
    set(SPDLOG_INSTALL        OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(spdlog)
endif()

# Clipper2 — polygon clipping library (Angus Johnson, Boost Software License 1.0).
# Used for compound-capable boolean path operations. The library lives in the
# CPP/ subdirectory of its source tree (SOURCE_SUBDIR). Tests / examples /
# utilities are disabled because we only need the core Clipper2 static lib.
# USINGZ is OFF because we don't use Z-callback features; this keeps only one
# variant of the library built.
# A fetched Clipper2 or cmark is built into Curvz, never installed beside it:
# without this, `cmake --install` also put their headers, static libraries and
# CMake files into ~/.local. (CMake 3.28+; an older one installs them, harmlessly.)
set(CURVZ_FETCH_PRIVATE "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
    set(CURVZ_FETCH_PRIVATE EXCLUDE_FROM_ALL)
endif()

find_package(Clipper2 QUIET)
if(NOT Clipper2_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        Clipper2
        URL https://github.com/AngusJohnson/Clipper2/archive/refs/tags/Clipper2_1.5.4.tar.gz
        URL_HASH SHA256=9d8a35a29d04cd1b7b45f542c0ba48015feece1210036ea9e4efaad3140af4b0
        SOURCE_SUBDIR CPP
        ${CURVZ_FETCH_PRIVATE}
    )
    set(CLIPPER2_UTILS    OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_TESTS    OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_USINGZ   "OFF" CACHE STRING "" FORCE)
    FetchContent_MakeAvailable(Clipper2)
endif()

# cmark — CommonMark parser (John MacFarlane, MIT). Used by HelpWindow to
# parse the in-app manual's markdown sources into a Gtk widget tree. Try
# system package first, fall back to FetchContent.
#
# Target naming notes:
#   • Modern cmark (0.31+) uses standard BUILD_SHARED_LIBS; the resulting
#     target is simply `cmark`. Older `CMARK_STATIC`/`CMARK_SHARED` knobs
#     are deprecated and emit dev warnings.
#   • System find_package may export `cmark::cmark` or `cmark::cmark_static`.
# We normalise to CURVZ_CMARK_TARGET so the link line below is stable.
find_package(cmark QUIET)
if(cmark_FOUND)
    if(TARGET cmark::cmark_static)
        set(CURVZ_CMARK_TARGET cmark::cmark_static)
    elseif(TARGET cmark::cmark)
        set(CURVZ_CMARK_TARGET cmark::cmark)
    else()
        message(FATAL_ERROR "cmark found but no usable target")
    endif()
else()
    include(FetchContent)
    FetchContent_Declare(
        cmark
        GIT_REPOSITORY https://github.com/commonmark/cmark.git
        GIT_TAG        0.31.1
        GIT_SHALLOW    TRUE
        ${CURVZ_FETCH_PRIVATE}
    )
    set(CMARK_TESTS    OFF CACHE BOOL "" FORCE)
    # Modern cmark uses BUILD_SHARED_LIBS to choose static vs shared. We want
    # static so the manual parser is baked into the binary alongside the
    # bundled help/.md files (no runtime dep, single-binary distribution).
    # Save/restore the global so this override only affects cmark — any
    # FetchContent deps declared after this point keep whatever the project
    # had set before.
    set(_curvz_saved_bsl ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(cmark)
    set(BUILD_SHARED_LIBS ${_curvz_saved_bsl} CACHE BOOL "" FORCE)
    unset(_curvz_saved_bsl)
    set(CURVZ_CMARK_TARGET cmark)
endif()

# libhyphen — Frank Liang's TeX hyphenation engine (LibreOffice/OpenOffice
# lineage, GPL/LGPL/MPL tri-license). Used by automatic hyphenation to find
# legal in-word break points (the dictionaries in /usr/share/hyphen, the same
# ones LibreOffice and Pango use). Curvz owns its line-breaking, so it calls
# libhyphen directly rather than going through Pango's wrap pass.
#
# OPTIONAL on purpose: the package ships NO pkg-config or CMake config, so we
# probe with find_path/find_library. When absent the build still succeeds with
# automatic hyphenation compiled out -- MANUAL soft hyphens (U+00AD) need no
# library and keep working. Install to enable:
#   Fedora:  dnf install hyphen-devel hyphen-en
#   Debian:  apt install libhyphen-dev hyphen-en-us
# The header is sometimes /usr/include/hyphen.h, sometimes .../hyphen/hyphen.h.
find_path(HYPHEN_INCLUDE_DIR hyphen.h PATH_SUFFIXES hyphen)
find_library(HYPHEN_LIBRARY NAMES hyphen)
if(HYPHEN_INCLUDE_DIR AND HYPHEN_LIBRARY)
    set(HYPHEN_FOUND TRUE)
    message(STATUS "libhyphen: ${HYPHEN_LIBRARY} (automatic hyphenation enabled)")
else()
    set(HYPHEN_FOUND FALSE)
    message(STATUS "libhyphen not found -- automatic hyphenation disabled "
                   "(manual soft hyphens still work). Install hyphen-devel to enable.")
endif()

# ── Widget names DB (regenerated from source) ────────────────────────────────
# s283 m8: widget_names.db is a tab-separated abbrev → long_name → file:line
# map, bundled into the binary via gresource and read at runtime by
# WidgetNameResolver. Source is the single source of truth — every named
# widget calls curvz::utils::set_name(widget, "abbrev", "long_name") or a
# naming-funnel (add_tool_button / make_tool_button) that forwards to it.
# The widget_names_sync harvester scans src/ and include/ for these calls and
# produces one DB row per match.
#
# Before s283 m8 the DB was hand-synced — Scott or Claude ran
# ./widget_names_sync after sessions that added widgets, otherwise the DB
# drifted behind source. Stale DB shows as `tb_bop_un (?)` instead of
# `tb_bop_un (toolbar_boolean_op_union_btn)` in trace lines — cosmetic, not
# functional, but real (s282 m2 finding flagged tb_bop_un/sb/in missing from
# the DB despite live set_name calls in Toolbar.cpp).
#
# This block puts the harvester in the build graph: any change to a .cpp or
# .hpp under src/ or include/ that's newer than the DB triggers a rerun
# before the gresource bundle picks up the output. CONFIGURE_DEPENDS on the
# glob means new files are picked up automatically without a cmake re-run.
#
# The harvester is fast (greps source files, milliseconds on this codebase
# size) and incremental (CMake skips the rule when DB is newer than every
# source). No measurable build-time cost in the common case.
set(WIDGET_NAMES_DB     "${CMAKE_SOURCE_DIR}/resources/data/widget_names.db")
set(WIDGET_NAMES_SYNC   "${CMAKE_SOURCE_DIR}/widget_names_sync")

file(GLOB_RECURSE WIDGET_NAMES_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/src/*.hpp"
    "${CMAKE_SOURCE_DIR}/include/*.hpp")

add_custom_command(
    OUTPUT  "${WIDGET_NAMES_DB}"
    COMMAND "${WIDGET_NAMES_SYNC}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    DEPENDS ${WIDGET_NAMES_SOURCES} "${WIDGET_NAMES_SYNC}"
    COMMENT "Regenerating widget_names.db from source"
    VERBATIM
)

add_custom_target(curvz_widget_names_gen DEPENDS "${WIDGET_NAMES_DB}")

# ── GLib resources ───────────────────────────────────────────────────────────
# Compile resources.xml → src/curvz-resources.c + include/curvz-resources.h
# Output goes into the source tree (src/ include/) which always exist.
# Adding a new SVG: add it to resources/ and resources.xml, then rebuild.
find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)

set(RESOURCES_XML "${CMAKE_SOURCE_DIR}/resources/resources.xml")
set(RESOURCES_C   "${CMAKE_SOURCE_DIR}/src/curvz-resources.c")
set(RESOURCES_H   "${CMAKE_SOURCE_DIR}/include/curvz-resources.h")

file(GLOB RESOURCE_FILES
    "${CMAKE_SOURCE_DIR}/resources/icons/*.svg"
    "${CMAKE_SOURCE_DIR}/resources/branding/*.svg"
    "${CMAKE_SOURCE_DIR}/resources/data/*.json"
    "${CMAKE_SOURCE_DIR}/resources/data/*.db"
    "${CMAKE_SOURCE_DIR}/resources/help/*.md"
    "${CMAKE_SOURCE_DIR}/resources/help/img/*.png"
    "${CMAKE_SOURCE_DIR}/resources/palettes/*.gpl")

add_custom_command(
    OUTPUT  "${RESOURCES_C}"
    COMMAND ${CMAKE_COMMAND} -E remove -f "${RESOURCES_C}"
    COMMAND "${GLIB_COMPILE_RESOURCES}"
            --target "${RESOURCES_C}"
            --generate-source
            resources.xml
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/resources"
    DEPENDS "${RESOURCES_XML}" ${RESOURCE_FILES} "${WIDGET_NAMES_DB}"
    COMMENT "Compiling GLib resources (source)"
    VERBATIM
)

add_custom_command(
    OUTPUT  "${RESOURCES_H}"
    COMMAND ${CMAKE_COMMAND} -E remove -f "${RESOURCES_H}"
    COMMAND "${GLIB_COMPILE_RESOURCES}"
            --target "${RESOURCES_H}"
            --generate-header
            resources.xml
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/resources"
    DEPENDS "${RESOURCES_XML}" ${RESOURCE_FILES} "${WIDGET_NAMES_DB}"
    COMMENT "Compiling GLib resources (header)"
    VERBATIM
)

# Force both files to be generated before any source is compiled
add_custom_target(curvz_resources_gen DEPENDS "${RESOURCES_C}" "${RESOURCES_H}")

# ── Sources ───────────────────────────────────────────────────────────────────
set(SOURCES
    src/main.cpp
    src/Application.cpp
    src/MainWindow.cpp
    # s164 m1 — MainWindow.cpp split (see top of include/MainWindow.hpp for the
    # category vocabulary and per-method index). Originally one ~7000-line TU;
    # split into categorized TUs that all compile into the same Curvz::MainWindow
    # class. MainWindow.cpp itself is now ~375 lines of glue (ctor + cross-cutting
    # orchestrators); the meat lives in the files below.
    # s165 m1 — sub-TU consolidation. The s164 ship had per-domain sub-TUs
    # (MainWindow_zones_headerbar.cpp, _menu.cpp, _layout.cpp, _overlays.cpp;
    # MainWindow_handlers_documents.cpp, _edit.cpp, _library.cpp, _effects.cpp,
    # _guides.cpp, _macros.cpp). Project rule: any MainWindow_<bucket>_<sub>.cpp
    # collapses into MainWindow_<bucket>.cpp. The 10 sub-TUs merged back into
    # MainWindow_zones.cpp and MainWindow_handlers.cpp; sections within each
    # are demarcated by banner comments and named in the per-method category
    # tags' parenthetical (e.g. `// category: handler (documents)`).
    src/MainWindow_zones.cpp
    src/MainWindow_bindings.cpp
    src/MainWindow_handlers.cpp
    src/MainWindow_helpers.cpp
    src/NewDocumentDialog.cpp
    src/OffsetPathDialog.cpp
    src/TranslateDialog.cpp  # s205 m4 — pivot-aware transform hub
    src/GradientDialog.cpp
    src/SaveAsTemplateDialog.cpp
    src/ManageTemplatesDialog.cpp
    src/ShortcutsDialog.cpp
    src/HelpWindow.cpp
    src/ProgressDialog.cpp  # s277 m1 — long-op progress envelope
    src/StepRepeatPopover.cpp
    src/BlendPopover.cpp
    src/WarpPopover.cpp
    # s146 m3: WarpDialog removed — warp creation seeds from AppPreferences
    # defaults (inspector Application ▸ Warp), editing lives in the
    # always-visible Object ▸ Warp inspector section.
    # s147 m3: ThemesDialog removed — ThemesPanel in Content is the
    # canonical surface (always-visible, kill-the-commit-gate per the
    # discovery-not-commit principle). Scott deletes
    # include/ThemesDialog.hpp and src/ThemesDialog.cpp on his end.
    src/MacroSystem.cpp
    src/MacroManagerWindow.cpp
    src/MacroEditorWindow.cpp
    # s139 m2: app-tier user preferences (boolean cleanup toggle and
    # whatever future app-tier knobs land). Persists at
    # ~/.config/curvz/preferences.json. Sibling to MacroSystem in
    # role: singleton, load on startup, save on every change.
    src/AppPreferences.cpp
    # s144 m3: most-recently-used .curvz project paths. Separate from
    # AppPreferences (different kind of state — high-churn list vs slow
    # settings) and persists at ~/.config/curvz/recent_projects.json.
    # Drives the File ▸ Open Recent submenu.
    src/RecentProjects.cpp
    src/Canvas.cpp
    src/Canvas_input.cpp  # s161 — Canvas split, INPUT TU (event state machines)
    src/Canvas_ops.cpp    # s161 — Canvas split, OPS TU (boolean/blend/warp/etc.)
    src/Canvas_draw.cpp   # s161 — Canvas split, DRAW TU (all draw_*, on_draw)
    src/TextCursor.cpp    # s301 m1b — text editing primitive (model + caret
                          # geometry + render). Used by Canvas during text
                          # edit mode; not called from anywhere in 1b — the
                          # class is the foundation that 1c will hook into
                          # the keyhandler + glyph renderer.
    src/Hyphenator.cpp    # s357 m2 — libhyphen pump (auto-hyphenation
                          # candidate provider). Gated by CURVZ_HAVE_HYPHEN;
                          # returns empty (-> plain wrapping) when the lib or a
                          # dictionary is absent.
    src/SelectionContext.cpp  # s158 m1 — capability classifier (Info+Actions)
    src/DocumentGallery.cpp
    src/PropertiesPanel.cpp
    src/CurvzColorPicker.cpp
    src/ColorPickerRecents.cpp
    src/ColorPickerPopover.cpp
    src/PaintEditor.cpp
    src/StyleEditorDialog.cpp
    src/TextStyleEditorDialog.cpp  # s342 — text-style field editor
    # s183 m2 — Theme editor dialog. Peer to StyleEditorDialog,
    # opened from the Themes panel's row Edit (✎) button. Self-
    # deletes via signal_close_request → signal_idle.
    src/ThemeEditDialog.cpp
    # s210 m1 — Image-info read-only properties dialog. Lifted out of
    # Canvas.cpp's right-click handler into its own class, mirroring
    # the s200/s201 hide-on-close singleton architecture. Was the last
    # raw new-Gtk::Window self-deleting dialog in Canvas.cpp; the
    # Close button was the last raw Gtk::Button in that file.
    src/ImageInfoDialog.cpp
    # s360 — Import-failure dialog. Same hide-on-close singleton pattern
    # as ImageInfoDialog; presents the ImportFailure payload Canvas emits
    # when an interactive SVG import fails (unreadable/unparseable file,
    # or a file with no drawable objects) instead of a silent return.
    src/ImportFailureDialog.cpp
    # s210 m2 — Rotate-from-point dialog (R-held + right-click flow).
    # Lifted out of Canvas_input.cpp; same hide-on-close singleton
    # pattern as ImageInfoDialog. Apply routes through Canvas::
    # apply_rotate_from_point (extracted public method) via a
    # CommittedFn closure threaded through MainWindow.
    src/RotateFromPointDialog.cpp
    # s203 m1 — View Clipboard mini float. Edit ▸ View Clipboard…
    # opens a small chromeless window showing the current system
    # clipboard contents so the user can select a piece and Ctrl+C
    # it. Motivated by the Measure tool's structured-block copy.
    src/ClipboardViewWindow.cpp
    # s313 m1 — DepotWindow. Per-Mgr overflow-depot host as a custom
    # Gtk::Window subclass. Replaces the s311/s312 Gtk::Popover host;
    # Window resize is native (no popover autohide-on-content-resize
    # pathology), letting drag-to-resize work cleanly. WindowHandle
    # wraps the top_row for WM-native drag-to-move.
    src/DepotWindow.cpp
    src/PreviewPanel.cpp
    src/ContextBar.cpp
    src/StyleBar.cpp  # s329 — floating text formatting bar
    src/DocTabBar.cpp
    src/LibraryPanel.cpp
    src/LayersPanel.cpp
    src/SwatchesPanel.cpp
    src/StylesPanel.cpp
    # s147 m3: Themes Content panel — replaces ThemesDialog. Library +
    # apply-to-targets-with-confirmation in the right pane Content group.
    src/ThemesPanel.cpp
    src/TemplateLibrary.cpp
    src/SeedTemplates.cpp
    src/Toolbar.cpp
    src/StatusBar.cpp

    # Rulers
    src/Ruler.cpp

    # Document model
    src/CurvzDocument.cpp
    src/CurvzProject.cpp
    src/GlyphObject.cpp
    src/Layer.cpp

    # Bezier math layer (pure C++, no GTK/Cairo dependency)
    src/math/Vec2.cpp
    src/math/CubicSegment.cpp
    src/math/BezierPath.cpp
    src/math/BooleanOps.cpp
    src/math/BooleanOpsClipper.cpp
    # s139 m1: Clipper2 output reconstruction post-pass. Header published,
    # keeper-set computation implemented. s139 m2: cleanup_loop body
    # implemented; wired into Canvas::boolean_op behind the
    # AppPreferences::boolean_cleanup_enabled toggle (default off).
    # See docs/clipper-reconstruction-integration.md.
    src/math/BooleanOpsRefit.cpp
    src/math/CornerTreatment.cpp
    src/math/HitTest.cpp
    src/math/PathOffset.cpp
    # s299 m1+m2 — offset-cleanup pumps: normalize false-Corner types, then
    # delete redundant curve nodes. Pre-step honest-types + Huffman-style
    # uniformity strip. See include/math/PathNormalize.hpp and PathReduce.hpp.
    src/math/PathNormalize.cpp
    src/math/PathReduce.cpp
    # s322 — form-fit text reflow geometry (erode_outline margin generator;
    # baseline ribbon + Clipper2 intersect land here next). Pure math layer,
    # no GTK/Pango. See include/math/TextFlowGeometry.hpp.
    src/math/TextFlowGeometry.cpp
    # s300 m3 — shape-driven minimal-node refit (Douglas-Peucker for cubics).
    # Source-agnostic, type-agnostic cleanup pass. Called by expand_stroke_op
    # to strip Clipper2's dense polyline noise from stroke bands.
    src/math/PathSimplify.cpp

    # Color system. See ARCHITECTURE.md "Color System".
    # Phase 1: atoms + interop with existing FillStyle. No renderers migrate
    # yet; old UI continues to use FillStyle throughout.
    #
    # Color.cpp is pure C++ (no GTK/Cairo). FillStyleInterop.cpp pulls
    # SceneNode.hpp (for FillStyle), which transitively pulls glib for the
    # UUID generator — same dependency tier as the math layer.
    # Paint.cpp (Phase 5 M1) holds resolve_paint — the single entry point
    # for turning any Paint variant into a concrete Color. Depends on
    # SwatchLibrary for SwatchRef resolution.
    src/color/Color.cpp
    src/color/Paint.cpp
    src/color/FillStyleInterop.cpp
    src/color/SwatchLibrary.cpp
    # GplFormat (S101 m1) — GIMP palette parser/writer. Pure format seam,
    # no UI, no SwatchLibrary coupling. Imports/exports translate between
    # GplPalette records and Curvz Palette + Swatch types at the m3 layer.
    src/color/GplFormat.cpp
    # PaletteIO (S101 m3) — bridges GplFormat with SwatchLibrary. Reads
    # bundled palettes from gresource (/com/curvz/app/palettes/*.gpl),
    # translates GplPalette ↔ SwatchLibrary's Palette + Swatch records.
    # Only this layer depends on both the format module and the library
    # — UI calls PaletteIO, never GplFormat directly.
    src/color/PaletteIO.cpp
    # ColorRegion (S83 m4h v2) — pure helper, hex/rgb → human-readable
    # region name ("Vivid Red", "Dark Blue", "Brown", "Beige", "Grey").
    # First consumer is the inspector's swatch-binding annotation
    # fallback when swatch.header.name is empty. Future consumers:
    # auto-name-at-birth invariant on SwatchLibrary::add_swatch and
    # StyleLibrary::add_style; default-swatch authoring (M6 polish).
    src/color/ColorRegion.cpp

    # Style system. See ARCHITECTURE.md "Style System".
    # S74 Phase 1 m1: data model + two-list (app + user) registry +
    # mutate-appearance funnel. App styles are a hardcoded 3-stub list
    # at StyleLibrary construction; no JSON, no UI yet, no SceneNode
    # bound_style field yet (m3). The funnel takes bound_style by
    # explicit reference until m3 promotes it to a SceneNode field.
    src/style/StyleLibrary.cpp
    src/style/StyleInterop.cpp
    # S102 m1: import/export bridge for user-tier style packs as JSON.
    # Mirrors color/PaletteIO's role for palette interchange.
    src/style/StyleIO.cpp

    # s340 m1: named paragraph-text-style library -- a sibling of the graphic
    # StyleLibrary (design text_formatting_design.md sec.6), with single-parent
    # inheritance + a resolve pump. Pure addition this milestone: data model +
    # library + resolve, no CurvzProject/fitter/UI consumer yet. Header-only
    # types in include/style/TextStyle.hpp.
    src/style/TextStyleLibrary.cpp

    # s340 — node<->text-style bridge (sibling of StyleInterop). The fitter's
    # per-paragraph baseline seam (Option A: resolve under local spans, no
    # stamping). Pure addition this milestone; no fitter call site yet.
    src/style/TextStyleInterop.cpp

    # S103 m1: theme system — named bundles of doc-level "non-physical"
    # settings (units, background, guides, grid, margins, snap). Sibling
    # of the style system; mirrors its two-list architecture. v1 has no
    # built-in app themes, only user themes (thm_<uuid>). Persisted
    # inline in project.json; m2 will add JSON pack import/export.
    src/theme/ThemeLibrary.cpp
    # S103 m2: import/export bridge for user-tier theme packs as JSON.
    # Mirrors style/StyleIO's role for style interchange.
    src/theme/ThemeIO.cpp

    # SVG serialisation
    src/SvgWriter.cpp
    src/GlyphOutline.cpp    # s350 m1 — shared glyph-to-outline unit (Canvas + SvgWriter)
    src/SvgParser.cpp
    # s290 m1a — peer-class copy of SvgParser. m1b.1 added on_path
    # fan-out; m1b.2 added on_compound/group bracketing; m1b.3 added
    # on_layer bracketing and on_doc_metadata. m1 close: event stream
    # is complete for the existing parser semantics.
    src/AnimatingSvgParser.cpp
    src/SvgOptimiser.cpp

    # Tools
    src/tools/SelectionTool.cpp
    src/tools/NodeTool.cpp
    src/tools/PenTool.cpp
    src/tools/RectTool.cpp
    src/tools/EllipseTool.cpp
    src/tools/LineTool.cpp
    src/tools/TextTool.cpp
    src/tools/EyedropperTool.cpp

    # Export
    # s179 m1: unified Export dialog (File ▸ Export…). Tabbed parent
    # for Documents + Icon Theme. Replaced the s103-era ExportDialog
    # (icon theme) and S104-era ExportDocsDialog (per-doc) — the
    # migration completed via additive-prove-retire-consolidate.
    src/ExportDialog.cpp
    src/PngExporter.cpp
    src/IcoExporter.cpp
    src/GResourceExporter.cpp
    src/RefptExporter.cpp  # s176 m1: refpt-coordinates sidecar export

    # System icon scanner
    src/SystemIconScanner.cpp

    # Undo/redo
    src/CommandHistory.cpp

    # Logging
    src/CurvzLog.cpp

    # Utilities — small, composable static pump methods in curvz::utils.
    # SVG-id codec lives here (S96); future utilities accumulate alongside.
    src/curvz_utils.cpp

    # s186 m2 / s187 m1 / s219 m1: script-driven substrate. Originally
    # the listener and Scripter window were CURVZ_DIAGNOSTIC-gated; s219
    # m1 collapsed the gate into a user preference, so every scripting
    # TU now compiles unconditionally. Whether the Scripter opens at
    # runtime is decided by AppPreferences::scripter_enabled.
    # See ARC.md "The Script-Driven Curvz programme" for the design.
    src/scripting/ScriptableRegistry.cpp
    src/scripting/WidgetNameResolver.cpp
    src/scripting/ScriptListener.cpp
    src/scripting/ScripterWindow.cpp
    # s244 m1 — path containment utility for sensitive scripted verbs.
    # Free functions in curvz::scripting; init_roots() runs once at
    # Application::on_startup, path_is_safe() is called by every
    # headless-verb singleton (m5b) before accepting a path argument.
    # See CANON.md "Path containment for sensitive verbs."
    src/scripting/path_is_safe.cpp
    # First concrete PanelScriptable subclass — wraps StylesPanel under
    # abbrev "pnl_styles".
    src/scripting/StylesPanelScriptable.cpp
    # Row-bound model Scriptables. Wrap the project's layer / guide /
    # swatch / style / theme / objects collections under abbrevs
    # "layers" / "guides" / "swatches" / "styles" / "themes" /
    # "objects" with transient per-instance proxies (`layer.<iid>`,
    # `guides.<iid>`, `swatches.<id>`, `styles.<id>`, `themes.<id>`,
    # `objects.<iid>`) routed through the Scriptable::can_resolve /
    # proxy_for hooks. The swatches one (s221 m1) is the first
    # library-collection Scriptable, styles (s222 m1) is the second,
    # themes (s223 m1) is the third; the first two wrap SceneNode
    # collections of top-level layer-like slots. The objects one
    # (s230 m1) is the largest, wrapping every "real scene content"
    # SceneNode (Path / Group / Compound / ClipGroup / Blend / Warp /
    # Text / Image / Ref / Measurement) via a recursive tree walk.
    src/scripting/LayersScriptable.cpp
    src/scripting/GuidesScriptable.cpp
    src/scripting/SwatchesScriptable.cpp
    src/scripting/PalettesScriptable.cpp
    src/scripting/StylesScriptable.cpp
    src/scripting/ThemesScriptable.cpp
    src/scripting/ObjectsScriptable.cpp
    # s222 m2 — inspector area Scriptable. Flat verb surface (no proxy
    # routing) that delegates to MainWindow's collapse-all and
    # apply-section-open methods. Sibling of the model Scriptables but
    # a different shape — meta over the window's layout, not over a
    # project sub-system.
    src/scripting/InspectorScriptable.cpp
    # s246 m1 — `proj` Scriptable. First headless-verb singleton from
    # ARC m5b (Tier 4). Same singleton shape as inspector (flat verb
    # surface, no proxy routing, MainWindow-pointer ctor) but wraps
    # the project-level save outcome rather than the inspector area's
    # section orchestration. One verb (`save`) + two queries (`path`,
    # `has_path`) in m1; save_as / load / new / close land in s247+.
    src/scripting/ProjScriptable.cpp
    # s251 m1 — `export` Scriptable. Second headless-verb singleton from
    # ARC m5b (Tier 4 row 1/~4-5 → 2/~4-5). Sibling singleton-host
    # pattern as proj (flat verb surface, no proxy routing, MainWindow-
    # pointer ctor) but wraps the per-format writers rather than the
    # project lifecycle. One verb (`svg <path>`) + two queries
    # (`last_path`, `last_ok`) in m1; png / ico / refpt / gresource
    # land in m2+ as the surface widens. Cardinality is by concern,
    # not by format — one Scriptable, five format-verbs.
    src/scripting/ExportScriptable.cpp
    # s263 m2 — `app` Scriptable. Third headless-verb singleton from
    # ARC m5b (Tier 4 row 2/~4-5 → 3/~4-5). Sibling singleton-host
    # pattern as proj / export (flat verb surface, no proxy routing,
    # MainWindow-pointer ctor) but wraps process-scope identity (build
    # version baked at compile via CURVZ_VERSION, runtime gtkmm version
    # via gtk_get_*_version()) rather than file I/O or canvas state.
    # m2 ships one verb (`version`); m3 adds `gtk_version` as second
    # pure-read verb on the same singleton. Both verbs declare the
    # Scripter | TestRunner mask. No queries — the two read VERBS are
    # the entire read surface in m2 / m3. See AppScriptable.hpp for
    # the verb-surface block and the "why no quit verb yet" rationale.
    src/scripting/AppScriptable.cpp
    # s254 m2 — `curvz::scripting::ActionGroupScriptable` + the
    # `add_scripted_action` helper. First move on Tier 2 action wrappers.
    # One Scriptable per Gio action group (m1 ships `win`); wrap-now
    # actions register as verbs against it via the helper, which
    # replaces the existing three-line SimpleAction::create +
    # signal_activate + add_action pattern. m2 ships the plumbing plus
    # the first five wrap-now actions migrated (undo / redo / select-all
    # / deselect-all / zoom-fit); subsequent milestones sweep the
    # remaining 44 wrap-now win.* actions by menu domain. See
    # tier2_action_audit.md for the full classification.
    src/scripting/Action.cpp

    # s288 m2 — phantom-overlay animation engine. Originally
    # WelcomeAnimator; renamed s291 m2 to SvgPerformer to reflect its
    # scope as an SvgEmitter consumer (subscribes to the parse stream of
    # AnimatingSvgParser, populates a queue of PendingPerformances from
    # on_path callbacks, plays each as anchor-by-anchor beats, commits a
    # real Path SceneNode at end of each performance). See
    # animation/SvgPerformer.hpp.
    src/animation/SvgPerformer.cpp

    src/widgets/ToggleButton.cpp
    src/widgets/Button.cpp
    src/widgets/CheckButton.cpp
    src/widgets/DropDown.cpp
    src/widgets/Entry.cpp
    src/widgets/Scale.cpp
    src/widgets/SpinButton.cpp
    src/widgets/RefPointGrid.cpp    # s290 — extracted 9-point anchor grid
    src/widgets/RefPointPicker.cpp  # s204 m4 — compound bbox-point picker

    # Custom widgets
    src/CurvzSwitch.cpp

    # Unit system
    src/CurvzSpinButton.cpp

    # Unit system
    src/UnitSystem.cpp

    # s177: canonical doc->display coordinate pump (used by
    # PropertiesPanel and RefptExporter so the export coordinates
    # match exactly what the inspector and ruler show).
    src/DocUnits.cpp

    # Print manager
    src/PrintManager.cpp

    # GLib compiled resources (generated at build time into src/)
    "${RESOURCES_C}"
)

# Force the generated resource file to compile as C, not C++
set_source_files_properties("${RESOURCES_C}" PROPERTIES LANGUAGE C)

# ── Executable ────────────────────────────────────────────────────────────────
add_executable(curvz ${SOURCES})

# Ensure resources are generated before any source file is compiled
add_dependencies(curvz curvz_resources_gen)

target_include_directories(curvz PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${GTKMM_INCLUDE_DIRS}
    ${CAIRO_INCLUDE_DIRS}
    ${CAIROMM_INCLUDE_DIRS}
    ${PANGOMM_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
    ${PANGOFT2_INCLUDE_DIRS}
    ${FREETYPE_INCLUDE_DIRS}
    ${FONTCONFIG_INCLUDE_DIRS}
    ${PNG_INCLUDE_DIRS}
    ${GIO_INCLUDE_DIRS}
)

target_link_libraries(curvz PRIVATE
    ${GTKMM_LIBRARIES}
    ${CAIRO_LIBRARIES}
    ${CAIROMM_LIBRARIES}
    ${PANGOMM_LIBRARIES}
    ${PANGOCAIRO_LIBRARIES}
    ${PANGOFT2_LIBRARIES}
    ${FREETYPE_LIBRARIES}
    ${FONTCONFIG_LIBRARIES}
    ${PNG_LIBRARIES}
    ${GIO_LIBRARIES}
    nlohmann_json::nlohmann_json
    spdlog::spdlog
    Clipper2
    ${CURVZ_CMARK_TARGET}
    fmt
)

# libhyphen — conditional. CURVZ_HAVE_HYPHEN gates the automatic-hyphenation
# code path (m2); when libhyphen is absent the path compiles out and manual
# soft hyphens are unaffected.
if(HYPHEN_FOUND)
    target_include_directories(curvz PRIVATE ${HYPHEN_INCLUDE_DIR})
    target_link_libraries(curvz PRIVATE ${HYPHEN_LIBRARY})
    target_compile_definitions(curvz PRIVATE CURVZ_HAVE_HYPHEN)
endif()

target_compile_options(curvz PRIVATE
    ${GTKMM_CFLAGS_OTHER}
    ${CAIRO_CFLAGS_OTHER}
)

# Enable all spdlog levels (DEBUG and above) and source file/line in log output.
#
# s263 m2 — CURVZ_VERSION plumbed from project(curvz VERSION ...) so the
# AppScriptable's `app.version` verb reads it at compile-time. The macro
# expansion lands as a string-literal in AppScriptable.cpp; the version
# string flows CMake → preprocessor → C++ → DSL without any hand-
# maintained mirror, so future bumps to the project() VERSION argument
# automatically propagate into the verb's return value. The Scriptable
# also defines a defensive fallback (#ifndef CURVZ_VERSION → "unknown")
# so sandbox-only compiles still build; smoke 63's equality assertion
# would catch a missed propagation by failing rather than crashing.
target_compile_definitions(curvz PRIVATE
    SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_DEBUG
    CURVZ_VERSION="${PROJECT_VERSION}"
)

# s219 m1 — the CURVZ_DIAGNOSTIC sources block is gone. The previously-
# gated TUs (ScriptListener.cpp, ScripterWindow.cpp, StylesPanelScriptable.cpp,
# LayersScriptable.cpp, GuidesScriptable.cpp) are folded into the main
# SOURCES list above and compile unconditionally. Runtime visibility is
# governed by the AppPreferences::scripter_enabled preference, wired to
# a Developer menu and an Application ▸ Developer inspector toggle.

# ── Install ───────────────────────────────────────────────────────────────────
include(GNUInstallDirs)

# Main binary.
install(TARGETS curvz DESTINATION ${CMAKE_INSTALL_BINDIR})

# Desktop entry — generated at INSTALL time from the .in template (s361), so
# @CURVZ_EXEC@ reflects the prefix actually installed to, including a
# `cmake --install build --prefix ...` override. Exec must be absolute for
# non-system prefixes: graphical sessions usually don't have ~/.local/bin on
# PATH (it's added by .bashrc, which the launcher never reads), so a bare
# `Exec=curvz` silently fails to launch. /usr and /app (Flatpak) keep the
# bare name — /usr/bin is always on PATH and flatpak rewrites Exec anyway.
install(CODE "
    set(_curvz_app_id  \"${CURVZ_APP_ID}\")
    set(_curvz_bindir  \"${CMAKE_INSTALL_BINDIR}\")
    set(_curvz_datadir \"${CMAKE_INSTALL_DATADIR}\")
    set(_curvz_desktop_in \"${CMAKE_SOURCE_DIR}/resources/freedesktop/${CURVZ_APP_ID}.desktop.in\")
")
install(CODE [[
    if(CMAKE_INSTALL_PREFIX STREQUAL "/usr" OR CMAKE_INSTALL_PREFIX STREQUAL "/app")
        set(_curvz_exec "curvz")
    else()
        set(_curvz_exec "${CMAKE_INSTALL_PREFIX}/${_curvz_bindir}/curvz")
        if(_curvz_exec MATCHES " ")
            set(_curvz_exec "\"${_curvz_exec}\"")   # desktop-entry spec quoting
        endif()
    endif()
    file(READ "${_curvz_desktop_in}" _curvz_desktop)
    string(REPLACE "@CURVZ_APP_ID@" "${_curvz_app_id}" _curvz_desktop "${_curvz_desktop}")
    string(REPLACE "@CURVZ_EXEC@"   "${_curvz_exec}"   _curvz_desktop "${_curvz_desktop}")
    set(_curvz_desktop_out
        "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${_curvz_datadir}/applications/${_curvz_app_id}.desktop")
    message(STATUS "Installing: ${_curvz_desktop_out} (Exec=${_curvz_exec})")
    file(WRITE "${_curvz_desktop_out}" "${_curvz_desktop}")
]])

# AppStream metainfo — required for Flathub submission, surfaced by
# software centres (GNOME Software, KDE Discover) for description and
# screenshots.
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/freedesktop/${CURVZ_APP_ID}.metainfo.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo
)

# MIME type — registers .curvz files so file managers double-click into
# Curvz and show the correct icon. Filename must match the namespace
# convention (no app-id prefix is required, but keeping it is harmless and
# avoids collisions).
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/freedesktop/${CURVZ_APP_ID}.mime.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages
)

# Application icon — the dock looks here for an SVG matching the app ID.
# Source is curvz-app-icon.svg (full-colour launcher icon, distinct from the
# in-app symbolic). Renamed at install time so the basename matches
# CURVZ_APP_ID exactly. Without this, GNOME's dash falls back to a generic
# placeholder icon.
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/branding/curvz-app-icon.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
    RENAME ${CURVZ_APP_ID}.svg
)

# ── Bundled scripts (s267 m2) ─────────────────────────────────────────────────
# Ship the regression-suite scripts alongside the binary so a packaged
# install carries scripts the Scripter can run out of the box. Lands at
# ${prefix}/share/curvz/scripts/; the Scripter reads from
# /usr/share/curvz/scripts (hardcoded in MainWindow.cpp::scripts_system_dir
# to match TemplateLibrary's system_dir convention). Flatpak builds install
# into /app/share/curvz/scripts/ via the same mechanism — the runtime
# resolution is handled by the same bind-mount convention as templates.
#
# DIRECTORY (not FILES) preserves the source subfolder structure: a
# regression/ subdir on disk becomes a regression/ subdir in the install
# tree, which the Scripter's per-subfolder expanders then surface as a
# distinct group under the System section. FILES_MATCHING with *.curvzs
# keeps any README.md or scratch files out of the install bundle.
#
# Pre-m3 the source tree may contain only an empty regression/ folder
# with a README.md; the install rule is still correct (no .curvzs files
# to match means nothing lands, which is the same outcome as no rule at
# all from the Scripter's perspective).
install(
    DIRECTORY ${CMAKE_SOURCE_DIR}/resources/scripts/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/curvz/scripts
    FILES_MATCHING PATTERN "*.curvzs"
)

# ── Bundled welcome SVG (s294 m5a) ────────────────────────────────────────────
# scott-bug.svg also lives in the gresource bundle under help/img/, but the
# welcome-autoplay resolver (curvz::utils::resolve_welcome_svg_path) needs a
# loose-file path it can hand to parse_svg_file — that parser doesn't know
# about gresource URIs and threading a gresource-aware loader through the
# SVG layer is real architecture work, deferred to post-Flathub.
#
# Install location mirrors the user's ~/.config/curvz/welcome/ shape one
# level up the tree: ${prefix}/share/curvz/welcome/scott-bug.svg. The
# resolver probes /app, /usr/local, and /usr in that order (Flatpak,
# local, distro) since the install prefix isn't known at runtime.
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/help/img/scott-bug.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/curvz/welcome
)

# ── Post-install hooks ────────────────────────────────────────────────────────
# When installing into a real prefix (not staging for a package), refresh the
# desktop, MIME, and icon caches so changes take effect immediately. Distro
# package managers (rpm, dpkg, flatpak-builder) handle this themselves, so we
# skip when DESTDIR is set or when CMAKE_INSTALL_PREFIX points outside /usr.
#
# s361: the DESTDIR test moved inside install(CODE) so it runs at INSTALL
# time. It was previously evaluated at configure time, where DESTDIR is
# almost never set — so a staged `DESTDIR=... cmake --install` still ran
# the hooks against the host's caches.
install(CODE "
    if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
    message(STATUS \"Updating desktop database, MIME database, and icon cache...\")
    execute_process(COMMAND update-desktop-database -q
        \${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications
        ERROR_QUIET RESULT_VARIABLE _r)
    execute_process(COMMAND update-mime-database -n
        \${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/mime
        ERROR_QUIET RESULT_VARIABLE _r)
    execute_process(COMMAND gtk-update-icon-cache -qtf
        \${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor
        ERROR_QUIET RESULT_VARIABLE _r)
    endif()
")

# ── Uninstall (s361) ──────────────────────────────────────────────────────────
# The removal logic lives in cmake/CurvzUninstall.cmake, a standalone
# `cmake -P` script that needs no build directory (build.sh wipes build/, and
# install_manifest.txt with it). Keep its file list in sync with the install()
# rules above. uninstall.sh at the source root calls it directly.
#
# build/cmake_uninstall.cmake is a thin shim that bakes in the configured
# prefix and dirs, so these keep working:
#   cmake -P build/cmake_uninstall.cmake
#   cmake --build build --target uninstall
# For a system prefix, override and use sudo:
#   sudo cmake -DPREFIX=/usr/local -P build/cmake_uninstall.cmake
file(WRITE "${CMAKE_BINARY_DIR}/cmake_uninstall.cmake"
"if(NOT DEFINED PREFIX)
    set(PREFIX \"${CMAKE_INSTALL_PREFIX}\")
endif()
set(APP_ID  \"${CURVZ_APP_ID}\")
set(BINDIR  \"${CMAKE_INSTALL_BINDIR}\")
set(DATADIR \"${CMAKE_INSTALL_DATADIR}\")
include(\"${CMAKE_SOURCE_DIR}/cmake/CurvzUninstall.cmake\")
")

add_custom_target(uninstall
    COMMAND ${CMAKE_COMMAND} -P "${CMAKE_BINARY_DIR}/cmake_uninstall.cmake"
    COMMENT "Uninstalling Curvz"
    VERBATIM
)
