// Copyright 2024-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <catch2/catch_all.hpp>
#include <algorithm>
#include <iostream>
#include "bch/BchDecoder.h"

void printData(std::vector<int> const &data) {
    for (int i : data) {
        std::cout << i << " ";
    }
    std::cout << std::endl;
}

TEST_CASE("BCH corrects errors") {
    for (int no_errors = 1; no_errors <= 2; no_errors++) {

        BchDecoder decoder(82, 137, true);

        std::vector<int> data(82);
        for (int i = 0; i < no_errors; i++)
            data[11 + i * 5] = 1;

        decoder.decode(data.data());
//        printData(data);
//        Logger log(Logger::c_log_all);
//        decoder.printStatistics(log, "");

        REQUIRE(std::all_of(data.cbegin(), data.cend(), [](int b) -> bool { return b == 0; }));
    }
}

// A systematic codeword of the shortened cyclic code with generator g over
// the message bits (msb first): message << deg g, plus the remainder
static std::vector<int> encode(std::vector<int> const &message, unsigned generator, int n) {
    int deg = 0;
    while (generator >> (deg + 1)) deg++;
    std::vector<int> word(n, 0);
    REQUIRE((int)message.size() + deg == n);
    std::copy(message.begin(), message.end(), word.begin());
    unsigned rem = 0;
    for (int i = 0; i < n; i++) {
        const int out = (rem >> (deg - 1)) & 1;
        rem = ((rem << 1) | (i < (int)message.size() ? message[i] : 0)) & ((1u << deg) - 1);
        if (out) rem ^= generator & ((1u << deg) - 1);
    }
    for (int i = 0; i < deg; i++)
        word[message.size() + i] = (rem >> (deg - 1 - i)) & 1;
    return word;
}

// The MUSE audio row codes over GF(2^7) with x^7+x^3+1: the broadcast
// standard's (82,74) SEC-DED, generator (x^7+x^3+1)(x+1) (ITU-R BO.786),
// and the Hi-Vision LD standard's (82,67) DEC-TED, generator
// (x^7+x^3+1)(x^7+x^3+x^2+x+1)(x+1) (EIAJ CP-3303).  The disc code is a
// subcode of the broadcast one, so the broadcast decoder reads a disc row
// too, correcting one error where the disc decoder corrects two.
TEST_CASE("BCH row codes of the MUSE audio") {
    const unsigned g_broadcast = 0b110011011, g_disc = 0b1100010110011001;
    std::vector<int> message(74), message_disc(67);
    for (size_t i = 0; i < message.size(); i++) message[i] = (i * 7 + 3) % 5 < 2;
    for (size_t i = 0; i < message_disc.size(); i++) message_disc[i] = (i * 11 + 1) % 3 == 0;
    const auto broadcast_word = encode(message, g_broadcast, 82);
    const auto disc_word = encode(message_disc, g_disc, 82);

    BchDecoder sec(82, 137, false), dec(82, 137, true);

    SECTION("clean words pass") {
        auto w = broadcast_word;
        REQUIRE(sec.decode(w.data()));
        REQUIRE(w == broadcast_word);
        w = disc_word;
        REQUIRE(dec.decode(w.data()));
        REQUIRE(w == disc_word);
        REQUIRE(sec.decode(w.data())); // a disc row is a broadcast codeword too
        REQUIRE(w == disc_word);
    }
    SECTION("one error is corrected by both") {
        for (int pos : {0, 40, 81}) {
            auto w = broadcast_word; w[pos] ^= 1;
            REQUIRE(sec.decode(w.data()));
            REQUIRE(w == broadcast_word);
            w = disc_word; w[pos] ^= 1;
            REQUIRE(dec.decode(w.data()));
            REQUIRE(w == disc_word);
            w = disc_word; w[pos] ^= 1;
            REQUIRE(sec.decode(w.data()));
            REQUIRE(w == disc_word);
        }
    }
    SECTION("two errors: detected by the broadcast decoder, corrected by the disc one") {
        auto w = broadcast_word; w[5] ^= 1; w[60] ^= 1;
        REQUIRE_FALSE(sec.decode(w.data()));
        w = disc_word; w[5] ^= 1; w[60] ^= 1;
        REQUIRE(dec.decode(w.data()));
        REQUIRE(w == disc_word);
        w = disc_word; w[5] ^= 1; w[60] ^= 1;
        REQUIRE_FALSE(sec.decode(w.data()));
    }
}
