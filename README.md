# Curvz

Professional vector icon editor for Linux, built with GTK4. Designed to produce
clean SVG icons — including `currentColor`-aware symbolic glyphs suitable for
embedding in GTK applications and other contexts where icons should follow the
host theme.

![Curvz workspace](resources/help/img/1-3-workspace-overview.png)

## Status

Curvz is in active development. The core editor is feature-complete and usable
day-to-day for icon work, but the project is still pre-1.0 — expect rough
edges, occasional bugs, and changes in undocumented behaviour. The in-app
manual (Help menu) is the most current source of truth for what's stable.

## Features

- Pen, node, rectangle, ellipse, polygon, spiral, line, and text tools
- Boolean path operations — Union, Subtract, Intersect (Clipper2-backed)
- Compound paths, blends, clip masks, warps
- Multi-document interface with project files (`.curvz`) and templates
- Reusable swatches, styles, and themes
- `currentColor`-aware SVG output for embedding
- Configurable rulers, guides, grids, and snapping (with hotkey-toggled snap)
- Full undo/redo with command coalescing
- Macro recording and playback

## Building from source

### Dependencies

**Fedora:**
```
sudo dnf install gtkmm4.0-devel cairomm1.16-devel pangomm2.48-devel \
                 freetype-devel fontconfig-devel \
                 nlohmann-json-devel spdlog-devel libpng-devel \
                 cmark-devel clipper2-devel \
                 hyphen-devel hyphen-en \
                 cmake clang pkgconf-pkg-config
```

**Ubuntu / Debian:**
```
sudo apt install libgtkmm-4.0-dev libcairomm-1.16-dev libpangomm-2.48-dev \
                 libfreetype-dev libfontconfig1-dev \
                 nlohmann-json3-dev libspdlog-dev libpng-dev \
                 libcmark-dev \
                 libhyphen-dev hyphen-en-us \
                 cmake clang pkg-config
```

The bundled `build.sh` will install Ubuntu dependencies automatically if
`apt-get` is detected; Fedora users should install manually using the line
above.

> **Note on Clipper2 and cmark:** if your distribution doesn't ship a
> recent `clipper2-devel` / `libcmark-dev` package (Ubuntu LTS releases
> typically don't yet have Clipper2), CMake will fall back to fetching
> and building these as part of the Curvz build via `FetchContent`. This
> works without intervention — it just adds a one-time download and a
> few extra minutes to the first clean build. Installing the system
> packages (where available) is faster and lets multiple projects share
> the libraries.

> **Note on libhyphen (optional):** `hyphen-devel` plus a dictionary
> (`hyphen-en` for English) enables *automatic* hyphenation. Unlike
> Clipper2/cmark there is no `FetchContent` fallback — the package ships
> no pkg-config/CMake config, so CMake probes for a system copy and, if
> absent, compiles automatic hyphenation out. The build still succeeds,
> and *manual* soft hyphens (U+00AD) work either way since they need no
> library. CMake prints which path it took. Install the dev package plus
> a dictionary for the language(s) you set; mixed-language documents want
> each dictionary present.

### Build

```
./build.sh
```

This produces `./build/curvz` — runnable directly for development.

### Install

To register Curvz with the desktop environment (launcher entry, MIME type for
`.curvz` files, application icon):

```
./install.sh
```

This builds first if there's no `build/` yet (via `build.sh`; `--rebuild`
forces a clean one), otherwise does a quick incremental build, then installs
per-user into `~/.local` — no sudo. For a system-wide install, build as your
own user first, then `sudo ./install.sh --prefix /usr/local`. The underlying
command is `cmake --install build [--prefix ...]` if you prefer it directly.

After installation, Curvz appears in your application launcher and `.curvz`
files open in Curvz when double-clicked. Make sure `~/.local/bin` is on your
`PATH` to launch `curvz` from a terminal.

### Uninstall

```
./uninstall.sh
```

This removes the binary, desktop entry, metainfo, MIME type, app icon, and the
bundled `share/curvz/scripts` and `share/curvz/welcome`, then refreshes the
desktop, MIME, and icon caches. It needs no build directory. For a system
install use `sudo ./uninstall.sh --prefix /usr/local`. Your settings in
`~/.config/curvz` and the log in `~/.local/share/curvz` are left alone.
(`cmake -P build/cmake_uninstall.cmake` still works too, using the prefix the
build was configured with.)

## Documentation

The primary user documentation lives inside the application — open Curvz, then
**Help → Manual** (or press `F1`). The manual covers the workspace, every tool,
the inspector, color management, themes, macros, and troubleshooting.

## Platform support

Curvz is developed and tested on Fedora aarch64. It is expected to build and
run on any modern Linux distribution with GTK 4.10 or later. Other platforms
have not been tested.

## License

Curvz is licensed under the MIT License. See
[LICENSE](LICENSE) for full terms.

## Contact and support

- **Bug reports and feature requests** —
  [GitHub Issues](https://github.com/curvz/curvz/issues). Public, gives
  the bug a permanent home, and lets others see whether their problem
  has already been raised.
- **General contact** — `curvz.app@proton.me`. For non-bug questions
  or anything you'd rather not file publicly.

## Project status and handover

Curvz is currently maintained by a single developer as a side project. The
codebase is structured for handover — well-commented, conventional CMake +
GTK4 idioms, no exotic dependencies — and the permissive MIT license keeps it open
for any future maintainer or fork. If you'd like to contribute or take on
maintenance, open an issue to start the conversation.
