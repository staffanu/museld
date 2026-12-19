// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_SUBCODEDECODER_H
#define MUSECPP_SUBCODEDECODER_H

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "CdGraphics.h"
#include "rs/ReedSolomon.h"

// The subcode of a CD or a laserdisc's digital sound track (IEC 60908 clause
// 17 and its annexes; IEC 60857 amendment 2 for the laserdisc's use of it):
// one byte per EFM frame, eight channels P-W, 98 frames to a block, the first
// two the sync patterns S0 and S1.  What the 96 symbols of a block carry:
//
//   P    the pause flag, set in the gaps between tracks and in the lead-out
//   Q    one 96-bit word: control (4 bits: four channels, data, copy
//        permitted, pre-emphasis), ADR (4 bits), 72 data bits and a CRC-16
//          ADR 1  the position: track, index, time within the track and the
//                 absolute time, each digit BCD.  In the lead-in (track 00)
//                 it is the table of contents instead: POINT names a track
//                 whose start is in the last three bytes, or A0 (first track,
//                 with the disc type), A1 (last track), A2 (lead-out start)
//          ADR 2  the catalogue number (UPC/EAN), 13 BCD digits
//          ADR 3  the ISRC of the track, five 6-bit characters and seven
//                 BCD digits
//          ADR 4  on a laserdisc: the same layout as ADR 1 (the chapter as the
//                 track, the time within it and the absolute time of the side)
//          ADR 5  CD-R multisession pointers
//   R-W  six bits per symbol, four packs of 24 symbols to a block: the mode
//        and item in the first symbol tell zero (nothing), line and TV
//        graphics (CD+G and CD+EG, used by LD-G karaoke discs: an instruction
//        and 16 data symbols per pack), MIDI, user data, or CD-TEXT in the
//        lead-in (packs of 18 bytes bit-packed into the symbols: pack type,
//        track, sequence, block and character position, 12 text bytes and a
//        CRC-16; the text of each type runs on across tracks, a NUL between;
//        the set of packs repeats throughout the lead-in, so each sequence
//        number's first good copy is kept and the text assembled from those)
//
// The decoder takes the blocks as the EFM decoder frames them, keeps every
// Q frame whose CRC passes, builds the table of contents and the program
// area's track list, the catalogue number, the ISRCs and the CD-TEXT, counts
// the R-W packs by kind (after undoing the channel's interleave: the pack's
// symbols 1 and 18, 2 and 5, 3 and 23 are swapped and symbol i is sent i mod
// 8 packs late, which a CD drive undoes in its firmware and a laserdisc's
// digital track shows as it is; and after the pack's P parity, a (24,20)
// Reed-Solomon code over GF(64), has corrected it or found it beyond repair),
// draws the CD+G packs on a `CdGraphics` screen, and
// writes one line per Q frame (and per non-empty R-W pack) to a dump file when
// given one.
class SubcodeDecoder {
public:
    struct Time {
        int min = 0, sec = 0, frame = 0; // 75 frames to the second
        [[nodiscard]] int frames() const { return (min * 60 + sec) * 75 + frame; }
        [[nodiscard]] std::string str() const;
        bool operator==(const Time &) const = default;
    };

    struct QFrame {
        int64_t efm_frame = 0; // the EFM frame count when the block completed
        bool pause = false;    // the block's P channel
        int control = 0;       // the four control bits, Q1 in bit 3
        int adr = 0;
        std::array<uint8_t, 9> data{}; // Q2-Q10, raw
        bool bcd_valid = true;         // every BCD digit the ADR calls for is one

        [[nodiscard]] bool fourChannel() const { return control & 8; }
        [[nodiscard]] bool isData() const { return control & 4; }
        [[nodiscard]] bool copyPermitted() const { return control & 2; }
        [[nodiscard]] bool preEmphasis() const { return control & 1; }
        // ADR 1 and 4: the position fields (track 0xAA is the lead-out)
        [[nodiscard]] int track() const;
        [[nodiscard]] int index() const;
        [[nodiscard]] Time time() const;
        [[nodiscard]] Time absoluteTime() const;
        [[nodiscard]] bool isLeadIn() const { return (adr == 1 || adr == 4) && data[0] == 0; }
        // Every bit zero but the CRC: a disc whose Q channel carries nothing
        // (a laserdisc's unformatted digital sound track)
        [[nodiscard]] bool isEmpty() const;
        [[nodiscard]] bool isLeadOut() const { return (adr == 1 || adr == 4) && data[0] == 0xAA; }
        [[nodiscard]] int point() const { return data[1]; } // lead-in: raw (BCD track, or A0-A2, B0-C1)
        // ADR 2 and 3
        [[nodiscard]] std::string catalogueNumber() const;
        [[nodiscard]] std::string isrc() const;
        // One line for the dump and the log
        [[nodiscard]] std::string str() const;
    };

    struct Toc {
        std::optional<int> first_track, last_track;
        std::optional<int> disc_type; // PSEC of point A0: 0x00 CD-DA/CD-ROM, 0x10 CD-I, 0x20 CD-ROM XA
        std::optional<Time> lead_out;
        struct Entry {
            Time start;
            int control;
        };
        std::map<int, Entry> tracks;                  // by track number
        std::map<int, std::array<uint8_t, 7>> other; // points B0-C1 etc, raw MIN..PFRAME
        [[nodiscard]] bool complete() const;
    };

    struct TrackSeen { // from the program area's ADR 1 (or 4) frames
        Time first_abs, last_abs;
        int first_index, last_index;
        int control;
        int frames = 0;
    };

