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

The spray that cars throw up on wet roads would reach almost twice the brightness of white in 16-bit, so `rain_spray.h`
draws it with a limited copy of the game's particle shader. SprayBrightness sets how bright it is. The mist of the spray
has the same image as tyre smoke, so in the rain tyre smoke is limited too. `test_rain_spray.cpp` tests this with the
shaders and images from the installed game.

Most Wanted's colour filter shows sunlit surfaces such as sidewalks as nearly white, so they get much of the highlight
boost. With SunlitLimit = 1 (F5) they get only SunlitBoost of it. The shader function `sunlit_surface` has the rules for
which pixels count.

With SceneColour = 1 (F8) the highlights take their colour from the world. Text and menus are drawn over the world, so we
copy the picture right before them (`text_start` in mw_hdr.cpp), and the pixels that changed since keep their own colour.
When a frame has no such copy, `over_world` in the shader estimates which pixels are text. White text over a spot that is
already pure white cannot be told apart, so it gets the colour of the world.

`test_text_start.cpp` tests the copy, and `test_label_text.cpp` tests that the on-screen labels are not cut off.

The settings are on two pages. In Most Wanted's options screen there are ten rows, and Fusion Fix scrolls a longer list, so
keep each page below ten settings. Do not make a row depend on another row of its page with enabledIf either, because Fusion
Fix builds the page again each time that row changes.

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

    llvm-windres mw_hdr.rc -O coff -o mw_hdr.res
    i686-w64-mingw32-clang++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -shared -s -static mw_hdr.cpp mw_hdr.res -o AppRecipes.HdrOutput.NFSMW.asi -ld3d9 -ld3d11 -ldxgi
