// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

// The CD+G screen: the packs' instructions drawn as the format lays them out,
// checked on synthetic packs (no disc with graphics at hand when written).

#include <catch2/catch_test_macros.hpp>

#include "efm/CdGraphics.h"

#include <array>

namespace {

std::array<uint8_t, 24> pack(int instruction, std::array<uint8_t, 16> data = {}) {
    std::array<uint8_t, 24> p{};
    p[0] = 0x09; // mode 1 item 1
    p[1] = (uint8_t)instruction;
    for (int i = 0; i < 16; i++)
        p[4 + i] = data[i];
    return p;
}

// A colour table pack for colours `first`.. with 4-bit RGB
std::array<uint8_t, 24> colours(int first, const std::array<std::array<int, 3>, 8> &rgb) {
    std::array<uint8_t, 16> d{};
    for (int i = 0; i < 8; i++) {
        const auto [r, g, b] = rgb[i];
        d[2 * i] = (uint8_t)((r << 2) | (g >> 2));
        d[2 * i + 1] = (uint8_t)(((g & 3) << 4) | b);
    }
    return pack(first == 0 ? 30 : 31, d);
}

std::array<uint8_t, 24> tile(int colour0, int colour1, int row, int column, std::array<uint8_t, 12> rows, bool xr = false) {
    std::array<uint8_t, 16> d{};
    d[0] = (uint8_t)colour0;
    d[1] = (uint8_t)colour1;
    d[2] = (uint8_t)row;
    d[3] = (uint8_t)column;
    for (int i = 0; i < 12; i++)
        d[4 + i] = rows[i];
    return pack(xr ? 38 : 6, d);
}

} // namespace

TEST_CASE("Memory and border presets fill the screen and the border ring", "[CdGraphics]") {
    CdGraphics g;
    const auto v0 = g.version();
    REQUIRE(g.applyPack(pack(1, {5, 0}).data()));
    REQUIRE(g.version() == v0 + 1);
    REQUIRE(g.storedIndexAt(0, 0) == 5);
    REQUIRE(g.storedIndexAt(150, 100) == 5);
    REQUIRE(g.borderIndex() == 5);
    REQUIRE(g.applyPack(pack(1, {5, 1}).data())); // the repeat changes nothing
    REQUIRE(g.version() == v0 + 1);
    REQUIRE(g.applyPack(pack(2, {3}).data()));
    REQUIRE(g.storedIndexAt(0, 0) == 3);
    REQUIRE(g.storedIndexAt(299, 215) == 3);
    REQUIRE(g.storedIndexAt(5, 100) == 3);
    REQUIRE(g.storedIndexAt(6, 100) == 5);
    REQUIRE(g.storedIndexAt(100, 11) == 3);
    REQUIRE(g.storedIndexAt(100, 12) == 5);
    REQUIRE(g.packsApplied() == 3);
}

TEST_CASE("Tile blocks draw two colours, XOR blocks combine", "[CdGraphics]") {
    CdGraphics g;
    std::array<uint8_t, 12> rows{};
    rows[0] = 0x20; // leftmost pixel of the first row
    rows[11] = 0x01; // rightmost pixel of the last row
    REQUIRE(g.applyPack(tile(2, 9, 3, 7, rows).data()));
    const int x0 = 7 * 6, y0 = 3 * 12;
    REQUIRE(g.storedIndexAt(x0, y0) == 9);
    REQUIRE(g.storedIndexAt(x0 + 1, y0) == 2);
    REQUIRE(g.storedIndexAt(x0 + 5, y0 + 11) == 9);
    REQUIRE(g.storedIndexAt(x0 + 4, y0 + 11) == 2);
    REQUIRE(g.storedIndexAt(x0 - 1, y0) == 0);
    // XOR with colour1 = 4 on the set pixels: 9 ^ 4 = 13, and colour0 = 0 leaves the rest
    REQUIRE(g.applyPack(tile(0, 4, 3, 7, rows, true).data()));
    REQUIRE(g.storedIndexAt(x0, y0) == 13);
    REQUIRE(g.storedIndexAt(x0 + 1, y0) == 2);
    // Out of range positions are refused
    REQUIRE_FALSE(g.applyPack(tile(0, 1, 18, 0, rows).data()));
    REQUIRE_FALSE(g.applyPack(tile(0, 1, 0, 50, rows).data()));
    REQUIRE(g.packsRefused() == 2);
}

