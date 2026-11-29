# The game's distribution packages (`new-omikron` only; viewers and tools stay in the build folder):
# `cpack --config CPackConfig.cmake` in a release preset's build folder, or scripts/package.sh / scripts\package.ps1.
#   Windows: new-omikron-<version>-windows-x64.zip or -windows-arm64.zip (the .exe with its icon and version info).
#   macOS  : new-omikron-<version>-macos-arm64.dmg (new-omikron.app, ad hoc signed, not notarized, and a link to Applications).
#   Linux  : new-omikron-<version>-linux-x86_64.tar.gz (the binary, its icon, its .desktop).
# Each also contains README.txt (for players), LICENSE.txt (GPL-3.0-or-later) and THIRD_PARTY_LICENSES.txt (libraries linked into the game).

# Licenses of the libraries linked into the game: the `copyright` files vcpkg installs, plus the third-party code in the repository.
set(OMIKRON_THIRD_PARTY ${CMAKE_BINARY_DIR}/THIRD_PARTY_LICENSES.txt)
set(notices "Licenses of the libraries included in new-omikron\n=================================================\n")
foreach(package sdl3 imgui fmt spdlog glm)
  set(file "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/${package}/copyright")
  if(NOT EXISTS "${file}")
    message(FATAL_ERROR "License of ${package} not found: ${file}")
  endif()
  file(READ "${file}" text)
  string(APPEND notices "\n\n---------------------------------------------------------------------------\n${package}\n---------------------------------------------------------------------------\n\n${text}")
endforeach()
# stb_truetype (vector fonts, `game/text_font_vector`), shipped with Dear ImGui: its MIT license is at the end of the header.
file(READ "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include/imstb_truetype.h" stb)
string(FIND "${stb}" "ALTERNATIVE A - MIT License" begin)
string(FIND "${stb}" "ALTERNATIVE B" end)
if(begin EQUAL -1 OR end EQUAL -1)
  message(FATAL_ERROR "License of stb_truetype not found in imstb_truetype.h")
endif()
math(EXPR length "${end} - ${begin}")
string(SUBSTRING "${stb}" ${begin} ${length} stb_license)
string(APPEND notices "\n\n---------------------------------------------------------------------------\nstb_truetype\n---------------------------------------------------------------------------\n\n${stb_license}")
string(APPEND notices "\n\n---------------------------------------------------------------------------\npl_mpeg (third_party/pl_mpeg)\n---------------------------------------------------------------------------\n
PL_MPEG - MPEG1 Video decoder, MP2 Audio decoder, MPEG-PS demuxer
Dominic Szablewski - https://phoboslab.org
SPDX-License-Identifier: MIT

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the \"Software\"), to deal
in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
")
file(WRITE ${OMIKRON_THIRD_PARTY} "${notices}")

install(FILES packaging/README.txt DESTINATION .)
install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
install(FILES ${OMIKRON_THIRD_PARTY} DESTINATION .)

if(APPLE)
  # The .app bundle is assembled at install time: the binary in the build folder stays a plain executable (scripts, tests, screenshots).
  set(bundle new-omikron.app)
  configure_file(packaging/macos/Info.plist.in ${CMAKE_BINARY_DIR}/Info.plist @ONLY)
  install(TARGETS new-omikron RUNTIME DESTINATION ${bundle}/Contents/MacOS)
  install(FILES ${CMAKE_BINARY_DIR}/Info.plist DESTINATION ${bundle}/Contents)
  install(FILES resources/icon/new-omikron.icns DESTINATION ${bundle}/Contents/Resources)
  # Ad hoc signature (no Apple Developer account): required on Apple Silicon, where macOS refuses to launch an unsigned app.
  install(CODE "execute_process(COMMAND codesign --force --sign - \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${bundle}\" RESULT_VARIABLE signed)
                if(NOT signed EQUAL 0)
                  message(FATAL_ERROR \"codesign failed\")
                endif()")
  set(CPACK_GENERATOR DragNDrop)  # with a link to /Applications (added by CPack)
  set(CPACK_DMG_VOLUME_NAME new-omikron)
  set(platform macos-arm64)
elseif(WIN32)
  install(TARGETS new-omikron RUNTIME DESTINATION .)
  set(CPACK_GENERATOR ZIP)
  # MSVC's target, not the host: the ARM64 build is cross-compiled from x64.
  if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
    set(platform windows-arm64)
  else()
    set(platform windows-x64)
  endif()
else()
  install(TARGETS new-omikron RUNTIME DESTINATION .)
  install(FILES packaging/linux/new-omikron.desktop DESTINATION .)
  install(FILES resources/icon/new-omikron-256.png DESTINATION . RENAME new-omikron.png)
  set(CPACK_GENERATOR TGZ)
  set(platform linux-x86_64)
endif()

set(CPACK_PACKAGE_NAME new-omikron)
set(CPACK_PACKAGE_VENDOR new-omikron)
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Modern engine for Omikron: The Nomad Soul (requires the original game)")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_RESOURCE_FILE_LICENSE ${CMAKE_SOURCE_DIR}/LICENSE)
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_BINARY_DIR}/package)
# Strip symbols from the packaged binary (Linux; MSVC puts none in the .exe); not on macOS, where it would break the install-time signature.
if(NOT APPLE)
  set(CPACK_STRIP_FILES TRUE)
endif()
# The file name carries the Git version, known only at build time (cmake/version.cmake): read when cpack runs.
set(OMIKRON_PACKAGE_PLATFORM ${platform})
configure_file(packaging/cpack_project_config.cmake.in ${CMAKE_BINARY_DIR}/CPackProjectConfig.cmake @ONLY)
set(CPACK_PROJECT_CONFIG_FILE ${CMAKE_BINARY_DIR}/CPackProjectConfig.cmake)
include(CPack)
