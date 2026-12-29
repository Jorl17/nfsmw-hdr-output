/* The resolution of the rear-view mirror.
 *
 * The game draws the view behind the car into a texture of 256x256 pixels and stretches it over the mirror, whatever
 * the screen resolution is. It reads the size from two variables each time it creates the texture and its depth buffer,
 * so we change the variables right before that. The size must stay square: the game also calculates the aspect ratio of
 * the view from it. */
#ifndef MIRROR_RESOLUTION_H
#define MIRROR_RESOLUTION_H

#include <algorithm>

namespace mirror_resolution {

const int kOriginal = 256, kSmallest = 64, kLargest = 4096;

/* The size for a screen of this height. `wanted` is the MirrorResolution setting, where 0 stands for the size that the
 * mirror has on the screen: it is 260 units wide in the layout of the HUD, which is 480 units high. */
inline int size_for(int screen_height, int wanted) {
    const int size = wanted > 0 ? wanted : (screen_height * 260 + 240) / 480;
    return std::clamp(size, wanted > 0 ? kSmallest : kOriginal, kLargest);
}

} // namespace mirror_resolution
#endif
