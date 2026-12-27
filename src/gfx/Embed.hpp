#pragma once

#include "Rle.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

/// Run-length images from `#embed`ded files: artwork a generator wrote, a face a host
/// tool baked (host/bake_assets.cpp), read into the same constexpr RleImage a header
/// full of brace initialisers would have made, without the header. The file layout
/// (tools/rle_pack.py, gfx::host::writeRle): "RLE1", u16 width, u16 height, u32 runs,
/// height + 1 u32 row starts, then the runs, four bytes each, all little-endian.
///
///     namespace bytes { constexpr std::uint8_t Face[] = {
///     #embed "baked/face.rle"
///     }; }
///     inline constexpr auto Face = gfx::rleFromBytes<gfx::rleHeader(bytes::Face)>(bytes::Face);
///
/// The header is read first as a template argument so that the image's type (its run
/// count and height) is known; the unpack is a consteval copy of the bytes into the
/// table, which costs a few milliseconds of compile for a thirty-thousand-run picture.
/// A directive cannot come from a macro, so each file is those four lines; a generator
/// writes them. clang 22 still classes #embed as an extension: the build passes
/// -Wno-c23-extensions (CMakeLists.txt, host/CMakeLists.txt).
namespace gfx {

/// What the file's header says: enough to name the RleImage type.
struct RleFileHeader {
    int         width{};
    int         height{};
    std::size_t runs{};
    bool        valid{};
};

namespace Detail {
    constexpr std::uint32_t le32(std::uint8_t const* b) {
        return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8U)
             | (static_cast<std::uint32_t>(b[2]) << 16U)
             | (static_cast<std::uint32_t>(b[3]) << 24U);
    }

    constexpr std::uint16_t le16(std::uint8_t const* b) {
        return static_cast<std::uint16_t>(static_cast<unsigned>(b[0])
                                          | (static_cast<unsigned>(b[1]) << 8U));
    }

    inline constexpr std::size_t rleFileHeaderBytes = 12;
}   // namespace Detail

template<std::size_t N>
[[nodiscard]] consteval RleFileHeader rleHeader(std::uint8_t const (&b)[N]) {
    if(N < Detail::rleFileHeaderBytes || b[0] != 'R' || b[1] != 'L' || b[2] != 'E' || b[3] != '1') {
        return {};
    }
    RleFileHeader h{Detail::le16(b + 4), Detail::le16(b + 6), Detail::le32(b + 8), false};
    auto const    need
      = Detail::rleFileHeaderBytes + ((static_cast<std::size_t>(h.height) + 1) * 4) + (h.runs * 4);
    h.valid = h.width > 0 && h.height > 0 && N == need;
    return h;
}

/// The image. `H` is `rleHeader(bytes)`; a file that is not what it says is a
/// static_assert here, and the table it makes passes RleView::valid() by construction
/// of the file, which the static_assert also checks.
template<RleFileHeader H,
         std::size_t   N>
[[nodiscard]] consteval RleImage<H.runs,
                                 H.height>
rleFromBytes(std::uint8_t const (&b)[N]) {
    static_assert(H.valid, "not an RLE1 file of the size its header says");
    RleImage<H.runs, H.height> img{H.width, H.height, {}, {}};
    std::size_t                at = Detail::rleFileHeaderBytes;
    for(std::size_t i = 0; i < img.rows.size(); ++i, at += 4) {
        img.rows[i] = Detail::le32(b + at);
    }
    for(std::size_t i = 0; i < img.runs.size(); ++i, at += 4) {
        img.runs[i] = RleRun{b[at], b[at + 1], b[at + 2], b[at + 3]};
    }
    return img;
}

}   // namespace gfx
