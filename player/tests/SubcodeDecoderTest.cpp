// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

// The EFM subcode decoder on synthetic blocks: the Q channel's position
// frames, lead-in table of contents, catalogue number and ISRC, the
// laserdisc's ADR 4, the P flag, a CRC failure, and the R-W channels' CD-TEXT
// and graphics packs.

#include <catch2/catch_test_macros.hpp>
#include "efm/SubcodeDecoder.h"

namespace {

uint16_t crc16(const uint8_t *bytes, int count) {
    uint16_t crc = 0;
    for (int i = 0; i < count; i++) {
        crc ^= (uint16_t)(bytes[i] << 8);
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

uint8_t bcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }

// A block whose Q channel carries the ten bytes (control/ADR and nine data
// bytes) with their CRC, every P bit set when pause is given, R-W zero
std::array<uint8_t, 96> blockWithQ(std::array<uint8_t, 10> q10, bool pause = false) {
    uint8_t q[12];
    std::copy(q10.begin(), q10.end(), q);
    const uint16_t crc = (uint16_t)~crc16(q, 10);
    q[10] = (uint8_t)(crc >> 8);
    q[11] = (uint8_t)crc;
    std::array<uint8_t, 96> block{};
    for (int i = 0; i < 96; i++) {
        if (q[i / 8] & (0x80 >> (i % 8)))
            block[i] |= 0x40;
        if (pause)
            block[i] |= 0x80;
    }
    return block;
}

std::array<uint8_t, 10> positionFrame(int control, int adr, uint8_t track, int index, int m, int s, int f, int am, int as, int af) {
    return {(uint8_t)(control << 4 | adr), track, bcd(index), bcd(m), bcd(s), bcd(f), 0, bcd(am), bcd(as), bcd(af)};
}

std::array<uint8_t, 10> tocFrame(uint8_t point, int pm, int ps, int pf, int control = 0) {
    return {(uint8_t)(control << 4 | 1), 0, point, bcd(0), bcd(1), bcd(0), 0, bcd(pm), (uint8_t)(point == 0xA0 ? ps : bcd(ps)), bcd(pf)};
}

// Puts an 18-byte CD-TEXT pack (CRC appended) into the R-W channels of the
// block's pack slot
void putTextPack(std::array<uint8_t, 96> &block, int slot, uint8_t type, int track, int seq, const char *text) {
    uint8_t pack[18] = {type, (uint8_t)track, (uint8_t)seq, 0};
    for (int i = 0; i < 12; i++)
        pack[4 + i] = (uint8_t)text[i];
    const uint16_t crc = (uint16_t)~crc16(pack, 16);
    pack[16] = (uint8_t)(crc >> 8);
    pack[17] = (uint8_t)crc;
    for (int bit = 0; bit < 144; bit++)
        if (pack[bit / 8] & (0x80 >> (bit % 8)))
            block[24 * slot + bit / 6] |= (uint8_t)(0x20 >> (bit % 6));
}

// GF(64) with x^6+x+1, for the packs' P parity
int gfMul(int a, int b) {
    int r = 0;
    while (b) {
        if (b & 1)
            r ^= a;
        a <<= 1;
        if (a & 0x40)
            a ^= 0x43;
        b >>= 1;
    }
    return r;
}

// Appends the (24,20) code's parity (roots alpha^0..alpha^3, symbol 0 the
// highest coefficient) to a pack's symbols 20-23, unless it is all ones or
// CD-TEXT, which carry none
void addParity(uint8_t *p) {
    if ((p[0] & 0x3f) == 0x3f || (p[0] & 0x3f) >> 3 == 4)
        return;
    // g(x) = (x + 1)(x + a)(x + a^2)(x + a^3), a = 2
    int g[5] = {1, 0, 0, 0, 0};
    int root = 1;
    for (int i = 0; i < 4; i++) {
        for (int j = i + 1; j > 0; j--)
            g[j] = g[j - 1] ^ gfMul(g[j], root);
        g[0] = gfMul(g[0], root);
        root = gfMul(root, 2);
    }
    // divide the message times x^4 by g
    int r[24] = {};
    for (int i = 0; i < 20; i++)
        r[i] = p[i] & 0x3f;
    for (int i = 0; i < 20; i++) {
        const int c = r[i];
        if (!c)
            continue;
        for (int j = 0; j <= 4; j++)
            r[i + j] ^= gfMul(g[4 - j], c);
    }
    for (int i = 20; i < 24; i++)
        p[i] = (uint8_t)((p[i] & 0xc0) | r[i]);
}

// Feeds blocks whose R-W channels hold packs in their logical form through
// the channel's interleave (the three symbol swaps, symbol i sent i mod 8
// packs late), as the disc carries them: the seven trailing packs are
// flushed with blocks that repeat the last block's P and Q bits.  A CD-TEXT
// pack (mode 4) is not interleaved and is placed whole, as the disc does
void addInterleaved(SubcodeDecoder &sc, std::vector<std::array<uint8_t, 96>> blocks, int64_t first_frame,
                    std::vector<std::array<bool, 96>> erased = {}, bool add_parity = true) {
    erased.resize(blocks.size());
    for (auto &block : blocks)
        for (int pack = 0; add_parity && pack < 4; pack++) {
            uint8_t rw[24];
            for (int i = 0; i < 24; i++)
                rw[i] = block[24 * pack + i] & 0x3f;
            addParity(rw);
            for (int i = 0; i < 24; i++)
                block[24 * pack + i] = (uint8_t)((block[24 * pack + i] & 0xc0) | rw[i]);
        }
    const size_t packs = 4 * blocks.size();
    std::vector<std::array<uint8_t, 24>> out((packs + 7 + 3) / 4 * 4);
    std::vector<std::array<bool, 24>> out_erased(out.size());
    for (size_t x = 0; x < packs; x++) {
        std::array<uint8_t, 24> p{};
        std::array<bool, 24> e{};
        for (int i = 0; i < 24; i++) {
            p[i] = blocks[x / 4][24 * (x % 4) + i] & 0x3f;
            e[i] = erased[x / 4][24 * (x % 4) + i];
        }
        if (p[0] >> 3 == 4) {
            out[x] = p;
            out_erased[x] = e;
            continue;
        }
        for (const auto [a, b] : {std::pair{1, 18}, std::pair{2, 5}, std::pair{3, 23}}) {
            std::swap(p[a], p[b]);
            std::swap(e[a], e[b]);
        }
        for (int i = 0; i < 24; i++) {
            out[x + i % 8][i] = p[i];
            out_erased[x + i % 8][i] = e[i];
        }
    }
    for (size_t b = 0; b < out.size() / 4; b++) {
        std::array<uint8_t, 96> block = blocks[std::min(b, blocks.size() - 1)];
        std::array<bool, 96> block_erased{};
        for (int i = 0; i < 96; i++) {
            block[i] = (uint8_t)((block[i] & 0xc0) | out[4 * b + i / 24][i % 24]);
            block_erased[i] = out_erased[4 * b + i / 24][i % 24];
        }
        sc.addBlock(block, first_frame + 98 * (int64_t)b, block_erased);
    }
}

} // namespace

TEST_CASE("A program area Q frame gives the track, index, times and control bits", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    sc.addBlock(blockWithQ(positionFrame(0b0001, 1, bcd(5), 1, 0, 12, 34, 10, 22, 51)), 98);
    REQUIRE(sc.blocks() == 1);
    REQUIRE(sc.qCrcFailures() == 0);
    const auto &q = sc.lastQ();
    REQUIRE(q);
    REQUIRE(q->adr == 1);
    REQUIRE(q->track() == 5);
    REQUIRE(q->index() == 1);
    REQUIRE(q->time() == SubcodeDecoder::Time{0, 12, 34});
    REQUIRE(q->absoluteTime().str() == "10:22:51");
    REQUIRE(q->preEmphasis());
    REQUIRE(!q->isData());
    REQUIRE(!q->copyPermitted());
    REQUIRE(!q->pause);
    REQUIRE(q->str() == "ctrl 0001 (audio 2ch pre-emphasis copy-prohibited) adr 1 track 05 index 01 time 00:12:34 abs 10:22:51");
    sc.addBlock(blockWithQ(positionFrame(0b0001, 1, bcd(5), 1, 0, 12, 35, 10, 22, 52), true), 196);
    REQUIRE(sc.lastQ()->pause);
    REQUIRE(sc.tracksSeen().size() == 1);
    REQUIRE(sc.tracksSeen().at(5).first_abs.str() == "10:22:51");
    REQUIRE(sc.tracksSeen().at(5).last_abs.str() == "10:22:52");
    REQUIRE(sc.tracksSeen().at(5).frames == 2);
    sc.addBlock(blockWithQ(positionFrame(0b0100, 1, 0xAA, 1, 0, 0, 1, 45, 10, 1)), 294); // the lead-out
    REQUIRE(sc.lastQ()->isLeadOut());
    REQUIRE(sc.lastQ()->str().starts_with("ctrl 0100 (data no-emphasis copy-prohibited) adr 1 lead-out index 01"));
    REQUIRE(sc.tracksSeen().contains(0xAA));
}

TEST_CASE("A laserdisc's ADR 4 frame reads as a chapter position", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    sc.addBlock(blockWithQ(positionFrame(0, 4, bcd(9), 1, 3, 59, 46, 51, 28, 53)), 98);
    REQUIRE(sc.lastQ()->str() == "ctrl 0000 (audio 2ch no-emphasis copy-prohibited) adr 4 chapter 09 index 01 time 03:59:46 abs 51:28:53");
    REQUIRE(sc.tracksSeen().at(9).first_index == 1);
}

TEST_CASE("The lead-in's frames build the table of contents", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    sc.addBlock(blockWithQ(tocFrame(0xA0, 1, 0x00, 0)), 98);
    REQUIRE(sc.lastQ()->isLeadIn());
    REQUIRE(sc.lastQ()->str().ends_with("adr 1 lead-in time 00:01:00 point a0 first track 01 disc type 00"));
    sc.addBlock(blockWithQ(tocFrame(0xA1, 3, 0, 0)), 196);
    sc.addBlock(blockWithQ(tocFrame(bcd(1), 0, 2, 0)), 294);
    sc.addBlock(blockWithQ(tocFrame(bcd(2), 4, 33, 12, 0b0001)), 392);
    REQUIRE(!sc.toc().complete()); // track 3 and the lead-out are missing
    sc.addBlock(blockWithQ(tocFrame(bcd(3), 9, 0, 70)), 490);
    sc.addBlock(blockWithQ(tocFrame(0xA2, 45, 10, 0)), 588);
    const auto &toc = sc.toc();
    REQUIRE(toc.complete());
    REQUIRE(toc.first_track == 1);
    REQUIRE(toc.last_track == 3);
    REQUIRE(toc.disc_type == 0);
    REQUIRE(toc.lead_out->str() == "45:10:00");
    REQUIRE(toc.tracks.at(2).start.str() == "04:33:12");
    REQUIRE(toc.tracks.at(2).control == 1);
    REQUIRE(toc.tracks.at(3).start.frames() == (9 * 60) * 75 + 70);
    const auto summary = sc.summary();
    REQUIRE(summary[1] == "TOC: tracks 1-3, disc type 00, lead-out at 45:10:00");
    REQUIRE(summary[3] == "  track 02 at 04:33:12 (audio 2ch pre-emphasis copy-prohibited)");
}

TEST_CASE("ADR 2 and 3 give the catalogue number and the current track's ISRC", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    sc.addBlock(blockWithQ(positionFrame(0, 1, bcd(1), 1, 0, 0, 10, 0, 2, 10)), 98);
    // 0724354697623, 13 digits in the first 13 nibbles
    sc.addBlock(blockWithQ({0x02, 0x07, 0x24, 0x35, 0x46, 0x97, 0x62, 0x30, 0x00, bcd(11)}), 196);
    REQUIRE(sc.catalogueNumber() == "0724354697623");
    REQUIRE(sc.lastQ()->str().ends_with("adr 2 catalogue 0724354697623 aframe 11"));
    // GBAYE0500001: G B A Y E as 6-bit codes 0x17 0x12 0x11 0x29 0x15, then 0500001 in BCD
    uint32_t bits = 0x17u << 26 | 0x12u << 20 | 0x11u << 14 | 0x29u << 8 | 0x15u << 2;
    sc.addBlock(blockWithQ({0x03, (uint8_t)(bits >> 24), (uint8_t)(bits >> 16), (uint8_t)(bits >> 8), (uint8_t)bits,
                            0x05, 0x00, 0x00, 0x10, bcd(12)}), 294);
    REQUIRE(sc.lastQ()->isrc() == "GBAYE0500001");
    REQUIRE(sc.isrcs().at(1) == "GBAYE0500001");
}

TEST_CASE("A Q frame failing its CRC is counted and changes nothing", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    auto block = blockWithQ(positionFrame(0, 1, bcd(1), 1, 0, 0, 10, 0, 2, 10));
    block[20] ^= 0x40;
    sc.addBlock(block, 98);
    REQUIRE(sc.qCrcFailures() == 1);
    REQUIRE(!sc.lastQ());
    REQUIRE(sc.tracksSeen().empty());
    REQUIRE(sc.summary()[0] == "Subcode: 1 blocks, 0 Q frames read, 1 failed the CRC");
}

TEST_CASE("An all-zero Q frame is empty, not a lead-in entry, and all-ones or erased R-W packs are set aside", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    auto block = blockWithQ({0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    for (int i = 24; i < 48; i++)
        block[i] |= 0x3f;
    std::array<bool, 96> erased{};
    erased[50] = true;
    addInterleaved(sc, {block}, 98, {erased});
    REQUIRE(sc.lastQ()->isEmpty());
    REQUIRE(sc.qEmptyFrames() == 3); // the two flushing blocks repeat the Q frame
    REQUIRE(sc.toc().tracks.empty());
    REQUIRE(sc.rwPacksByMode().at(0) == 4); // one of them the flush's
    const auto summary = sc.summary();
    REQUIRE(summary[0] == "Subcode: 3 blocks, 3 Q frames read, 0 failed the CRC, 3 empty");
    REQUIRE(summary.back() == "R-W packs: zero 4, all ones 1"); // the parity restores the erased symbol
}

TEST_CASE("CD-TEXT packs in the R-W channels assemble into the titles of the album and its tracks", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    auto block = blockWithQ(tocFrame(0xA0, 1, 0, 0));
    putTextPack(block, 0, 0x80, 0, 0, "ALBUM\0SONG O");
    putTextPack(block, 1, 0x80, 1, 1, "NE\0SONG TWO\0");
    putTextPack(block, 2, 0x81, 0, 2, "THE BAND\0\t\0\t"); // the performer of every track is the album's
    addInterleaved(sc, {block}, 98);
    REQUIRE(sc.rwPacksByMode().at(4) == 3);
    REQUIRE(sc.rwPacksByMode().at(0) == 2);
    const auto &text = sc.cdText();
    REQUIRE(text.at({0, 0x80, 0}) == "ALBUM");
    REQUIRE(text.at({0, 0x80, 1}) == "SONG ONE");
    REQUIRE(text.at({0, 0x80, 2}) == "SONG TWO");
    REQUIRE(text.at({0, 0x81, 0}) == "THE BAND");
    REQUIRE(text.at({0, 0x81, 2}) == "THE BAND");
    const auto summary = sc.summary();
    REQUIRE(std::find(summary.begin(), summary.end(), "  block 0 track 01 title: SONG ONE") != summary.end());
    REQUIRE(std::find(summary.begin(), summary.end(), "CD-TEXT: 3 packs, 0 failed the CRC, 3 distinct") != summary.end());
}

TEST_CASE("Graphics packs are counted by instruction", "[SubcodeDecoder]") {
    SubcodeDecoder sc;
    auto block = blockWithQ(positionFrame(0, 1, bcd(1), 1, 0, 0, 10, 0, 2, 10));
    block[0] |= 0x09; // mode 1 item 1: CD+G
    block[1] |= 1;    // memory preset
    block[4] |= 5;    // to colour 5
    block[24] |= 0x09;
    block[25] |= 6; // a tile block
    addInterleaved(sc, {block}, 98);
    REQUIRE(sc.graphics().packs == 2);
    REQUIRE(sc.graphics().by_instruction.at(1) == 1);
    REQUIRE(sc.graphics().by_instruction.at(6) == 1);
    REQUIRE(sc.rwPacksByMode().at(1) == 2);
    const auto summary = sc.summary();
    REQUIRE(summary[summary.size() - 2] == "  graphics instructions 1: 1, 6: 1");
    REQUIRE(summary.back() == "  graphics screen: 2 packs drawn, 0 refused, tile packs by channel 0: 1, last change at 0.040 s");
    REQUIRE(sc.graphicsScreen().packsApplied() == 2);
    REQUIRE(sc.graphics().last_change_frame == 294); // the tile pack is whole eight packs on
}

TEST_CASE("The P parity corrects a misread symbol or three erased ones and refuses worse", "[SubcodeDecoder]") {
    auto tilePack = [](std::array<uint8_t, 96> &block, int slot) {
        block[24 * slot] |= 0x09;
        block[24 * slot + 1] |= 6;
        block[24 * slot + 4] |= 0;  // colour 0
        block[24 * slot + 5] |= 15; // colour 15
        block[24 * slot + 6] |= 3;  // row
        block[24 * slot + 7] |= 7;  // column
        for (int r = 0; r < 12; r++)
            block[24 * slot + 8 + r] |= 0x3f;
    };
    // The parity goes on before the damage, so the helper must not add it again
    auto withParity = [](std::array<uint8_t, 96> &block) {
        for (int pack = 0; pack < 4; pack++) {
            uint8_t rw[24];
            for (int i = 0; i < 24; i++)
                rw[i] = block[24 * pack + i] & 0x3f;
            addParity(rw);
            for (int i = 0; i < 24; i++)
                block[24 * pack + i] = (uint8_t)((block[24 * pack + i] & 0xc0) | rw[i]);
        }
    };
    SECTION("one wrong symbol is put right") {
        SubcodeDecoder sc;
        auto block = blockWithQ(positionFrame(0, 1, bcd(1), 1, 0, 0, 10, 0, 2, 10));
        tilePack(block, 0);
        withParity(block);
        block[7] ^= 0x15; // the column symbol, wrong
        addInterleaved(sc, {block}, 98, {}, false);
        REQUIRE(sc.graphicsScreen().packsApplied() == 1);
        REQUIRE(sc.graphicsScreen().storedIndexAt(7 * 6, 3 * 12) == 15); // drawn at the right column
        const auto summary = sc.summary();
        REQUIRE(std::find(summary.begin(), summary.end(), "  parity: 1 packs corrected") != summary.end());
    }
    SECTION("three erased symbols are restored, four are too many") {
        SubcodeDecoder sc;
        auto block = blockWithQ(positionFrame(0, 1, bcd(1), 1, 0, 0, 10, 0, 2, 10));
        tilePack(block, 0);
        tilePack(block, 1);
        withParity(block);
        std::array<bool, 96> erased{};
        erased[6] = erased[7] = erased[9] = true;                // pack 0: three symbols
        erased[24 + 6] = erased[24 + 7] = erased[24 + 9] = erased[24 + 11] = true; // pack 1: four
        for (int i : {6, 7, 9, 24 + 6, 24 + 7, 24 + 9, 24 + 11})
            block[i] = (uint8_t)(block[i] & 0xc0); // what the decoder gives for an unread symbol
        addInterleaved(sc, {block}, 98, {erased}, false);
        REQUIRE(sc.graphicsScreen().packsApplied() == 1);
        REQUIRE(sc.graphicsScreen().storedIndexAt(7 * 6, 3 * 12) == 15);
        const auto summary = sc.summary();
        REQUIRE(std::find(summary.begin(), summary.end(), "R-W packs: zero 3, graphics 1, beyond the parity's repair 1") != summary.end());
    }
}
