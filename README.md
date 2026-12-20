# AppRecipes.HdrOutput.NFSMW.asi

HDR output for Need for Speed Most Wanted (2005), speed.exe 1.3. It is a copy of our GTA San Andreas add-on
(`hdr-output`, `hdr.cpp` at commit ae4ca25), changed for Most Wanted.

Direct3D 9 cannot show HDR on Windows, so we copy the finished frame into a texture shared with Direct3D 11 and show
it in a 16-bit float scRGB swap chain on the game window.

The highlights come from the game itself. Most Wanted draws the world into a full-size "scene" texture, adds the bloom
to it and draws it onto the back buffer. The world and car shaders write values above 1.0, but the scene texture is
8-bit. Before the game creates its post-process targets (0x006C2E60, called from its device setup at 0x006BD7C0), we
check that the device can render, blend and multisample in A16B16G16R16F and set the scene format global (0x008F9AE8)
to that format. At Present we copy the scene (surface pointer at 0x00982960), fit the game's curve from scene to
finished picture as picture = c * scene^p through the midtones and the bright areas below white, and continue it past
white up to the peak. Below white the picture stays as the game, the colour filter and Fusion Fix made it.

Paper white and peak come from Windows unless the ini sets them: the SDR content brightness of the display, and the
peak brightness the display reports.

## Requirements

- Fusion Fix's Display Mode set to Borderless Fullscreen (or a window). In exclusive fullscreen the add-on waits and
  says so in the log.
- HDR turned on in Windows for the display.

## Install

Copy `AppRecipes.HdrOutput.NFSMW.asi` and `AppRecipes.HdrOutput.NFSMW.ini` into the game's `scripts` folder, next to
Fusion Fix. The log is `scripts\AppRecipes.HdrOutput.NFSMW.log`. F9 cycles real HDR, stretched HDR and off.

## Build

With llvm-mingw:

    i686-w64-mingw32-clang++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -shared -s -static mw_hdr.cpp -o AppRecipes.HdrOutput.NFSMW.asi -ld3d9 -ld3d11 -ldxgi
