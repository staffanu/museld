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

bool DiscToc::agreesWith(const DiscToc &other) const {
    const auto same = [](const std::optional<int> &a, const std::optional<int> &b) { return !a || !b || *a == *b; };
    for (int side = 0; side < 2; side++) {
        const Side &a = m_sides[side], &b = other.m_sides[side];
        if (!same(a.first_chapter, b.first_chapter) || !same(a.last_chapter, b.last_chapter) || !same(a.last_frame, b.last_frame))
            return false;
    }
    for (const Chapter &c : m_chapters)
        if (!same(c.start_frame, other.chapterStartFrame(c.side, c.number)))
            return false;
    return true;
}

bool DiscToc::fitsFrame(int side, int chapter, int frame) const {
    if (side < 1 || side > 2)
        return false;
    const Side &s = m_sides[side - 1];
    if (!s.exists() || frame > *s.last_frame)
        return false;
    if ((s.first_chapter && chapter < *s.first_chapter) || (s.last_chapter && chapter > *s.last_chapter))
        return false;
    const auto start = chapterStartFrame(side, chapter);
    if (!start)
        return true; // not known: nothing to contradict
    if (frame < *start)
        return false;
    // The next chapter's start on the side, if the table has it, ends this one
    std::optional<int> next;
    for (const Chapter &c : m_chapters)
        if (c.side == side && c.start_frame > *start && (!next || c.start_frame < *next))
            next = c.start_frame;
    return !next || frame < *next;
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
