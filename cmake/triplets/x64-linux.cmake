# vcpkg overlay triplet (VCPKG_OVERLAY_TRIPLETS in the presets): vcpkg's own, plus SDL3 options. The vcpkg port disables audio
# (PipeWire, PulseAudio, ALSA), libudev, libdecor and the X11 extensions so as not to depend on the build machine, which left the game silent on
# Linux. All of them are loaded at run time (dlopen): the binary depends on nothing more, only the build needs their headers
# (libpipewire-0.3-dev libpulse-dev libasound2-dev libudev-dev libdecor-0-dev libxcursor-dev libxfixes-dev libxi-dev libxrandr-dev libxss-dev libxext-dev).
# These options come after the port's own (vcpkg_cmake_configure appends VCPKG_CMAKE_CONFIGURE_OPTIONS) and win.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Linux)

if(PORT STREQUAL "sdl3")
  set(VCPKG_CMAKE_CONFIGURE_OPTIONS
      -DSDL_PIPEWIRE=ON -DSDL_PIPEWIRE_SHARED=ON
      -DSDL_PULSEAUDIO=ON -DSDL_PULSEAUDIO_SHARED=ON
      -DSDL_ALSA=ON -DSDL_ALSA_SHARED=ON
      -DSDL_LIBUDEV=ON
      -DSDL_WAYLAND_LIBDECOR=ON -DSDL_WAYLAND_LIBDECOR_SHARED=ON
      -DSDL_X11_XCURSOR=ON -DSDL_X11_XFIXES=ON -DSDL_X11_XINPUT=ON -DSDL_X11_XRANDR=ON -DSDL_X11_XSCRNSAVER=ON -DSDL_X11_XSHAPE=ON -DSDL_X11_XSYNC=ON)
endif()
