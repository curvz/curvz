# CurvzUninstall.cmake — remove an installed Curvz (s361).
#
# Standalone `cmake -P` script: it needs no build directory, so uninstall
# still works after build.sh has wiped build/. CMake has no built-in
# uninstall, and the usual install_manifest.txt replay dies with build/.
# Instead this lists the exact paths the install() rules in CMakeLists.txt
# produce — keep the two in sync when an install() rule is added or changed.
#
# Inputs (all optional, pass with -D before -P):
#   PREFIX   install prefix              (default: $HOME/.local)
#   APP_ID   freedesktop application ID  (default: io.github.curvz.Curvz)
#   BINDIR   bin dir relative to PREFIX  (default: bin)
#   DATADIR  data dir relative to PREFIX (default: share)
#
# Callers:
#   ./uninstall.sh                         (passes APP_ID from CMakeLists.txt)
#   cmake -P build/cmake_uninstall.cmake   (shim with the configured values)
#   cmake --build build --target uninstall
#   cmake -DPREFIX=/usr/local -P cmake/CurvzUninstall.cmake   (under sudo)

if(NOT DEFINED PREFIX)
    set(PREFIX "$ENV{HOME}/.local")
endif()
if(NOT DEFINED APP_ID)
    set(APP_ID "io.github.curvz.Curvz")
endif()
if(NOT DEFINED BINDIR)
    set(BINDIR "bin")
endif()
if(NOT DEFINED DATADIR)
    set(DATADIR "share")
endif()

if(PREFIX STREQUAL "" OR PREFIX STREQUAL "/")
    message(FATAL_ERROR "Refusing to uninstall from prefix '${PREFIX}'")
endif()

set(_data "${PREFIX}/${DATADIR}")
message(STATUS "Uninstalling Curvz from ${PREFIX}")

foreach(_f
        "${PREFIX}/${BINDIR}/curvz"
        "${_data}/applications/${APP_ID}.desktop"
        "${_data}/metainfo/${APP_ID}.metainfo.xml"
        "${_data}/mime/packages/${APP_ID}.mime.xml"
        "${_data}/icons/hicolor/scalable/apps/${APP_ID}.svg")
    if(EXISTS "${_f}" OR IS_SYMLINK "${_f}")
        message(STATUS "Removing ${_f}")
        file(REMOVE "${_f}")
    else()
        message(STATUS "Not present: ${_f}")
    endif()
endforeach()

# Only the installed subfolders. With the ~/.local prefix, share/curvz is also
# the app's user-data dir (curvz.log etc.), so the folder itself is removed
# only if nothing else is left in it.
foreach(_d scripts welcome)
    if(IS_DIRECTORY "${_data}/curvz/${_d}")
        message(STATUS "Removing ${_data}/curvz/${_d}/")
        file(REMOVE_RECURSE "${_data}/curvz/${_d}")
    endif()
endforeach()
if(IS_DIRECTORY "${_data}/curvz")
    file(GLOB _left "${_data}/curvz/*")
    if(NOT _left)
        file(REMOVE_RECURSE "${_data}/curvz")
    endif()
endif()

message(STATUS "Updating desktop database, MIME database, and icon cache...")
execute_process(COMMAND update-desktop-database -q "${_data}/applications"
    ERROR_QUIET RESULT_VARIABLE _r)
execute_process(COMMAND update-mime-database "${_data}/mime"
    OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE _r)
execute_process(COMMAND gtk-update-icon-cache -qtf "${_data}/icons/hicolor"
    ERROR_QUIET RESULT_VARIABLE _r)
message(STATUS "Curvz uninstalled. Settings (~/.config/curvz) and the log "
               "(~/.local/share/curvz/curvz.log) are left in place.")