    struct GraphicsStats {
        int64_t packs = 0;
        std::map<int, int64_t> by_instruction; // CD+G instruction (1 memory preset, 2 border, 6/38 tiles, 20/24 scroll, 28 transparent, 30/31 palette)
        int64_t line_graphics = 0;             // item 0 packs, not drawn
        int64_t refused = 0;                   // CD+G packs the screen did not understand
        int64_t last_change_frame = -1;        // the EFM frame count of the block that last changed the screen
    };

    SubcodeDecoder();

    // One block's 96 symbols after S0 and S1 (bit 7 = P, bit 0 = W), with the
    // EFM frame count at its end; `erased` marks the symbols the EFM decoder
    // could not read (an R-W pack with one is not classified, the Q channel
    // has its CRC to tell)
    void addBlock(const std::array<uint8_t, 96> &symbols, int64_t efm_frame, const std::array<bool, 96> &erased = {});

    // Every Q frame line (and every R-W pack that holds something) goes to
    // this file as it is read; the caller owns the file
    void setDumpFile(FILE *file) { m_dump = file; }
    // Called after every block with its EFM frame count, for a caller that
    // follows the graphics screen as it is drawn
    void setBlockObserver(std::function<void(int64_t efm_frame)> observer) { m_observer = std::move(observer); }

    [[nodiscard]] int64_t blocks() const { return m_blocks; }
    [[nodiscard]] int64_t qCrcFailures() const { return m_q_crc_failures; }
    [[nodiscard]] int64_t qEmptyFrames() const { return m_q_empty; }
    [[nodiscard]] const std::optional<QFrame> &lastQ() const { return m_last_q; }
    [[nodiscard]] const Toc &toc() const { return m_toc; }
    [[nodiscard]] const std::map<int, TrackSeen> &tracksSeen() const { return m_tracks; }
    [[nodiscard]] const std::optional<std::string> &catalogueNumber() const { return m_catalogue; }
    [[nodiscard]] const std::map<int, std::string> &isrcs() const { return m_isrc; }
    // CD-TEXT, by block (language), pack type (0x80 title, 0x81 performer, ...)
    // and track (0 = the album)
    using TextKey = std::tuple<int, int, int>;
    [[nodiscard]] const std::map<TextKey, std::string> &cdText() const;
    [[nodiscard]] const GraphicsStats &graphics() const { return m_graphics; }
    // The CD+G screen as the packs so far have drawn it
    [[nodiscard]] const CdGraphics &graphicsScreen() const { return m_screen; }
    CdGraphics &graphicsScreen() { return m_screen; } // to choose the channels drawn
    [[nodiscard]] const std::map<int, int64_t> &rwPacksByMode() const { return m_rw_modes; }

    // What was read, for the log and the end of the dump
    [[nodiscard]] std::vector<std::string> summary() const;

    static const char *cdTextTypeName(int type);
    static std::string controlStr(int control);

private:
    void handleQ(const std::array<uint8_t, 96> &symbols, bool pause, int64_t efm_frame);
    void handleRw(const std::array<uint8_t, 96> &symbols, int64_t efm_frame, const std::array<bool, 96> &erased);
    void handlePack(const uint8_t p[24], const bool erased[24], int64_t efm_frame);
    void handleTextPack(const uint8_t pack[18]);
    void dump(const std::string &line);

    FILE *m_dump = nullptr;
    std::function<void(int64_t)> m_observer;
    int64_t m_blocks = 0;
    int64_t m_q_crc_failures = 0;
    int64_t m_q_frames = 0;
    int64_t m_q_empty = 0;
    int64_t m_rw_ones = 0, m_rw_erased = 0; // packs of all ones (unused, as some discs leave them), CD-TEXT packs with an erased symbol
    // The packs' P parity: a (24,20) Reed-Solomon code over GF(64), x^6+x+1,
    // roots alpha^0..alpha^3, symbol 0 the highest coefficient (found on the
    // first LD-G disc: every clean pack satisfies it); the Q parity over
    // symbols 0-3 is inside it and not used
    ReedSolomon<0x43, 2, 6> m_rw_parity;
    int64_t m_rw_corrected = 0, m_rw_uncorrectable = 0;
    // The R-W packs as received, for the deinterleave: symbol i of a pack is
    // sent i mod 8 packs after its first symbol, so a pack is whole once the
    // seven packs after it have come (IEC 60908's R-W interleave)
    struct RawPack {
        std::array<uint8_t, 24> symbols;
        std::array<bool, 24> erased;
    };
    std::vector<RawPack> m_rw_received;
    int64_t m_rw_last_frame = -1; // the EFM frame count of the last block, to notice a gap
    std::map<int, int64_t> m_adr_counts;
    std::map<int, int64_t> m_control_counts;
    std::optional<QFrame> m_last_q;
    std::optional<int> m_current_track; // from the last ADR 1 frame, for the ISRCs
    Toc m_toc;
    std::map<int, TrackSeen> m_tracks;
    std::optional<std::string> m_catalogue;
    std::map<int, std::string> m_isrc;
    std::map<std::pair<int, int>, std::array<uint8_t, 18>> m_text_seq; // by block and sequence number
    mutable std::map<TextKey, std::string> m_text; // assembled from m_text_seq on demand
    mutable bool m_text_stale = false;
    int64_t m_text_packs = 0, m_text_crc_failures = 0;
    GraphicsStats m_graphics;
    CdGraphics m_screen;
    std::map<int, int64_t> m_rw_modes;
};

#endif //MUSECPP_SUBCODEDECODER_H
