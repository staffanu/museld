// Copyright 2024-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_DISCCODE_H
#define MUSECPP_DISCCODE_H

#include <vector>
#include <string>
#include "DiscInfo.h"

// The control address signal of line 564 of a Hi-Vision LD (EIAJ CP-3303, as
// summarised by Hioki, ITE journal 48(3), 1994, whose table names every
// field; EP 0 532 277 describes the table of contents it announces):
//
//   MODE  PF (1 = the frame carries part of the TOC), SZ (20 cm), DF (CLV),
//         SD (side 2), FVN (2 bits, 00 = this format), TA (the disc has a TOC
//         signal), TVN (TOC format, 00 = the standard's annex A)
//   CADR  CF (the chapter numbers continue from side 1 to side 2), then on
//         the lead-in TCN, the side's chapter count, and on the programme
//         track CHN, the chapter number (starting at 0 or 1, 124 at most)
//   FADR1 an undefined bit, the track type (00 lead-in, 01 programme,
//         11 lead-out), UFN, the universal frame number: counting up over
//         all tracks, all ones on the lead-in's last frame and 0 on the
//         programme's first
//   FADR2 on the lead-in DM (the side need not be played), on the programme
//         ST, the picture stop; SPC; then on the lead-in LFN, the last
//         universal frame number of the programme, and elsewhere CFN, the
//         frame within the chapter or the lead-out, from 0 at each start
//
// Measured on the Sony test disc (2026-12-11): the lead-in's tail announces
// 18 chapters (numbered 0-17) and last frame 42239, the programme ends on
// that frame, and the lead-out counts on in UFN and from 0 in CFN.  The TOC
// frames themselves (PF set, in the lead-in before that tail) are not parsed
// yet: a parser would collect their data over the frames that carry it.
class DiscCode : public DiscInfo {
public:
    DiscCode(int mode, int cadr, int fadr1, int fadr2);

    std::vector<std::string> asStrings() const override;
    std::optional<double> playbackTimeSeconds() const override;
    // MUSE runs at exactly 30 frames/s, so the code's time is the playback time
    std::optional<double> discTimeSeconds() const override { return playbackTimeSeconds(); }
    double discTimeResolutionSeconds() const override { return 1.0 / 30; }
    std::optional<int> chapter() const override { return isProgramme() ? std::make_optional(chapterNumber()) : std::nullopt; }
    // The frame address is all a MUSE disc carries, CLV like CAV: the time of
    // a CLV disc is counted from it, and either can be searched for
    std::optional<int> frameNumber() const override;
    std::optional<bool> isClv() const override { return df(); }
    bool isLeadIn() const override { return trackType() == eLeadIn || pf(); }
    bool isLeadOut() const override { return trackType() == eLeadOut; }
    // ST: the player may switch to a still here, by the standard's annex C
    // (optional for players).  No disc at hand sets it (checked 2026-12-11).
    bool pictureStop() const override { return isProgramme() && (m_fadr2 & 0x80000); }

    // What the lead-in says about the side: its chapter count (TCN) and the
    // programme's last frame number (LFN); unset on the other tracks
    [[nodiscard]] std::optional<int> chapterCount() const { return trackType() == eLeadIn ? std::make_optional(m_cadr & 0x7f) : std::nullopt; }
    [[nodiscard]] std::optional<int> lastFrameNumber() const { return trackType() == eLeadIn ? std::make_optional(m_fadr2 & 0x3ffff) : std::nullopt; }
    // The frame within the chapter or the lead-out (CFN)
    [[nodiscard]] std::optional<int> frameInChapter() const { return trackType() == eLeadIn ? std::nullopt : std::make_optional(m_fadr2 & 0x3ffff); }
    // TA: the disc carries a table of contents (in the lead-in's PF frames)
    [[nodiscard]] bool hasToc() const { return m_mode & 0x02; }
    // SD: the side the frame is on, 1 or 2, as the table of contents numbers them
    [[nodiscard]] int side() const { return (m_mode & 0x10) ? 2 : 1; }

private:
    enum TrackType { eLeadIn = 0, eProgramme = 1, eLeadOut = 3 };

    int m_mode;
    int m_cadr;
    int m_fadr1;
    int m_fadr2;

    [[nodiscard]] bool pf() const { return m_mode & 0x80; } // true if part of TOC (lead-in)
    [[nodiscard]] bool sz() const { return m_mode & 0x40; } // true if 20 cm disc
    [[nodiscard]] bool df() const { return m_mode & 0x20; } // true if CLV
    [[nodiscard]] int trackType() const { return (m_fadr1 >> 17) & 3; }
    [[nodiscard]] bool isProgramme() const { return trackType() == eProgramme && !pf(); }
    [[nodiscard]] int chapterNumber() const { return m_cadr & 0x7f; }
    [[nodiscard]] int frame() const { return m_fadr1 & 0x1ffff; }
};

#endif //MUSECPP_DISCCODE_H
