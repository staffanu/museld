// Copyright 2024-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "DiscCode.h"
#include <format>

DiscCode::DiscCode(int mode, int cadr, int fadr1, int fadr2) :
        DiscInfo(),
        m_mode(mode),
        m_cadr(cadr),
        m_fadr1(fadr1),
        m_fadr2(fadr2) {
}

std::vector<std::string> DiscCode::asStrings() const {
    std::string disc_code_string1 =
        std::format("MUSE {}{} {}", pf() ? "TOC " : "", sz() ? "20 cm" : "30 cm", df() ? "CLV" : "CAV");
    std::string disc_code_string2;
    if (isLeadIn()) {
        // The lead-in's tail announces the side; its frames count up to the
        // programme's frame 0 (all ones on the last one)
        disc_code_string2 = std::format("Lead-in: {} chapters, last frame {}", *chapterCount(), *lastFrameNumber());
    } else if (isLeadOut()) {
        disc_code_string2 = std::format("Lead-out Frame {}", frame());
    } else {
        // A CLV disc is navigated by time, which the code does not carry: it is
        // shown as counted from the frame address, beside the frame
        disc_code_string2 = std::format("Chapter {} ", chapterNumber());
        if (const auto time = playbackTimeSeconds(); time && df()) {
            const int s = (int)*time;
            disc_code_string2 += std::format("Time {}:{:02}:{:02} ", s / 3600, s % 3600 / 60, s % 60);
        }
        disc_code_string2 += std::format("Frame {}", frame());
        if (pictureStop())
            disc_code_string2 += " Stop";
    }
    return {disc_code_string1, disc_code_string2};
}

std::optional<int> DiscCode::frameNumber() const {
    if (!playbackTimeSeconds())
        return std::nullopt;
    return frame();
}

std::optional<double> DiscCode::playbackTimeSeconds() const {
    // MUSE is 60 fields/30 progressive frames per second.  The programme's
    // frames count from 0; the lead-in and the lead-out have no playback
    // time (the lead-in's frames count up to 0 from below, all ones on its
    // last frame).
    if (!isProgramme()) return std::nullopt;
    const int f = frame();
    if (f <= 0) return std::nullopt;
    return (f - 1) / 30.0;
}
