// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

// The MUSE table of contents as the lead-in's frames carry it: the words
// here are the Sony test disc's (one side, chapters 0-17) and A River Runs
// Through It's (two sides, a chapter running over the side change), as read
// from the captures on 2026-12-11.

#include <catch2/catch_test_macros.hpp>
#include "muse/DiscToc.h"

namespace {
const int c_first = 0b10100000, c_last = 0b11000000, c_chapter = 0b11100000, c_side2 = 0b00010000;
}

TEST_CASE("The Sony test disc's TOC: one side, every chapter's start", "[DiscToc]") {
    DiscToc toc;
    toc.addLine(1, c_first, 0, 273, 0);
    toc.addLine(2, c_first | c_side2, 0, 0, 0);
    toc.addLine(3, c_last, 17, 42239, 0);
    toc.addLine(4, c_last | c_side2, 0, 0, 0);
    const int starts[] = {0, 235, 1586, 1768, 5903, 8605, 10643, 12833, 13317, 16396, 19976, 23568, 28870, 29500, 34300, 34750, 36920, 40383};
    for (int chapter = 0; chapter <= 17; chapter++)
        toc.addLine(5 + chapter, c_chapter, chapter, starts[chapter], 0);
    for (int line = 23; line <= 128; line++)
        toc.addLine(line, 0b10000000, 0, 0, 0);
    REQUIRE(toc.linesRead() == 128);
    REQUIRE(toc.complete());
    REQUIRE(toc.side(1).exists());
    REQUIRE(!toc.side(2).exists());
    REQUIRE(toc.side(1).first_chapter == 0);
    REQUIRE(toc.side(1).last_chapter == 17);
    REQUIRE(toc.side(1).last_frame == 42239);
    REQUIRE(toc.chapters().size() == 18);
    REQUIRE(toc.chapterStartFrame(1, 8) == 13317);
    REQUIRE(!toc.chapterStartFrame(1, 18));
    REQUIRE(!toc.chapterStartFrame(2, 0));
    REQUIRE(!toc.hasExtendedData());
    const auto strings = toc.asStrings();
    REQUIRE(strings.size() == 2);
    REQUIRE(strings[0] == "TOC (128 of 128 lines): side 1: chapters 0-17, last frame 42239");
    REQUIRE(strings[1].starts_with("side 1 chapter starts: 0 at 0, 1 at 235, 2 at 1586"));
}

TEST_CASE("A two-sided TOC lists both sides, and is incomplete while a chapter start is missing", "[DiscToc]") {
    DiscToc toc;
    toc.addLine(1, c_first, 0, 305, 0);
    toc.addLine(2, c_first | c_side2, 20, 306, 0);
    toc.addLine(3, c_last, 20, 75749, 0);
    toc.addLine(4, c_last | c_side2, 38, 82379, 0);
    for (int chapter = 0; chapter <= 20; chapter++)
        toc.addLine(5 + chapter, c_chapter, chapter, chapter * 3000, 0);
    toc.addLine(26, c_chapter | c_side2, 20, 0, 0);
    for (int chapter = 21; chapter <= 38; chapter++)
        if (chapter != 30) // a line lost to a dropout
            toc.addLine(6 + chapter, c_chapter | c_side2, chapter, 61 + (chapter - 21) * 4000, 0);
    REQUIRE(toc.side(2).exists());
    REQUIRE(toc.side(2).first_chapter == 20);
    REQUIRE(toc.side(2).last_chapter == 38);
    REQUIRE(toc.chapterStartFrame(1, 20) == 60000);
    REQUIRE(toc.chapterStartFrame(2, 20) == 0);
    REQUIRE(toc.chapterStartFrame(2, 21) == 61);
    REQUIRE(!toc.complete());
    REQUIRE(toc.asStrings()[0] == "TOC (43 of 128 lines, incomplete): side 1: chapters 0-20, last frame 75749; side 2: chapters 20-38, last frame 82379");
    toc.addLine(36, c_chapter | c_side2, 30, 61 + 9 * 4000, 0); // the next block has it
    REQUIRE(toc.complete());
    REQUIRE(toc.asStrings().size() == 3);
}

TEST_CASE("A TOC with nothing read is not complete", "[DiscToc]") {
    DiscToc toc;
    REQUIRE(!toc.complete());
    REQUIRE(toc.asStrings()[0] == "TOC (0 of 128 lines, incomplete): no side");
}

TEST_CASE("A partial read of the same lead-in agrees with the table, another disc's does not", "[DiscToc]") {
    DiscToc sony, partial, other;
    sony.addLine(3, c_last, 17, 42239, 0);
    sony.addLine(4, c_last | c_side2, 0, 0, 0); // no side 2
    sony.addLine(5, c_chapter, 0, 0, 0);
    sony.addLine(6, c_chapter, 1, 235, 0);
    partial.addLine(6, c_chapter, 1, 235, 0); // lines 3 and 5 lost
    REQUIRE(partial.agreesWith(sony));
    REQUIRE(sony.agreesWith(partial));
    REQUIRE(DiscToc().agreesWith(sony));
    other.addLine(3, c_last, 20, 75749, 0);
    REQUIRE(!other.agreesWith(sony));
    other = DiscToc();
    other.addLine(6, c_chapter, 1, 3000, 0);
    REQUIRE(!other.agreesWith(sony));
    other = DiscToc();
    other.addLine(4, c_last | c_side2, 38, 82379, 0); // a side the one-sided table says there is not
    REQUIRE(!other.agreesWith(sony));
}

TEST_CASE("A programme frame fits the table when it lies within its chapter on a side the table has", "[DiscToc]") {
    DiscToc toc;
    toc.addLine(1, c_first, 0, 273, 0);
    toc.addLine(3, c_last, 17, 42239, 0);
    toc.addLine(5, c_chapter, 0, 0, 0);
    toc.addLine(6, c_chapter, 1, 235, 0);
    toc.addLine(7, c_chapter, 2, 1586, 0);
    toc.addLine(22, c_chapter, 17, 40383, 0);
    REQUIRE(toc.fitsFrame(1, 1, 235));
    REQUIRE(toc.fitsFrame(1, 1, 1585));
    REQUIRE(!toc.fitsFrame(1, 1, 1586));
    REQUIRE(!toc.fitsFrame(1, 1, 234));
    REQUIRE(toc.fitsFrame(1, 2, 1586));
    REQUIRE(toc.fitsFrame(1, 2, 30000)); // chapter 3's start is not known: nothing ends chapter 2
    REQUIRE(toc.fitsFrame(1, 9, 20000)); // chapter 9's start is not known either
    REQUIRE(toc.fitsFrame(1, 17, 42239));
    REQUIRE(!toc.fitsFrame(1, 17, 42240)); // past the side's last frame
    REQUIRE(!toc.fitsFrame(1, 18, 42000)); // past the side's last chapter
    REQUIRE(!toc.fitsFrame(2, 1, 235));    // a side the table does not have
    REQUIRE(!DiscToc().fitsFrame(1, 0, 0));
}