TEST_CASE("Colour tables load 4-bit RGB, transparency is per colour", "[CdGraphics]") {
    CdGraphics g;
    std::array<std::array<int, 3>, 8> low{{{15, 0, 0}, {0, 15, 0}, {0, 0, 15}, {1, 2, 3}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {15, 15, 15}}};
    REQUIRE(g.applyPack(colours(0, low).data()));
    REQUIRE(g.colour(0) == CdGraphics::Rgb{255, 0, 0});
    REQUIRE(g.colour(1) == CdGraphics::Rgb{0, 255, 0});
    REQUIRE(g.colour(2) == CdGraphics::Rgb{0, 0, 255});
    REQUIRE(g.colour(3) == CdGraphics::Rgb{17, 34, 51});
    REQUIRE(g.colour(7) == CdGraphics::Rgb{255, 255, 255});
    std::array<std::array<int, 3>, 8> high{};
    high[7] = {8, 8, 8};
    REQUIRE(g.applyPack(colours(8, high).data()));
    REQUIRE(g.colour(15) == CdGraphics::Rgb{136, 136, 136});
    REQUIRE(g.transparency(3) == 0);
    std::array<uint8_t, 16> clear{};
    clear[3] = 63; // colour 3 clear
    clear[0] = 21; // colour 0 a third of the way
    REQUIRE(g.applyPack(pack(28, clear).data()));
    REQUIRE(g.transparency(3) == 63);
    const auto rgba = g.renderRgba();
    REQUIRE(rgba.size() == 300 * 216 * 4);
    REQUIRE(rgba[0] == 255); // colour 0 is red everywhere
    REQUIRE(rgba[3] == 170); // two thirds opaque
    std::array<uint8_t, 12> rows{};
    rows[0] = 0x3f;
    REQUIRE(g.applyPack(tile(3, 3, 0, 0, rows).data()));
    const auto rgba2 = g.renderRgba();
    REQUIRE(rgba2[3] == 0); // clear now
    REQUIRE(rgba2[0] == 17);
}

TEST_CASE("Scrolling moves the picture by a tile and sets the display offset", "[CdGraphics]") {
    CdGraphics g;
    REQUIRE(g.applyPack(pack(1, {1, 0}).data())); // all colour 1
    std::array<uint8_t, 12> rows{};
    rows.fill(0x3f);
    REQUIRE(g.applyPack(tile(0, 2, 5, 10, rows).data())); // a colour 2 tile at row 5, column 10
    // Scroll preset: the picture moves right a tile (h command 1), filling with colour 7, offsets 3 and 4
    REQUIRE(g.applyPack(pack(20, {7, (uint8_t)(0x10 | 3), 4}).data()));
    REQUIRE(g.storedIndexAt(11 * 6, 5 * 12) == 2);
    REQUIRE(g.storedIndexAt(10 * 6, 5 * 12) == 1);
    REQUIRE(g.storedIndexAt(0, 5 * 12) == 7);
    REQUIRE(g.horizontalOffset() == 3);
    REQUIRE(g.verticalOffset() == 4);
    // The displayed pixel is the stored one shifted by the offset
    REQUIRE(g.indexAt(11 * 6 - 3, 5 * 12 - 4) == 2);
    REQUIRE(g.indexAt(11 * 6 - 4, 5 * 12 - 4) == 1);
    // Scroll copy up a tile (v command 2): the top row wraps to the bottom
    REQUIRE(g.applyPack(tile(0, 3, 0, 0, rows).data()));
    REQUIRE(g.applyPack(pack(24, {0, 0, 0x20}).data()));
    REQUIRE(g.storedIndexAt(0, 17 * 12) == 3);
    REQUIRE(g.storedIndexAt(11 * 6, 4 * 12) == 2);
    REQUIRE(g.horizontalOffset() == 0);
    // Offsets out of range are refused
    REQUIRE_FALSE(g.applyPack(pack(20, {0, 6, 0}).data()));
    REQUIRE_FALSE(g.applyPack(pack(20, {0, 0, 12}).data()));
}

