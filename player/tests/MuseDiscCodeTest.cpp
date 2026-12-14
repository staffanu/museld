// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

// The MUSE disc code as the display and the position search read it: a frame
// address on CAV and CLV discs alike, the time of a CLV disc counted from it;
// the track type of FADR1 telling the lead-in and lead-out from the
// programme, and the lead-in announcing the side.  The lead-in, programme
// and lead-out words are those measured on the Sony test disc (2026-12-11).

#include <catch2/catch_test_macros.hpp>
#include "muse/DiscCode.h"

namespace {
const int c_clv = 0x20, c_toc = 0x80, c_has_toc = 0x02;
const int c_lead_in = 0 << 17, c_programme = 1 << 17, c_lead_out = 3 << 17;
}

TEST_CASE("A MUSE CLV disc shows its time beside the frame, and can be searched by either", "[DiscCode]") {
    const DiscCode code(c_clv, 7, c_programme | 18001, 0); // ten minutes in
    REQUIRE(code.asStrings() == std::vector<std::string>{"MUSE 30 cm CLV", "Chapter 7 Time 0:10:00 Frame 18001"});
    REQUIRE(code.isClv() == true);
    REQUIRE(code.discTimeSeconds() == 600.0);
    REQUIRE(code.frameNumber() == 18001);
    REQUIRE(code.chapter() == 7);
    REQUIRE(!code.isLeadIn());
    REQUIRE(!code.isLeadOut());
    REQUIRE(DiscCode(c_clv, 12, c_programme | (1 + 30 * 3723 + 29), 0).asStrings()[1] == "Chapter 12 Time 1:02:03 Frame 111720");
}

TEST_CASE("A MUSE CAV disc shows its frame only", "[DiscCode]") {
    const DiscCode code(c_has_toc, 3, c_programme | 3485, 1200);
    REQUIRE(code.asStrings() == std::vector<std::string>{"MUSE 30 cm CAV", "Chapter 3 Frame 3485"});
    REQUIRE(code.isClv() == false);
    REQUIRE(code.frameNumber() == 3485);
    REQUIRE(code.frameInChapter() == 1200);
    REQUIRE(code.hasToc());
    REQUIRE(code.side() == 1);
    REQUIRE(DiscCode(c_has_toc | 0x10, 3, c_programme | 3485, 1200).side() == 2);
    REQUIRE(!code.pictureStop());
    REQUIRE(DiscCode(c_has_toc, 3, c_programme | 3485, 0x80000).asStrings()[1] == "Chapter 3 Frame 3485 Stop");
    REQUIRE(DiscCode(c_has_toc, 3, c_programme | 3485, 0x80000).pictureStop());
}

TEST_CASE("The lead-in announces the side and has no time, chapter or frame to search for", "[DiscCode]") {
    const DiscCode lead_in(0, 18, c_lead_in | 131062, 42239); // ten frames before the programme
    REQUIRE(lead_in.asStrings() == std::vector<std::string>{"MUSE 30 cm CAV", "Lead-in: 18 chapters, last frame 42239"});
    REQUIRE(lead_in.isLeadIn());
    REQUIRE(!lead_in.isLeadOut());
    REQUIRE(!lead_in.discTimeSeconds());
    REQUIRE(!lead_in.frameNumber());
    REQUIRE(!lead_in.chapter());
    REQUIRE(lead_in.chapterCount() == 18);
    REQUIRE(lead_in.lastFrameNumber() == 42239);
    REQUIRE(!lead_in.pictureStop()); // DM sits in ST's place there
    const DiscCode toc(c_clv | c_toc, 0, c_lead_in | 500, 0);
    REQUIRE(toc.asStrings()[0] == "MUSE TOC 30 cm CLV");
    REQUIRE(toc.isLeadIn());
    REQUIRE(!toc.frameNumber());
    REQUIRE(!toc.chapter());
}

TEST_CASE("The lead-out counts its frames on, with no time, chapter or frame to search for", "[DiscCode]") {
    const DiscCode lead_out(0, 0, c_lead_out | 42240, 0);
    REQUIRE(lead_out.asStrings()[1] == "Lead-out Frame 42240");
    REQUIRE(lead_out.isLeadOut());
    REQUIRE(!lead_out.isLeadIn());
    REQUIRE(!lead_out.discTimeSeconds());
    REQUIRE(!lead_out.frameNumber());
    REQUIRE(!lead_out.chapter());
    REQUIRE(!lead_out.chapterCount());
    REQUIRE(lead_out.frameInChapter() == 0);
}
