// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "DiscToc.h"
#include <algorithm>
#include <format>

void DiscToc::addLine(int line, int mode, int cimfo, int fimfo, int edata) {
    (void)line;
    (void)edata;
    m_lines_read++;
    const int idx = (mode >> 5) & 3;
    const int side = (mode & 0x10) ? 2 : 1;
    if (mode & 0x08)
        m_extended_data = true;
    Side &s = m_sides[side - 1];
    switch (idx) {
        case 1:
            s.first_chapter = cimfo;
            break;
        case 2:
            s.last_chapter = cimfo;
            s.last_frame = fimfo;
            break;
        case 3:
            if (std::ranges::none_of(m_chapters, [&](const Chapter &c) { return c.side == side && c.number == cimfo; }))
                m_chapters.push_back({side, cimfo, fimfo});
            break;
        default:
            break;
    }
}

bool DiscToc::complete() const {
    for (int side = 1; side <= 2; side++) {
        const Side &s = m_sides[side - 1];
        if (side == 1 && !s.exists())
            return false;
        if (!s.exists())
            continue;
        if (!s.first_chapter || !s.last_chapter)
            return false;
        for (int chapter = *s.first_chapter; chapter <= *s.last_chapter; chapter++)
            if (!chapterStartFrame(side, chapter))
                return false;
    }
    return true;
}

std::optional<int> DiscToc::chapterStartFrame(int side, int chapter) const {
    for (const Chapter &c : m_chapters)
        if (c.side == side && c.number == chapter)
            return c.start_frame;
    return std::nullopt;
}

std::vector<std::string> DiscToc::asStrings() const {
    std::vector<std::string> out;
    std::string sides;
    for (int side = 1; side <= 2; side++) {
        const Side &s = m_sides[side - 1];
        if (!s.exists())
            continue;
        sides += std::format("{}side {}: chapters {}-{}, last frame {}", sides.empty() ? "" : "; ", side,
                             s.first_chapter ? std::to_string(*s.first_chapter) : "?",
                             s.last_chapter ? std::to_string(*s.last_chapter) : "?", *s.last_frame);
    }
    out.push_back(std::format("TOC ({} of 128 lines{}): {}", m_lines_read, complete() ? "" : ", incomplete",
                              sides.empty() ? "no side" : sides));
    for (int side = 1; side <= 2; side++) {
        std::string starts;
        for (const Chapter &c : m_chapters)
            if (c.side == side)
                starts += std::format("{}{} at {}", starts.empty() ? "" : ", ", c.number, c.start_frame);
        if (!starts.empty())
            out.push_back(std::format("side {} chapter starts: {}", side, starts));
    }
    return out;
}
