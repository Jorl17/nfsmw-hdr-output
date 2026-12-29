/* Pictures in memory, and saving them as files: .bmp to look at, .pfm with the exact values. */
#ifndef IMAGE_FILE_H
#define IMAGE_FILE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace image_file {

struct Image {
    unsigned width = 0, height = 0;
    std::vector<float> rgba; // rows from top to bottom

    float *at(unsigned x, unsigned y) { return &rgba[(y * width + x) * 4]; }
    const float *at(unsigned x, unsigned y) const { return &rgba[(y * width + x) * 4]; }
};

inline Image make(unsigned width, unsigned height) {
    Image image;
    image.width = width, image.height = height;
    image.rgba.resize((size_t)width * height * 4);
    return image;
}

/* The part from (left, top) with this size, or as much of it as the picture has. */
inline Image crop(const Image &from, unsigned left, unsigned top, unsigned width, unsigned height) {
    left = std::min(left, from.width), top = std::min(top, from.height);
    Image to = make(std::min(width, from.width - left), std::min(height, from.height - top));
    for (unsigned y = 0; y < to.height; y++)
        if (to.width) std::memcpy(to.at(0, y), from.at(left, top + y), to.width * 4 * sizeof(float));
    return to;
}

/* Every `step`th pixel in both directions. */
inline Image reduce(const Image &from, unsigned step) {
    Image to = make(from.width / step, from.height / step);
    for (unsigned y = 0; y < to.height; y++)
        for (unsigned x = 0; x < to.width; x++) std::memcpy(to.at(x, y), from.at(x * step, y * step), 4 * sizeof(float));
    return to;
}

/* 32-bit float colours, which image programs can open. */
inline bool write_pfm(const char *path, const Image &image) {
    FILE *f = std::fopen(path, "wb");
    if (!f) return false;
    std::fprintf(f, "PF\n%u %u\n-1.0\n", image.width, image.height);
    for (unsigned y = image.height; y-- > 0;)
        for (unsigned x = 0; x < image.width; x++) std::fwrite(image.at(x, y), sizeof(float), 3, f);
    return std::fclose(f) == 0;
}

/* 8 bits per colour. `white` is the value that becomes white, and everything above it is cut. Set `linear` for linear
 * light, such as the HDR output, and not for values in the display encoding. */
inline bool write_bmp(const char *path, const Image &image, float white, bool linear) {
    FILE *f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t row = (image.width * 3 + 3) & ~3u, size = row * image.height;
    const uint32_t header[13] = {54 + size, 0, 54, 40, image.width, image.height, 1 | 24 << 16, 0, size, 2835, 2835, 0, 0};
    std::fwrite("BM", 1, 2, f);
    std::fwrite(header, sizeof header, 1, f);
    std::vector<unsigned char> line(row);
    for (unsigned y = image.height; y-- > 0;) {
        for (unsigned x = 0; x < image.width; x++)
            for (int c = 0; c < 3; c++) {
                float v = std::clamp(image.at(x, y)[c] / white, 0.0f, 1.0f);
                if (linear) v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
                line[x * 3 + 2 - c] = (unsigned char)(v * 255 + 0.5f);
            }
        std::fwrite(line.data(), 1, row, f);
    }
    return std::fclose(f) == 0;
}

} // namespace image_file
#endif
