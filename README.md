# HDR Output for Need for Speed Most Wanted (2005)

Real HDR for the PC version of Need for Speed Most Wanted. Headlights, tail lights, reflections and the glow of the sun become brighter than white on an HDR screen, with the light that is calculated in the game. Text, menus and everything up to white keep their normal brightness.

It is not a filter over the finished picture: the whole frame is drawn in 16-bit colour, so the light above white is still there when it reaches your screen.

## What you need

- Need for Speed Most Wanted, `speed.exe` version **1.3**. In another version we do not change the memory of the game, and real HDR does not work.
- [Fusion Fix](https://fusionfix.io/games/nfsmw) for Most Wanted, which also loads the add-on. Set its Display Mode to Borderless Fullscreen. In exclusive fullscreen nothing happens, and you find a line about it in the log.
- Windows 10 or 11 with HDR turned on for the display.
- NVIDIA RTX HDR and Windows Auto HDR turned off for the game, because this add-on shows HDR itself.

## Install

1. Build the add-on, see "Build and tests". There are no ready builds here yet.
2. Close the game. Copy `AppRecipes.HdrOutput.NFSMW.asi` and `AppRecipes.HdrOutput.NFSMW.ini` into the `scripts` folder of the game, next to the files of [Fusion Fix](https://fusionfix.io/games/nfsmw).
3. Turn on HDR for the display in Windows and start the game.
4. Press F9 to switch between real HDR, stretched HDR and off, and compare.

To remove it, delete the two files. When something does not work, `scripts\AppRecipes.HdrOutput.NFSMW.log` contains the reason, and you see the game as before.

I install my own setup with [App Recipes](https://github.com/Jorl17/app-recipes), my personal tool that puts a whole modded game together from a recipe. You do not need it for this add-on.

## Settings

The settings are in the game under Options > Plugins > HDR Output, and in the `.ini` file with an explanation of each one. The defaults are the settings that I play with.

| Key | Setting | Default |
|---|---|---|
| F9 | real HDR, stretched HDR or off | real |
| F8 | highlights have the colour of the light in the game, so tail lights stay red | on |
| F7 | how much of the stretched boost is mixed into real HDR | 50 % |
| F10 | saturation. Yellows and browns stay as they are | 30 % |
| F11 | deeper shadows | off |
| F5 | sidewalks and walls in the sun get less of the boost | on, 50 % |

**Set the peak brightness to that of your screen.** "Peak Brightness" is how bright the brightest highlights get. The default is 1000 nits. If your screen can show less, bright highlights lose detail until you set the value of your screen. "Display" uses the value that the screen reports to Windows, but some screens report a wrong one. The brightness of white follows the setting for SDR content in Windows.

"Real HDR Rendering" applies after a restart of the game.

The rear-view mirror is as sharp as the rest of the picture. In the original game it is an image of only 256x256 pixels without anti-aliasing. Two settings for it are only in the `.ini` file, and apply after a restart of the game:

- `MirrorResolution` is the size of its image. 0 matches the mirror on your screen, and 256 is the original.
- `MirrorDetail = 1` shows the same scenery in the mirror as in the main view. The original game leaves out most objects there. This is an experiment, and it needs more of the processor and the graphics card.

## How it works

Direct3D 9 cannot show HDR on Windows. We copy each finished frame into a texture that is shared with Direct3D 11, and show it there in a 16-bit float swap chain on the window of the game.

Most Wanted calculates light brighter than white, but it draws into images with 8 bits per colour, so everything above white is lost. Right after the game has set up the graphics card, we put a 16-bit float image (A16B16G16R16F) of the same size in the place of the one that it draws into. The world, the effects and the text are then all drawn in 16-bit. When the graphics card cannot do this with the anti-aliasing that is set in the game, the picture stays in 8-bit, and the log says why.

Four things need extra care:

- **Rain.** The spray behind cars on wet roads would be almost twice as bright as white. `rain_spray.h` draws it with a limited copy of the shader of the game. The mist has the same image as tyre smoke, so in the rain tyre smoke is limited too.
- **Surfaces in the sun.** The colour filter of the game shows sidewalks as nearly white, so they would get much of the boost. `sunlit_surface` in the shader finds them.
- **Text and menus.** They are drawn over the world. We copy the picture right before that, and pixels that changed afterwards keep the new colour.
- **The rear-view mirror.** The game draws it without the yellow colour filter and at twice its brightness, so much of it is plain white. We let the game draw the view behind the car in 16-bit, run the colour filter of the game on it, and draw the result in the place of the original. Its light also goes into our copy of the world, so it gets highlights like everything else. See `mirror_picture.h`.

| Address in `speed.exe` 1.3 | What it is |
|---|---|
| `0x006BD7C0` | the setup of the graphics card, which reads the image to draw into. We take over its call of the next function |
| `0x006C2E60` | creates the images for the effects |
| `0x00982A28` | the image that the game draws into. We replace it |
| `0x00982A7C` | the image of the rear-view mirror. We only read it |
| `0x00982A80`, `0x00982A84` | what the game draws the view of the mirror into, and its depth buffer. We replace both |
| `0x006BCFA0` | creates the mirror. We take over its call at `0x006BD810` |
| `0x004FAE40` | chooses the scenery of each view. With `MirrorDetail` we take over its call at `0x006BFE5E` |
| `0x00982C80`, `0x0093DEB8` | the effect of the current draw, and that of the colour filter. We only read them, to find the filter |
| `0x00982BDC` | the Direct3D 9 device of the game |
| `0x008F9008`, `0x008F900C` | the size of the rear-view mirror's image. We change both before the game creates it |
| `0x008F9AE8` | the format of the scene. We only read it, to recognise version 1.3 |

For changes to the settings pages: an options screen of the game has ten rows, so each page must stay below ten settings. No row may depend on another row of the same page with `enabledIf`, because [Fusion Fix](https://fusionfix.io/games/nfsmw) builds the page again each time.

## Build and tests

`sh build.sh`, with the `bin` folder of [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (i686) in `PATH`. It builds the add-on and four tests. None of them starts the game.

- `test_label_text.exe` checks that no on-screen label is cut off.
- `test_mirror.exe <folder of the game>` checks that the rear-view mirror looks like the rest of the world, with the colour filter of your installed game.
- `test_text_start.exe` checks how the start of text and menus is found.
- `test_rain_spray.exe <folder of the game>` checks the rain with the shaders and images of your installed game.

`asi_settings.h` comes from [FusionFixUtils](https://github.com/ThirteenAG/FusionFixUtils) by ThirteenAG.

The add-on started as a copy of [HDR Output for GTA San Andreas](https://github.com/Jorl17/gtasa-hdr-output).

## Licence

GNU General Public License, version 3, see [LICENSE](LICENSE). Need for Speed Most Wanted belongs to Electronic Arts. This project has no connection to them.
