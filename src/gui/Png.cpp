// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Png.h"
#include <fstream>
#include <miniz.h>
#include <stdexcept>
namespace cw::gui {
void writePng(const Surface &surface, const std::filesystem::path &path) {
    std::vector<unsigned char> rgb(std::size_t(surface.width) * surface.height * 3);
    for(std::size_t i = 0; i < surface.pixels.size(); ++i) {
        const auto p = surface.pixels[i];
        rgb[i * 3] = static_cast<unsigned char>(p >> 16);
        rgb[i * 3 + 1] = static_cast<unsigned char>(p >> 8);
        rgb[i * 3 + 2] = static_cast<unsigned char>(p);
    }
    std::size_t size = 0;
    void *png = tdefl_write_image_to_png_file_in_memory(rgb.data(), surface.width, surface.height, 3, &size);
    if(!png)throw std::runtime_error("PNG encoding failed");
    std::ofstream file(path, std::ios::binary);
    file.write(static_cast<const char *>(png), std::streamsize(size));
    mz_free(png);
    if(!file)throw std::runtime_error("Cannot write PNG: " + path.string());
}
}
