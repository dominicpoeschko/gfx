#pragma once

#include "../Canvas.hpp"
#include "../Color.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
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

    std::FILE* f = std::fopen(path.c_str(), "wb");
    if(f == nullptr) { return false; }

    auto const rowBytes = static_cast<std::size_t>(((w * 3) + 3) & ~3);
    auto const dataSize = static_cast<std::uint32_t>(rowBytes * static_cast<std::size_t>(h));

    std::array<unsigned char, 54> hdr{};
    auto const                    put32 = [&](std::size_t at, std::uint32_t v) {
        for(std::size_t i = 0; i < 4; ++i) {
            hdr[at + i] = static_cast<unsigned char>(v >> (8 * i));
        }
    };
    auto const put16 = [&](std::size_t at, std::uint16_t v) {
        hdr[at]     = static_cast<unsigned char>(v);
        hdr[at + 1] = static_cast<unsigned char>(v >> 8);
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
    std::fwrite(hdr.data(), 1, hdr.size(), f);

    std::vector<unsigned char> row(rowBytes);
    for(int y = h - 1; y >= 0; --y) {
        for(int x = 0; x < w; ++x) {
            auto const c  = pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                                   + static_cast<std::size_t>(x)];
            auto const at = static_cast<std::size_t>(x) * 3;
            row[at]       = c.b8();
            row[at + 1]   = c.g8();
            row[at + 2]   = c.r8();
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    return std::fclose(f) == 0;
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
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if(f == nullptr) { return {}; }

    std::array<unsigned char, 54> hdr{};
    if(std::fread(hdr.data(), 1, hdr.size(), f) != hdr.size() || hdr[0] != 'B' || hdr[1] != 'M'
       || hdr[28] != 24)
    {
        std::fclose(f);
        return {};
    }
    auto const get32 = [&](std::size_t at) {
        std::uint32_t v{};
        for(std::size_t i = 0; i < 4; ++i) {
            v |= static_cast<std::uint32_t>(hdr[at + i]) << (8 * i);
        }
        return v;
    };
    w = static_cast<int>(get32(18));
    h = static_cast<int>(get32(22));
    if(w <= 0 || h <= 0) {
        std::fclose(f);
        return {};
    }

    auto const                 rowBytes = static_cast<std::size_t>(((w * 3) + 3) & ~3);
    std::vector<unsigned char> row(rowBytes);
    std::vector<Rgb565>        out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    std::fseek(f, static_cast<long>(get32(10)), SEEK_SET);
    for(int y = h - 1; y >= 0; --y) {
        if(std::fread(row.data(), 1, row.size(), f) != row.size()) {
            std::fclose(f);
            return {};
        }
        for(int x = 0; x < w; ++x) {
            auto const at = static_cast<std::size_t>(x) * 3;
            out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                + static_cast<std::size_t>(x)]
              = Rgb565::fromRgb888(row[at + 2], row[at + 1], row[at]);
        }
    }
    std::fclose(f);
    return out;
}

}   // namespace gfx::host
