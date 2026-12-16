// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_CDGRAPHICS_H
#define MUSECPP_CDGRAPHICS_H

#include <array>
#include <cstdint>
#include <vector>

// The CD+G graphics screen (IEC 60908 annex on CD-Graphics, the "TV graphics"
// mode used by karaoke CD+G discs and by the LD-G subtitle track of late
// laserdiscs): 300 x 216 pixels of 4-bit colour indices into a 16-entry
// palette of 4-bit RGB, drawn in 6 x 12 pixel tiles (50 x 18 of them), of
// which the outer tile ring is the border that a player shows only partly.
// The packs' instructions (the second symbol of a graphics pack, mode 1 item
// 1; item 2 is CD+EG, whose shared instructions are applied the same way):
//
//    1  memory preset   fill the whole screen with a colour (sent 16 times
//                       with a repeat count, to survive a misread)
//    2  border preset   fill the border ring
//    6  tile block      12 rows of 6 pixels, two colours, at a tile position
//   38  tile block XOR  the same, exclusive-ored into the pixels there
//   20  scroll preset   shift the screen a tile horizontally or vertically,
//                       filling the uncovered strip with a colour, and set the
//                       fine display offset (0-5 pixels, 0-11 lines)
//   24  scroll copy     the same, the strip wrapping around
//   28  transparency    how far the video shows through each of the 16
//                       colours, 0 opaque to 63 clear (a subtitle disc makes
//                       its background clear and the text's box half so)
//   30  load colours 0-7, 31 load colours 8-15: 4-bit RGB each
//
// A tile block names a channel (0-15) in the upper bits of its two colour
// symbols; a player shows channel 0 and the channels the viewer turns on,
// which is how a disc offers alternative texts (two languages on a
// subtitle disc, alternative lyrics on a karaoke one).  Every tile is
// drawn, each on its channel's own plane with a stamp of when, over a base
// plane that the presets and scroll fills paint; what a pixel shows for a
// given set of channels is the latest tile among them, else the base.  So
// the channels are chosen when the screen is read (`indexAt`,
// `renderRgba`), and a viewer can switch them at any time.
//
// The packs come with their parity already applied (the subcode decoder's
// Reed-Solomon over GF(64)); a pack whose instruction or position is still
// out of range is refused.  Every change of the picture counts up
// `version()`, so a caller knows when to look again.
class CdGraphics {
public:
    static constexpr int c_width = 300, c_height = 216;
    static constexpr int c_tile_width = 6, c_tile_height = 12;
    static constexpr int c_columns = c_width / c_tile_width, c_rows = c_height / c_tile_height; // 50 x 18

    struct Rgb {
        uint8_t r = 0, g = 0, b = 0;
        bool operator==(const Rgb &) const = default;
    };

    CdGraphics();

    // The pack's 24 symbols (six bits each in the low bits); returns whether
    // the pack was understood and applied
    bool applyPack(const uint8_t symbols[24]);

    [[nodiscard]] uint64_t version() const { return m_version; }
    [[nodiscard]] int64_t packsApplied() const { return m_applied; }
    [[nodiscard]] int64_t packsRefused() const { return m_refused; }

    // The colour index at a screen position, as displayed (the scroll offset
    // applied; beyond the shifted edge the border colour's index) with the
    // given channels' tiles showing (bit n for channel n)
    [[nodiscard]] int indexAt(int x, int y, uint16_t channels = 0xffff) const;
    // The colour index as stored, before the display offset
    [[nodiscard]] int storedIndexAt(int x, int y, uint16_t channels = 0xffff) const;
    [[nodiscard]] const std::array<Rgb, 16> &palette() const { return m_palette; }
    [[nodiscard]] Rgb colour(int index) const { return m_palette[index & 15]; }
    [[nodiscard]] int transparency(int index) const { return m_transparency[index & 15]; } // 0 opaque .. 63 clear
    [[nodiscard]] const std::array<int64_t, 16> &tilesByChannel() const { return m_tiles_by_channel; }
    [[nodiscard]] uint16_t channelsSeen() const; // bit n when channel n has had a tile
    static int tileChannel(const uint8_t data[16]) { return ((data[0] & 0x30) >> 2) | ((data[1] & 0x30) >> 4); }
    [[nodiscard]] int borderIndex() const { return m_border; }
    [[nodiscard]] int horizontalOffset() const { return m_h_offset; }
    [[nodiscard]] int verticalOffset() const { return m_v_offset; }

    // The displayed screen as RGBA, c_width x c_height x 4, the alpha from
    // each colour's transparency, with the given channels' tiles showing
    [[nodiscard]] std::vector<uint8_t> renderRgba(uint16_t channels = 0xffff) const;

    void clear();

private:
    void memoryPreset(int colour);
    void borderPreset(int colour);
    void tileBlock(const uint8_t data[16], bool exclusive_or);
    void scroll(const uint8_t data[16], bool copy);
    void loadColours(const uint8_t data[16], int first);

    std::vector<uint8_t> m_pixels; // c_width * c_height colour indices, every channel drawn
    std::vector<uint8_t> m_base;   // the same without any tile: the presets and scroll fills
    std::array<std::vector<uint8_t>, 16> m_plane;  // each channel's tiles
    std::array<std::vector<uint32_t>, 16> m_stamp; // when each pixel of the plane was last painted, 0 never
    uint32_t m_stamp_counter = 0;
    std::array<Rgb, 16> m_palette{};
    std::array<uint8_t, 16> m_transparency{};
    std::array<int64_t, 16> m_tiles_by_channel{};
    int m_border = 0;
    int m_h_offset = 0, m_v_offset = 0;
    uint64_t m_version = 0;
    int64_t m_applied = 0, m_refused = 0;
};

#endif //MUSECPP_CDGRAPHICS_H
