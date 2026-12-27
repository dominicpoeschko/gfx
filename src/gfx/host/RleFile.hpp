#pragma once

#include "../Rle.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

/// Host-only: a run-length image as the .rle file gfx/Embed.hpp reads with #embed
/// (tools/rle_pack.py writes the same layout from Python). What host/bake_assets.cpp
/// writes for the faces the compiler used to render at every build.
namespace gfx::host {

inline std::vector<std::uint8_t> rleBytes(RleView const& img) {
    std::vector<std::uint8_t> out{'R', 'L', 'E', '1'};
    auto const                put16 = [&](std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    };
    auto const put32 = [&](std::uint32_t v) {
        put16(v & 0xFFFFU);
        put16(v >> 16U);
    };
    put16(static_cast<std::uint32_t>(img.width));
    put16(static_cast<std::uint32_t>(img.height));
    put32(static_cast<std::uint32_t>(img.runs.size()));
    for(auto const r : img.rowStart) { put32(r); }
    for(auto const& r : img.runs) {
        out.push_back(r.count);
        out.push_back(r.alpha);
        out.push_back(r.hi);
        out.push_back(r.lo);
    }
    return out;
}

inline bool writeRle(std::string const& path,
                     RleView const&     img) {
    auto const bytes = rleBytes(img);
    std::FILE* f     = std::fopen(path.c_str(), "wb");
    if(f == nullptr) { return false; }
    auto const n = std::fwrite(bytes.data(), 1, bytes.size(), f);
    return std::fclose(f) == 0 && n == bytes.size();
}

inline std::vector<std::uint8_t> readFile(std::string const& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if(f == nullptr) { return {}; }
    std::vector<std::uint8_t> out;
    std::uint8_t              buf[4096];
    while(true) {
        auto const n = std::fread(buf, 1, sizeof buf, f);
        out.insert(out.end(), buf, buf + n);
        if(n < sizeof buf) { break; }
    }
    std::fclose(f);
    return out;
}

}   // namespace gfx::host