TEST_CASE("Packs of other modes and unknown instructions are refused", "[CdGraphics]") {
    CdGraphics g;
    auto p = pack(1, {1, 0});
    p[0] = 0x20; // mode 4 (CD-TEXT)
    REQUIRE_FALSE(g.applyPack(p.data()));
    REQUIRE_FALSE(g.applyPack(pack(7).data()));
    REQUIRE(g.packsRefused() == 2);
    REQUIRE(g.packsApplied() == 0);
    p = pack(1, {4, 0});
    p[0] = 0x0a; // CD+EG shares the instructions
    REQUIRE(g.applyPack(p.data()));
    REQUIRE(g.storedIndexAt(0, 0) == 4);
}

TEST_CASE("Tiles name a channel, and only the chosen channels are drawn", "[CdGraphics]") {
    CdGraphics g;
    std::array<uint8_t, 12> rows{};
    rows.fill(0x3f);
    auto onChannel = [&](int channel, int row) {
        auto p = tile(0, 5, row, 0, rows);
        p[4] |= (uint8_t)((channel >> 2) << 4); // the channel's upper two bits in colour0's symbol
        p[5] |= (uint8_t)((channel & 3) << 4);  // the lower two in colour1's
        return p;
    };
    REQUIRE(g.applyPack(onChannel(0, 0).data()));
    REQUIRE(g.applyPack(onChannel(1, 1).data()));
    REQUIRE(g.applyPack(onChannel(2, 2).data()));
    REQUIRE(g.applyPack(onChannel(9, 3).data()));
    REQUIRE(g.storedIndexAt(0, 0) == 5);
    REQUIRE(g.storedIndexAt(0, 12) == 5);
    REQUIRE(g.storedIndexAt(0, 36) == 5);
    REQUIRE(g.tilesByChannel()[0] == 1);
    REQUIRE(g.tilesByChannel()[9] == 1);
    // The channels are chosen when the screen is read
    REQUIRE(g.storedIndexAt(0, 12, 1 | (1 << 2)) == 0); // channel 1's tile not shown
    REQUIRE(g.storedIndexAt(0, 0, 1 | (1 << 2)) == 5);
    REQUIRE(g.storedIndexAt(0, 24, 1 | (1 << 2)) == 5);
    REQUIRE(g.channelsSeen() == (1 | 2 | 4 | (1 << 9)));
    // Two channels on the same tile: the later one shows when both are on,
    // the other when it alone is
    REQUIRE(g.applyPack(onChannel(1, 0).data()));
    auto p = onChannel(1, 0);
    p[5] = (uint8_t)((p[5] & 0x30) | 7); // colour1 = 7 on channel 1
    REQUIRE(g.applyPack(p.data()));
    REQUIRE(g.storedIndexAt(0, 0) == 7);
    REQUIRE(g.storedIndexAt(0, 0, 1) == 5);
    REQUIRE(g.storedIndexAt(0, 0, 2) == 7);
    // A preset wipes the tiles for every channel
    REQUIRE(g.applyPack(pack(1, {3, 0}).data()));
    REQUIRE(g.storedIndexAt(0, 0, 2) == 3);
    REQUIRE(g.packsApplied() == 7);
}
