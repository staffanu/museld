// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_DISCTOC_H
#define MUSECPP_DISCTOC_H

#include <optional>
#include <string>
#include <vector>

// The table of contents of a Hi-Vision LD (EP 0 532 277, figures 17-23; the
// standard's annex A).  It is recorded in the picture lines of the lead-in's
// last frames (thirty or more, the same block in each): 128 words in the
// disc code's own format, on lines 48 + 8n and 610 + 8n with a grey
// reference on the line before each, the sync, bit cells and CRC-8 of line
// 564.  Measured on the Sony test disc and A River Runs Through It
// (2026-12-11): those frames are the ones whose line 564 announces the side
// (track type lead-in, PF clear), and every word of them decodes.
//
// A word's fields: MODE = PF (set), IDX (2 bits), TS (side 2), AF (EDATA
// valid), three undefined; CIMFO 8 bits; FIMFO 20 bits; EDATA 20 bits.
//   IDX 01  line 1 (TS 0) and 2 (TS 1): the side's first chapter in CIMFO
//           (FIMFO holds a small number the patent's text does not name)
//   IDX 10  line 3 and 4: the side's last chapter in CIMFO, its last
//           universal frame number in FIMFO (both zero for a side there is not)
//   IDX 11  line 5 on: a chapter in CIMFO and its first universal frame
//           number in FIMFO, side 1's chapters then side 2's (TS); a chapter
//           that runs over the side change is listed on both sides
//   IDX 00  nothing
// EDATA (AF set): manufacturer and catalogue codes on lines 1-4, user data
// after; unused on the discs measured.
class DiscToc {
public:
    struct Side {
        std::optional<int> first_chapter;
        std::optional<int> last_chapter;
        std::optional<int> last_frame;
        [[nodiscard]] bool exists() const { return last_frame && *last_frame > 0; }
    };
    struct Chapter {
        int side;        // 1 or 2
        int number;
        int start_frame; // universal frame number
    };

    // Adds TOC data line `line` (1-128) from its decoded word
    void addLine(int line, int mode, int cimfo, int fimfo, int edata);

    // Lines read with their sync and CRC, of 128
    [[nodiscard]] int linesRead() const { return m_lines_read; }
    // Whether every chapter of every side there is has its start, and the
    // sides their ends: what a position search needs.  A block with a few
    // lines lost to dropouts can still be complete.
    [[nodiscard]] bool complete() const;
    [[nodiscard]] const Side &side(int n) const { return m_sides[n - 1]; }
    [[nodiscard]] const std::vector<Chapter> &chapters() const { return m_chapters; }
    [[nodiscard]] std::optional<int> chapterStartFrame(int side, int chapter) const;
    [[nodiscard]] bool hasExtendedData() const { return m_extended_data; }

    // Whether the other table agrees with this one wherever both have a
    // value: a partial read of the same lead-in does, another disc's table
    // does not (a disc change, which replaces the table kept)
    [[nodiscard]] bool agreesWith(const DiscToc &other) const;
    // Whether a programme frame belongs to the disc this table describes: on
    // a side the table has, not past that side's last frame, and within the
    // span of its chapter where the table knows it.  Frames that do not fit,
    // several in a row, mean the table is another disc's.
    [[nodiscard]] bool fitsFrame(int side, int chapter, int frame) const;

    // For the log and the display: the sides on the first line, the chapter
    // starts of each side on the following
    [[nodiscard]] std::vector<std::string> asStrings() const;

private:
    Side m_sides[2];
    std::vector<Chapter> m_chapters;
    int m_lines_read = 0;
    bool m_extended_data = false;
};

#endif //MUSECPP_DISCTOC_H
