#pragma once

#include "../Canvas.hpp"
#include "../Color.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <vector>

/// Host-only: writing pixels to disk. Not for the target -- this needs a file system.
namespace gfx::host {

/// Write `w` x `h` pixels, row-major, top row first, as an uncompressed 24 bit BMP.
///
/// BMP because it is the format that needs no library on either end: forty bytes of
/// header, then bytes. Every image viewer opens it and `magick` turns it into anything
/// else. The 5/6/5 channels are expanded to 8 bit by bit replication so that full
/// scale is 255, the same way an RGB565 panel's own front end does it.
inline bool writeBmp(std::string const&      path,
                     int                     w,
                     int                     h,
                     std::span<Rgb565 const> pixels) {
    if(w <= 0 || h <= 0
       || pixels.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h))
    {
        return false;
    }

    std::ofstream f{path, std::ios::binary | std::ios::trunc};
    if(!f) { return false; }

    auto const rowBytes = static_cast<std::size_t>(((w * 3) + 3) & ~3);
    auto const dataSize = static_cast<std::uint32_t>(rowBytes * static_cast<std::size_t>(h));

    std::array<char, 54> hdr{};
    auto const           put32 = [&](std::size_t at, std::uint32_t v) {
        for(std::size_t i = 0; i < 4; ++i) {
            hdr[at + i] = static_cast<char>((v >> (8 * i)) & 0xFFU);
        }
    };
    auto const put16 = [&](std::size_t at, std::uint16_t v) {
        hdr[at]     = static_cast<char>(v & 0xFFU);
        hdr[at + 1] = static_cast<char>((v >> 8U) & 0xFFU);
    };
    hdr[0] = 'B';
    hdr[1] = 'M';
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w));
    put32(22, static_cast<std::uint32_t>(h));   // positive height: bottom row first
    put16(26, 1);
    put16(28, 24);
    put32(34, dataSize);
    put32(38, 2835);   // 72 dpi
    put32(42, 2835);
    f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));

    std::vector<char> row(rowBytes);
    for(int y = h - 1; y >= 0; --y) {
        for(int x = 0; x < w; ++x) {
            auto const c  = pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                                   + static_cast<std::size_t>(x)];
            auto const at = static_cast<std::size_t>(x) * 3;
            row[at]       = static_cast<char>(c.b8());
            row[at + 1]   = static_cast<char>(c.g8());
            row[at + 2]   = static_cast<char>(c.r8());
        }
        f.write(row.data(), static_cast<std::streamsize>(row.size()));
    }
    f.close();
    return !f.fail();
}

/// Write an image view (a canvas's `image()`, a table in memory).
inline bool writeBmp(std::string const& path,
                     ImageView const&   img) {
    return writeBmp(path, img.width, img.height, img.pixels);
}

/// Write a whole canvas.
template<typename Canvas>
    requires requires(Canvas const& c) {
        c.span();
        Canvas::width;
    }
bool writeBmp(std::string const& path,
              Canvas const&      canvas) {
    return writeBmp(path, Canvas::width, Canvas::height, canvas.span());
}

/// Read back a BMP written by writeBmp(): the pixels, top row first, or empty on
/// failure. Only the exact layout writeBmp() produces is understood.
inline std::vector<Rgb565> readBmp(std::string const& path,
                                   int&               w,
                                   int&               h) {
    std::ifstream f{path, std::ios::binary};
    if(!f) { return {}; }

    std::array<char, 54> hdr{};
    if(!f.read(hdr.data(), static_cast<std::streamsize>(hdr.size())) || hdr[0] != 'B'
       || hdr[1] != 'M' || hdr[28] != 24)
    {
        return {};
    }
    auto const get32 = [&](std::size_t at) {
        std::uint32_t v{};
        for(std::size_t i = 0; i < 4; ++i) {
            v |= std::uint32_t{static_cast<unsigned char>(hdr[at + i])} << (8 * i);
        }
        return v;
    };
    w = static_cast<int>(get32(18));
    h = static_cast<int>(get32(22));
    if(w <= 0 || h <= 0) { return {}; }

    auto const          rowBytes = static_cast<std::size_t>(((w * 3) + 3) & ~3);
    std::vector<char>   row(rowBytes);
    std::vector<Rgb565> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    f.seekg(static_cast<std::streamoff>(get32(10)));
    for(int y = h - 1; y >= 0; --y) {
        if(!f.read(row.data(), static_cast<std::streamsize>(row.size()))) { return {}; }
        for(int x = 0; x < w; ++x) {
            auto const at = static_cast<std::size_t>(x) * 3;
            out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                + static_cast<std::size_t>(x)]
              = Rgb565::fromRgb888(static_cast<unsigned char>(row[at + 2]),
                                   static_cast<unsigned char>(row[at + 1]),
                                   static_cast<unsigned char>(row[at]));
        }
    }
    return out;
}

}   // namespace gfx::host
