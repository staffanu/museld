// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "SubcodeDecoder.h"
#include <algorithm>
#include <format>

namespace {

bool bcdDigits(uint8_t b, int &out) {
    const int hi = b >> 4, lo = b & 15;
    out = hi * 10 + lo;
    return hi <= 9 && lo <= 9;
}

int bcd(uint8_t b) {
    int v;
    bcdDigits(b, v);
    return v;
}

SubcodeDecoder::Time bcdTime(const uint8_t *p) {
    return {bcd(p[0]), bcd(p[1]), bcd(p[2])};
}

bool bcdTimeValid(const uint8_t *p) {
    int v;
    return bcdDigits(p[0], v) && bcdDigits(p[1], v) && bcdDigits(p[2], v);
}

// The CRC-16 of IEC 60908 (x^16 + x^12 + x^5 + 1), as used by the Q channel
// and the CD-TEXT packs: the stored remainder is inverted
uint16_t crc16(const uint8_t *bytes, int count) {
    uint16_t crc = 0;
    for (int i = 0; i < count; i++) {
        crc ^= (uint16_t)(bytes[i] << 8);
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

std::string hex(const uint8_t *p, int count) {
    std::string s;
    for (int i = 0; i < count; i++)
        s += std::format("{}{:02x}", i ? " " : "", p[i]);
    return s;
}

} // namespace

std::string SubcodeDecoder::Time::str() const {
    return std::format("{:02d}:{:02d}:{:02d}", min, sec, frame);
}

bool SubcodeDecoder::QFrame::isEmpty() const {
    if (control != 0 || adr != 1)
        return false;
    for (uint8_t b : data)
        if (b)
            return false;
    return true;
}

int SubcodeDecoder::QFrame::track() const {
    int v;
    return bcdDigits(data[0], v) ? v : data[0];
}

int SubcodeDecoder::QFrame::index() const {
    return bcd(data[1]);
}

SubcodeDecoder::Time SubcodeDecoder::QFrame::time() const {
    return bcdTime(&data[2]);
}

SubcodeDecoder::Time SubcodeDecoder::QFrame::absoluteTime() const {
    return bcdTime(&data[6]);
}

std::string SubcodeDecoder::QFrame::catalogueNumber() const {
    std::string s;
    for (int i = 0; i < 13; i++)
        s += (char)('0' + ((i % 2 == 0 ? data[i / 2] >> 4 : data[i / 2]) & 15));
    return s;
}

std::string SubcodeDecoder::QFrame::isrc() const {
    // Five 6-bit characters in the first 30 bits (the code is the character
    // less 0x30: digits 0-9, letters 17-42), two zero bits, then seven BCD
    // digits in the next seven nibbles
    std::string s;
    const uint32_t bits = (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 | (uint32_t)data[2] << 8 | data[3];
    for (int i = 0; i < 5; i++)
        s += (char)(0x30 + ((bits >> (26 - 6 * i)) & 0x3f));
    for (int i = 0; i < 7; i++)
        s += (char)('0' + ((i % 2 == 0 ? data[4 + i / 2] >> 4 : data[4 + i / 2]) & 15));
    return s;
}

std::string SubcodeDecoder::controlStr(int control) {
    return std::format("{}{} {} {}", (control & 4) ? "data" : "audio", (control & 4) ? "" : (control & 8) ? " 4ch" : " 2ch",
                       (control & 1) ? "pre-emphasis" : "no-emphasis", (control & 2) ? "copy-permitted" : "copy-prohibited");
}

std::string SubcodeDecoder::QFrame::str() const {
    std::string s = std::format("{}ctrl {:04b} ({}) adr {} ", pause ? "P " : "", control, controlStr(control), adr);
    switch (adr) {
        case 1:
        case 4: {
            const char *unit = adr == 4 ? "chapter" : "track";
            if (isLeadIn()) {
                s += std::format("lead-in time {} point {:02x} ", time().str(), point());
                if (point() == 0xA0)
                    s += std::format("first {} {:02d} disc type {:02x}", unit, bcd(data[6]), data[7]);
                else if (point() == 0xA1)
                    s += std::format("last {} {:02d}", unit, bcd(data[6]));
                else if (point() == 0xA2)
                    s += std::format("lead-out at {}", absoluteTime().str());
                else if (point() < 0xA0)
                    s += std::format("{} {:02d} at {}", unit, bcd((uint8_t)point()), absoluteTime().str());
                else
                    s += std::format("data {}", hex(&data[6], 3));
            } else if (isLeadOut())
                s += std::format("lead-out index {:02d} time {} abs {}", index(), time().str(), absoluteTime().str());
            else
                s += std::format("{} {:02d} index {:02d} time {} abs {}", unit, track(), index(), time().str(), absoluteTime().str());
            if (!bcd_valid)
                s += " (bad BCD)";
            break;
        }
        case 2:
            s += std::format("catalogue {} aframe {:02d}", catalogueNumber(), bcd(data[8]));
            break;
        case 3:
            s += std::format("isrc {} aframe {:02d}", isrc(), bcd(data[8]));
            break;
        default:
            s += std::format("data {}", hex(data.data(), 9));
            break;
    }
    return s;
}

bool SubcodeDecoder::Toc::complete() const {
    if (!first_track || !last_track || !lead_out)
        return false;
    for (int t = *first_track; t <= *last_track; t++)
        if (!tracks.contains(t))
            return false;
    return true;
}

SubcodeDecoder::SubcodeDecoder() : m_rw_parity(24, 20, 0, RS_C2, false) {}

void SubcodeDecoder::dump(const std::string &line) {
    if (m_dump)
        fprintf(m_dump, "%s\n", line.c_str());
}

void SubcodeDecoder::addBlock(const std::array<uint8_t, 96> &symbols, int64_t efm_frame, const std::array<bool, 96> &erased) {
    m_blocks++;
    int p_bits = 0;
    for (uint8_t s : symbols)
        if (s & 0x80)
            p_bits++;
    handleQ(symbols, p_bits > 48, efm_frame);
    handleRw(symbols, efm_frame, erased);
    if (m_observer)
        m_observer(efm_frame);
}

void SubcodeDecoder::handleQ(const std::array<uint8_t, 96> &symbols, bool pause, int64_t efm_frame) {
    uint8_t q[12] = {};
    for (int i = 0; i < 96; i++)
        if (symbols[i] & 0x40)
            q[i / 8] |= (uint8_t)(0x80 >> (i % 8));
    if (crc16(q, 10) != (uint16_t)~((q[10] << 8) | q[11])) {
        m_q_crc_failures++;
        return;
    }
    m_q_frames++;
    QFrame f;
    f.efm_frame = efm_frame;
    f.pause = pause;
    f.control = q[0] >> 4;
    f.adr = q[0] & 15;
    for (int i = 0; i < 9; i++)
        f.data[i] = q[1 + i];
    if (f.isEmpty()) {
        m_q_empty++;
        m_last_q = f;
        dump(std::format("{:9.3f} Q empty", efm_frame / 7350.0));
        return;
    }
    m_adr_counts[f.adr]++;
    m_control_counts[f.control]++;

    switch (f.adr) {
        case 1:
        case 4:
            if (f.isLeadIn()) {
                f.bcd_valid = bcdTimeValid(&f.data[2]);
                const int point = f.point();
                if (point == 0xA0) {
                    m_toc.first_track = bcd(f.data[6]);
                    m_toc.disc_type = f.data[7];
                } else if (point == 0xA1)
                    m_toc.last_track = bcd(f.data[6]);
                else if (point == 0xA2)
                    m_toc.lead_out = f.absoluteTime();
                else if (point == 0) {
                    // not a point: a lead-in frame with nothing in it
                } else if (point < 0xA0 && bcdTimeValid(&f.data[6])) {
                    int t;
                    if (bcdDigits((uint8_t)point, t))
                        m_toc.tracks[t] = {f.absoluteTime(), f.control};
                    else
                        f.bcd_valid = false;
                } else {
                    std::array<uint8_t, 7> raw{};
                    for (int i = 0; i < 7; i++)
                        raw[i] = f.data[2 + i];
                    m_toc.other[point] = raw;
                }
            } else {
                int v;
                f.bcd_valid = (f.isLeadOut() || bcdDigits(f.data[0], v)) && bcdDigits(f.data[1], v) &&
                              bcdTimeValid(&f.data[2]) && bcdTimeValid(&f.data[6]);
                if (f.bcd_valid) {
                    const int key = f.isLeadOut() ? 0xAA : f.track();
                    if (f.adr == 1)
                        m_current_track = key;
                    auto it = m_tracks.find(key);
                    if (it == m_tracks.end())
                        m_tracks[key] = {f.absoluteTime(), f.absoluteTime(), f.index(), f.index(), f.control, 1};
                    else {
                        TrackSeen &t = it->second;
                        if (f.absoluteTime().frames() < t.first_abs.frames())
                            t.first_abs = f.absoluteTime();
                        if (f.absoluteTime().frames() > t.last_abs.frames())
                            t.last_abs = f.absoluteTime();
                        t.first_index = std::min(t.first_index, f.index());
                        t.last_index = std::max(t.last_index, f.index());
                        t.control = f.control;
                        t.frames++;
                    }
                }
            }
            break;
        case 2:
            m_catalogue = f.catalogueNumber();
            break;
        case 3:
            if (m_current_track && *m_current_track != 0xAA)
                m_isrc[*m_current_track] = f.isrc();
            break;
        default:
            break;
    }
    m_last_q = f;
    dump(std::format("{:9.3f} Q {}", efm_frame / 7350.0, f.str()));
}

void SubcodeDecoder::handleRw(const std::array<uint8_t, 96> &symbols, int64_t efm_frame, const std::array<bool, 96> &erased) {
    // A gap in the blocks (the EFM decoder re-framing) breaks the interleave
    if (m_rw_last_frame >= 0 && efm_frame != m_rw_last_frame + 98)
        m_rw_received.clear();
    m_rw_last_frame = efm_frame;
    for (int pack = 0; pack < 4; pack++) {
        RawPack raw{};
        for (int i = 0; i < 24; i++) {
            raw.symbols[i] = symbols[24 * pack + i] & 0x3f;
            raw.erased[i] = erased[24 * pack + i];
        }
        // A CD-TEXT pack is not interleaved: it comes whole in its own
        // 24 symbols, with its CRC in place of the parity (found on the
        // first CD with CD-TEXT, whose packs all failed the CRC until the
        // deinterleave left them alone).  Symbol 0 is never moved by the
        // interleave, so its mode tells the two apart either way
        if (raw.symbols[0] >> 3 == 4) {
            m_rw_received.clear();
            handlePack(raw.symbols.data(), raw.erased.data(), efm_frame);
            continue;
        }
        m_rw_received.push_back(raw);
        if (m_rw_received.size() < 8)
            continue;
        // The pack whose last symbols arrived now: symbol i from the pack
        // received i mod 8 after its first, then the three swaps undone
        const size_t first = m_rw_received.size() - 8;
        uint8_t p[24];
        bool e[24];
        for (int i = 0; i < 24; i++) {
            p[i] = m_rw_received[first + i % 8].symbols[i];
            e[i] = m_rw_received[first + i % 8].erased[i];
        }
        for (const auto [a, b] : {std::pair{1, 18}, std::pair{2, 5}, std::pair{3, 23}}) {
            std::swap(p[a], p[b]);
            std::swap(e[a], e[b]);
        }
        handlePack(p, e, efm_frame);
        if (m_rw_received.size() > 64)
            m_rw_received.erase(m_rw_received.begin(), m_rw_received.end() - 8);
    }
}

void SubcodeDecoder::handlePack(const uint8_t received[24], const bool erased[24], int64_t efm_frame) {
    uint8_t p[24];
    {
        // Some discs leave the unused channels at one rather than zero; a
        // pack of ones with a few symbols misread is still one of those
        bool any_erased = false;
        int ones = 0;
        for (int i = 0; i < 24; i++) {
            any_erased |= erased[i];
            ones += (received[i] & 0x3f) == 0x3f;
        }
        if ((received[0] & 0x3f) == 0x3f && ones >= 20) {
            m_rw_ones++;
            return;
        }
        // A CD-TEXT pack is 18 bytes in the 24 symbols with its own CRC, no
        // room for the parity; every other pack carries the P parity, which
        // corrects an error or up to three erasures (the symbols the EFM
        // decoder could not read) and refuses the rest
        if ((received[0] & 0x3f) >> 3 == 4) {
            if (any_erased) {
                m_rw_erased++;
                return;
            }
            std::copy_n(received, 24, p);
        } else {
            std::vector<ByteWithErasureFlag> word(24);
            for (int i = 0; i < 24; i++)
                word[i] = ByteWithErasureFlag(received[i] & 0x3f, erased[i]);
            m_rw_parity.decode(word);
            bool changed = false;
            for (int i = 0; i < 24; i++) {
                if (word[i].isErased()) {
                    m_rw_uncorrectable++;
                    return;
                }
                changed |= word[i].byteValue() != (received[i] & 0x3f);
                p[i] = word[i].byteValue();
            }
            m_rw_corrected += changed;
        }
        const int first = p[0] & 0x3f;
        const int mode = first >> 3, item = first & 7;
        m_rw_modes[mode]++;
        switch (mode) {
            case 0: // zero
                break;
            case 1: { // graphics: line graphics (item 0), CD+G (1), CD+EG (2)
                const int instruction = p[1] & 0x3f;
                m_graphics.packs++;
                if (item == 0)
                    m_graphics.line_graphics++;
                else {
                    m_graphics.by_instruction[instruction]++;
                    const uint64_t version = m_screen.version();
                    if (!m_screen.applyPack(p))
                        m_graphics.refused++;
                    else if (m_screen.version() != version)
                        m_graphics.last_change_frame = efm_frame;
                }
                if (m_dump) {
                    std::string data;
                    for (int i = 0; i < 24; i++)
                        data += std::format("{}{:02x}", i > 0 ? " " : "", p[i] & 0x3f);
                    dump(std::format("{:9.3f} RW graphics item {} instruction {} symbols {}", efm_frame / 7350.0, item,
                                     instruction, data));
                }
                break;
            }
            case 4: { // CD-TEXT: 18 bytes bit-packed into the 24 symbols
                uint8_t bytes[18] = {};
                for (int i = 0; i < 24; i++) {
                    const int v = p[i] & 0x3f;
                    for (int b = 0; b < 6; b++)
                        if (v & (0x20 >> b)) {
                            const int bit = 6 * i + b;
                            bytes[bit / 8] |= (uint8_t)(0x80 >> (bit % 8));
                        }
                }
                m_text_packs++;
                if (crc16(bytes, 16) != (uint16_t)~((bytes[16] << 8) | bytes[17])) {
                    m_text_crc_failures++;
                    break;
                }
                handleTextPack(bytes);
                if (m_dump) {
                    std::string text;
                    for (int i = 4; i < 16; i++)
                        text += bytes[i] >= 0x20 && bytes[i] < 0x7f ? (char)bytes[i] : '.';
                    dump(std::format("{:9.3f} RW text type {:02x} ({}) track {} seq {} block {} pos {} \"{}\"",
                                     efm_frame / 7350.0, bytes[0], cdTextTypeName(bytes[0]), bytes[1] & 0x7f, bytes[2],
                                     (bytes[3] >> 4) & 7, bytes[3] & 15, text));
                }
                break;
            }
            default: // MIDI (2), user (3), reserved
                if (m_dump)
                    dump(std::format("{:9.3f} RW mode {} item {} data {}", efm_frame / 7350.0, mode, item,
                                     [&] {
                                         std::string s;
                                         for (int i = 1; i < 24; i++)
                                             s += std::format("{}{:02x}", i > 1 ? " " : "", p[i] & 0x3f);
                                         return s;
                                     }()));
                break;
        }
    }
}

const char *SubcodeDecoder::cdTextTypeName(int type) {
    switch (type) {
        case 0x80: return "title";
        case 0x81: return "performer";
        case 0x82: return "songwriter";
        case 0x83: return "composer";
        case 0x84: return "arranger";
        case 0x85: return "message";
        case 0x86: return "disc id";
        case 0x87: return "genre";
        case 0x88: return "toc";
        case 0x89: return "toc2";
        case 0x8d: return "closed info";
        case 0x8e: return "upc/isrc";
        case 0x8f: return "size info";
        default: return "unknown";
    }
}

void SubcodeDecoder::handleTextPack(const uint8_t pack[18]) {
    // The lead-in repeats the set of packs over and over: the first copy of
    // each sequence number that passed its CRC is kept, and the text is
    // assembled from them in order when asked for
    const int block = (pack[3] >> 4) & 7, seq = pack[2];
    std::array<uint8_t, 18> p;
    std::copy_n(pack, 18, p.begin());
    if (m_text_seq.try_emplace({block, seq}, p).second)
        m_text_stale = true;
}

const std::map<SubcodeDecoder::TextKey, std::string> &SubcodeDecoder::cdText() const {
    if (!m_text_stale)
        return m_text;
    m_text_stale = false;
    m_text.clear();
    for (const auto &[key, pack] : m_text_seq) {
        const int block = key.first, type = pack[0];
        // The text types: the strings of consecutive tracks follow each
        // other, a NUL between, the pack's track field naming the track of
        // its first character and its position field where in that track's
        // string the pack begins (so a missing pack leaves a marked gap); a
        // tab stands for "the same as the previous track"
        const bool text_type = (type >= 0x80 && type <= 0x87) || type == 0x8d || type == 0x8e;
        if (!text_type)
            continue;
        int track = pack[1] & 0x7f;
        const int position = pack[3] & 15;
        auto &first = m_text[{block, type, track}];
        if ((int)first.size() < position)
            first.append(position - first.size(), '?');
        for (int i = 4; i < 16; i++) {
            const uint8_t c = pack[i];
            if (c == 0) {
                m_text.try_emplace({block, type, track}); // an empty string counts as given
                track++;
            } else if (c == 0x09) {
                auto prev = m_text.find({block, type, track - 1});
                if (prev != m_text.end())
                    m_text[{block, type, track}] = prev->second;
            } else
                m_text[{block, type, track}] += (char)c;
        }
    }
    return m_text;
}

std::vector<std::string> SubcodeDecoder::summary() const {
    std::vector<std::string> out;
    std::string adr;
    for (const auto &[a, n] : m_adr_counts)
        adr += std::format("{}adr {}: {}", adr.empty() ? "" : ", ", a, n);
    std::string ctrl;
    for (const auto &[c, n] : m_control_counts)
        ctrl += std::format("{}{:04b} {} ({})", ctrl.empty() ? "" : "; ", c, controlStr(c), n);
    out.push_back(std::format("Subcode: {} blocks, {} Q frames read, {} failed the CRC{}{}{}", m_blocks, m_q_frames,
                              m_q_crc_failures, m_q_empty ? std::format(", {} empty", m_q_empty) : "",
                              adr.empty() ? "" : "; " + adr, ctrl.empty() ? "" : "; control " + ctrl));
    if (m_toc.first_track || m_toc.last_track || m_toc.lead_out || !m_toc.tracks.empty()) {
        out.push_back(std::format("TOC{}: tracks {}-{}, disc type {}, lead-out at {}", m_toc.complete() ? "" : " (incomplete)",
                                  m_toc.first_track ? std::to_string(*m_toc.first_track) : "?",
                                  m_toc.last_track ? std::to_string(*m_toc.last_track) : "?",
                                  m_toc.disc_type ? std::format("{:02x}", *m_toc.disc_type) : "?",
                                  m_toc.lead_out ? m_toc.lead_out->str() : "?"));
        for (const auto &[t, e] : m_toc.tracks)
            out.push_back(std::format("  track {:02d} at {} ({})", t, e.start.str(), controlStr(e.control)));
        for (const auto &[p, raw] : m_toc.other)
            out.push_back(std::format("  point {:02x} data {}", p, hex(raw.data(), 7)));
    }
    if (!m_tracks.empty()) {
        out.push_back("Program area:");
        for (const auto &[t, s] : m_tracks)
            out.push_back(std::format("  {} index {}-{} abs {} to {} ({} blocks, {})",
                                      t == 0xAA ? "lead-out" : std::format("track {:02d}", t), s.first_index, s.last_index,
                                      s.first_abs.str(), s.last_abs.str(), s.frames, controlStr(s.control)));
    }
    const auto none = [](const std::string &s) { return s.find_first_not_of('0') == std::string::npos ? " (none)" : ""; };
    if (m_catalogue)
        out.push_back(std::format("Catalogue number: {}{}", *m_catalogue, none(*m_catalogue)));
    for (const auto &[t, isrc] : m_isrc)
        out.push_back(std::format("ISRC track {:02d}: {}{}", t, isrc, none(isrc)));
    if (m_text_packs) {
        out.push_back(std::format("CD-TEXT: {} packs, {} failed the CRC, {} distinct", m_text_packs,
                                  m_text_crc_failures, m_text_seq.size()));
        for (const auto &[key, text] : cdText()) {
            const auto &[block, type, track] = key;
            if (!text.empty())
                out.push_back(std::format("  block {} {} {}: {}", block, track ? std::format("track {:02d}", track) : "album",
                                          cdTextTypeName(type), text));
        }
    }
    std::string rw;
    static const char *mode_names[] = {"zero", "graphics", "midi", "user", "cd-text", "reserved 5", "reserved 6", "reserved 7"};
    for (const auto &[m, n] : m_rw_modes)
        rw += std::format("{}{} {}", rw.empty() ? "" : ", ", mode_names[m & 7], n);
    if (m_rw_ones)
        rw += std::format("{}all ones {}", rw.empty() ? "" : ", ", m_rw_ones);
    if (m_rw_erased)
        rw += std::format("{}cd-text with erased symbols {}", rw.empty() ? "" : ", ", m_rw_erased);
    if (m_rw_uncorrectable)
        rw += std::format("{}beyond the parity's repair {}", rw.empty() ? "" : ", ", m_rw_uncorrectable);
    out.push_back(std::format("R-W packs: {}", rw.empty() ? "none" : rw));
    if (m_rw_corrected)
        out.push_back(std::format("  parity: {} packs corrected", m_rw_corrected));
    if (m_graphics.packs) {
        std::string instr;
        for (const auto &[i, n] : m_graphics.by_instruction)
            instr += std::format("{}{}: {}", instr.empty() ? "" : ", ", i, n);
        out.push_back(std::format("  graphics instructions {}", instr));
        std::string drawn = std::format("  graphics screen: {} packs drawn, {} refused", m_screen.packsApplied(), m_graphics.refused);
        std::string channels;
        for (int c = 0; c < 16; c++)
            if (m_screen.tilesByChannel()[c])
                channels += std::format("{}{}: {}", channels.empty() ? "" : ", ", c, m_screen.tilesByChannel()[c]);
        if (!channels.empty())
            drawn += std::format(", tile packs by channel {}", channels);
        if (m_graphics.line_graphics)
            drawn += std::format(", {} line graphics packs not drawn", m_graphics.line_graphics);
        if (m_graphics.last_change_frame >= 0)
            drawn += std::format(", last change at {:.3f} s", m_graphics.last_change_frame / 7350.0);
        out.push_back(drawn);
    }
    return out;
}
