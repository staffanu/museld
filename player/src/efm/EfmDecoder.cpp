// Copyright 2025-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cstdint>
#include <cstring>
#include <format>
#include <cassert>
#include <chrono>
#include "EfmDecoder.h"

using namespace std;

const std::array<uint16_t, 256> EfmDecoder::c_byte_to_efm_toggles_table {
    0x1220, 0x2100, 0x2420, 0x2220, 0x1100, 0x0110, 0x0420, 0x0900,
    0x1240, 0x2040, 0x2440, 0x2240, 0x1040, 0x0040, 0x0440, 0x0840,
    0x2020, 0x2080, 0x2480, 0x0820, 0x1080, 0x0080, 0x0480, 0x0880,
    0x1210, 0x2010, 0x2410, 0x2210, 0x1010, 0x0210, 0x0410, 0x0810,
    0x0020, 0x2108, 0x0220, 0x0920, 0x1108, 0x0108, 0x1020, 0x0908,
    0x1248, 0x2048, 0x2448, 0x2248, 0x1048, 0x0048, 0x0448, 0x0848,
    0x0100, 0x2088, 0x2488, 0x2110, 0x1088, 0x0088, 0x0488, 0x0888,
    0x1208, 0x2008, 0x2408, 0x2208, 0x1008, 0x0208, 0x0408, 0x0808,
    0x1224, 0x2124, 0x2424, 0x2224, 0x1124, 0x0024, 0x0424, 0x0924,
    0x1244, 0x2044, 0x2444, 0x2244, 0x1044, 0x0044, 0x0444, 0x0844,
    0x2024, 0x2084, 0x2484, 0x0824, 0x1084, 0x0084, 0x0484, 0x0884,
    0x1204, 0x2004, 0x2404, 0x2204, 0x1004, 0x0204, 0x0404, 0x0804,
    0x1222, 0x2122, 0x2422, 0x2222, 0x1122, 0x0022, 0x1024, 0x0922,
    0x1242, 0x2042, 0x2442, 0x2242, 0x1042, 0x0042, 0x0442, 0x0842,
    0x2022, 0x2082, 0x2482, 0x0822, 0x1082, 0x0082, 0x0482, 0x0882,
    0x1202, 0x0248, 0x2402, 0x2202, 0x1002, 0x0202, 0x0402, 0x0802,
    0x1221, 0x2121, 0x2421, 0x2221, 0x1121, 0x0021, 0x0421, 0x0921,
    0x1241, 0x2041, 0x2441, 0x2241, 0x1041, 0x0041, 0x0441, 0x0841,
    0x2021, 0x2081, 0x2481, 0x0821, 0x1081, 0x0081, 0x0481, 0x0881,
    0x1201, 0x2090, 0x2401, 0x2201, 0x1090, 0x0201, 0x0401, 0x0890,
    0x0221, 0x2109, 0x1110, 0x0121, 0x1109, 0x0109, 0x1021, 0x0909,
    0x1249, 0x2049, 0x2449, 0x2249, 0x1049, 0x0049, 0x0449, 0x0849,
    0x0120, 0x2089, 0x2489, 0x0910, 0x1089, 0x0089, 0x0489, 0x0889,
    0x1209, 0x2009, 0x2409, 0x2209, 0x1009, 0x0209, 0x0409, 0x0809,
    0x1120, 0x2111, 0x2490, 0x0224, 0x1111, 0x0111, 0x0490, 0x0911,
    0x0241, 0x2101, 0x0244, 0x0240, 0x1101, 0x0101, 0x0090, 0x0901,
    0x0124, 0x2091, 0x2491, 0x2120, 0x1091, 0x0091, 0x0491, 0x0891,
    0x1211, 0x2011, 0x2411, 0x2211, 0x1011, 0x0211, 0x0411, 0x0811,
    0x1102, 0x0102, 0x2112, 0x0902, 0x1112, 0x0112, 0x1022, 0x0912,
    0x2102, 0x2104, 0x0249, 0x0242, 0x1104, 0x0104, 0x0422, 0x0904,
    0x0122, 0x2092, 0x2492, 0x0222, 0x1092, 0x0092, 0x0492, 0x0892,
    0x1212, 0x2012, 0x2412, 0x2212, 0x1012, 0x0212, 0x0412, 0x0812
};

std::array<ByteWithErasureFlag, 1 << 14> EfmDecoder::makeEfmInversionTable() {

    std::array<ByteWithErasureFlag, 1 << 14> table{};
    table.fill(ByteWithErasureFlag(0, true));

    for (int i = 0; i < 256; i++)
        table[c_byte_to_efm_toggles_table[i]] = ByteWithErasureFlag(i, false);

    return table;
}
const std::array<ByteWithErasureFlag, 1 << 14> EfmDecoder::c_efm_toggles_to_byte_table = makeEfmInversionTable();

std::array<uint16_t, 256> EfmDecoder::makeEfmChannelSymbolTable() {
    std::array<uint16_t, 256> table{};

    for (int i = 0; i < 256; i++) {
        int toggles = c_byte_to_efm_toggles_table[i];
        int seq = 0; // i as symbol sequence (from toggles) assume start with 0
        int prev = 0;
        for (int k = 0; k < 14; k++) {
            if (toggles & 1 << (13 - k))
                prev = 1 - prev;
            seq = seq << 1 | prev;
        }
        table[i] = seq;
    }

    return table;
}

const std::array<uint16_t, 256> EfmDecoder::c_byte_to_channel_symbols_table = makeEfmChannelSymbolTable();

std::array<std::array<uint8_t, 3>, 512> EfmDecoder::makeCandidateGroups() {
    std::array<std::array<uint8_t, 3>, 512> table{};
    for (int i = 0; i < 256; i++) {
        const int seq = c_byte_to_channel_symbols_table[i];
        for (int polarity = 0; polarity < 2; polarity++) {
            const int bits = (polarity ? ~seq : seq) & 0x7fff;
            table[2 * i + polarity] = {(uint8_t)(bits >> 10 & 31), (uint8_t)(bits >> 5 & 31), (uint8_t)(bits & 31)};
        }
    }
    return table;
}

const std::array<std::array<uint8_t, 3>, 512> EfmDecoder::c_candidate_groups = makeCandidateGroups();

std::array<std::pair<int, bool>, 32> EfmDecoder::makeInitialDelays() {
    std::array<std::pair<int, bool>, 32> delays{};
    for (int i = 0; i < 32; i++)
        delays[i] = make_pair(i % 2, i >= 12 && i < 16 || i >= 28);
    return delays;
}
const std::array<std::pair<int, bool>, 32> EfmDecoder::c_initial_delays = makeInitialDelays();

std::array<int, 28> EfmDecoder::makeC1ToC2Delays() {
    std::array<int, 28> delays{};
    for (int i = 0; i < 28; i++)
        delays[i] = (27 - i) * 4;
    return delays;
}
const std::array<int, 28> EfmDecoder::c_c1_to_c2_delays = makeC1ToC2Delays();

std::array<int, 24> EfmDecoder::makeOutputDelays() {
    std::array<int, 24> delays{};
    for (int i = 0; i < 24; i++)
        delays[i] = i >= 12 ? 2 : 0;
    return delays;
}
const std::array<int, 24> EfmDecoder::c_output_delays = makeOutputDelays();

const std::array<std::pair<int, int>, 6> EfmDecoder::c_left_output_map =
        array<pair<int, int>, 6> { pair{0, 1}, pair{12, 13}, pair{2, 3}, pair{14, 15}, pair{4, 5}, pair{16, 17}};
const std::array<std::pair<int, int>, 6> EfmDecoder::c_right_output_map =
        array<pair<int, int>, 6> { pair{6, 7}, pair{18, 19}, pair{8, 9}, pair{20, 21}, pair{10, 11}, pair{22, 23}};

EfmDecoder::EfmDecoder(Logger &log, std::optional<std::string> circ_debug_filename_opt,
                       std::optional<std::string> t_values_filename_opt, DecodingStrategy c1_strategy, int c1_gate_rank)
        : m_log(log),
          m_circ_debug_file(nullptr),
          m_symbol_debug_file(nullptr),
          m_t_values_file(nullptr),
          m_t_value_run_length(0),
          m_t_value_carry(0),
          m_total_bits(0),
          m_prev_symbol(0.f),
          m_shift_register(0),
          m_bit_index(0),
          m_byte_index(33),
          m_bits_in_frame(0),
          m_consecutive_syncs(0),
          m_locked(false),
          // starts "lost": the first sync pattern seen re-frames at once, instead of waiting for a
          // second one to confirm it (which cost the first frame on a disc whose first sync came early)
          m_frames_since_sync(c_sync_lost_frames),
          m_efm_frames_since_lock(0),
          m_subcode_symbol_index(-3),
          m_sync_candidate_bit(-1),
          m_frame{},
          m_subcode_p_start_flag(false),
          m_subcode_q_use(nullopt),
          m_subcode_q_undefined_control(nullopt),
          m_c1(32, 28, 0, c1_strategy, false),
          m_c2(28, 24, 0, RS_C2, false),
          m_initial_delay_lines{},
          m_initial_delay_lines_ix{},
          m_c1_to_c2_delay_lines{},
          m_c1_to_c2_delay_lines_ix{},
          m_output_delay_lines{},
          m_output_delay_lines_ix{},
          m_total_efm_frame_count(0),
          m_efm_frame_count_last_second(0),
          m_total_time_us_last_second(0),
          m_total_erasures_in_last_second(0),
          m_total_erasures_past_c1_last_second(0),
          m_total_erasures_out_last_second(0),
          m_subcodes_last_second(0),
          m_q_subcode_crc_failures_last_second(0)
{
    m_c1.setGateRank(c1_gate_rank);
    m_frame_reliability.fill(0);
    // The delay lines start out holding erased symbols: until they are primed
    // (about 110 frames) the output is undefined and must be flagged, not
    // emitted as the zeros it would otherwise contain
    for (int i = 0; i < m_initial_delay_lines.size(); i++) {
        m_initial_delay_lines[i] = new ByteWithErasureFlag[c_initial_delays[i].first + 1];
        std::fill_n(m_initial_delay_lines[i], c_initial_delays[i].first + 1, ByteWithErasureFlag(0, true));
        m_initial_reliability_lines[i] = new float[c_initial_delays[i].first + 1]();
    }
    for (int i = 0; i < m_c1_to_c2_delay_lines.size(); i++) {
        m_c1_to_c2_delay_lines[i] = new ByteWithErasureFlag[c_c1_to_c2_delays[i] + 1];
        std::fill_n(m_c1_to_c2_delay_lines[i], c_c1_to_c2_delays[i] + 1, ByteWithErasureFlag(0, true));
    }
    for (int i = 0; i < m_output_delay_lines.size(); i++) {
        m_output_delay_lines[i] = new ByteWithErasureFlag[c_output_delays[i] + 1];
        std::fill_n(m_output_delay_lines[i], c_output_delays[i] + 1, ByteWithErasureFlag(0, true));
    }

    if (circ_debug_filename_opt.has_value()) {
        m_circ_debug_file = fopen(circ_debug_filename_opt.value().c_str(), "w");
        if (m_circ_debug_file == nullptr)
            throw std::runtime_error(std::format("Error opening CIRC debug file: {}", strerror(errno)));
    }

    if (t_values_filename_opt.has_value()) {
        m_t_values_file = fopen(t_values_filename_opt.value().c_str(), "wb");
        if (m_t_values_file == nullptr)
            throw std::runtime_error(std::format("Error opening t-values output file: {}", strerror(errno)));
    }
}

void EfmDecoder::setSymbolDebugFilename(const std::string &filename) {
    if (m_symbol_debug_file != nullptr)
        fclose(m_symbol_debug_file);
    m_symbol_debug_file = fopen(filename.c_str(), "wb");
    if (m_symbol_debug_file == nullptr)
        throw std::runtime_error(std::format("Cannot open symbol debug file {}", filename));
}

EfmDecoder::~EfmDecoder() {
    if (m_circ_debug_file != nullptr)
        fclose(m_circ_debug_file);
    if (m_symbol_debug_file != nullptr)
        fclose(m_symbol_debug_file);
    if (m_t_values_file != nullptr)
        fclose(m_t_values_file);

    for (auto p: m_initial_delay_lines)
        delete[] p;
    for (auto p: m_initial_reliability_lines)
        delete[] p;
    for (auto p: m_c1_to_c2_delay_lines)
        delete[] p;
    for (auto p: m_output_delay_lines)
        delete[] p;
}

std::vector<TwoChannelSampleWithErasureFlags> EfmDecoder::decode(const std::vector<float> &data, bool log_now) {
    auto t0 = chrono::high_resolution_clock::now();

    std::vector<TwoChannelSampleWithErasureFlags> output_samples;
    for (float symbol : data) {
        bool toggle = symbol * m_prev_symbol < 0;
        m_total_bits += 1;
        m_bits_in_frame += 1;

        if (m_t_values_file != nullptr) {
            m_t_value_run_length++;
            if (toggle) {
                // Keep emitted values in the EFM-legal range [3, 11] (IEC 60908
                // clause 13) while preserving the total bit count exactly, so a
                // consumer's 588-bit frame alignment never drifts: a too-short
                // run (spurious transition) is carried into the following run,
                // and a too-long run (dropout) is split into legal chunks.
                int run = m_t_value_run_length + m_t_value_carry;
                m_t_value_carry = 0;
                if (run < 3) {
                    m_t_value_carry = run;
                } else {
                    while (run > 14) {
                        fputc(11, m_t_values_file);
                        run -= 11;
                    }
                    if (run > 11) {
                        fputc(run - 3, m_t_values_file);
                        run = 3;
                    }
                    fputc(run, m_t_values_file);
                }
                m_t_value_run_length = 0;
            }
        }

        m_shift_register = m_shift_register << 1 | toggle;

        // Keep the last 15 symbols to do ML estimation if no perfect match
        m_symbol_history.push_back(symbol);
        if (m_symbol_history.size() > 15)
            m_symbol_history.pop_front();

        bool new_frame = false;
        bool sync = (m_shift_register & 0xffffff) == 0x801002; // 1000 0000 0001 0000 0000 0010

        if (sync && m_bits_in_frame == 588) {
            m_frames_since_sync = 0;
            m_consecutive_syncs += 1;
            m_sync_candidate_bit = -1;
            if (m_consecutive_syncs >= 7 && !m_locked) {
                m_locked = true;
                m_efm_frames_since_lock = 0;
                m_log.debug(eAudio, std::format("efm locked index {}", m_total_bits));
            }
            new_frame = true;
        } else if (sync && m_consecutive_syncs == 0) {
            // A sync off the lattice.  With the lattice lost (no sync for
            // c_sync_lost_frames frames) re-frame at once; while it was
            // recently confirmed, a lone sync pattern is more likely a
            // damaged run than a real frame start (one missed sync would
            // otherwise open the door to any false pattern), so re-frame
            // only when a second sync follows exactly one frame after it
            if (m_frames_since_sync >= c_sync_lost_frames) {
                m_frames_since_sync = 0;
                m_consecutive_syncs = 1;
                new_frame = true;
            } else if (m_sync_candidate_bit >= 0 && m_total_bits - m_sync_candidate_bit == 588) {
                m_frames_since_sync = 0;
                m_consecutive_syncs = 2;
                m_sync_candidate_bit = -1;
                m_reframes_confirmed++;
                new_frame = true;
            } else {
                m_sync_candidate_bit = m_total_bits;
                m_reframes_deferred++;
            }
        }
        if (!new_frame && m_bits_in_frame == 588) {
            m_frames_since_sync += 1;
            m_consecutive_syncs = 0;
            if (m_frames_since_sync >= c_sync_lost_frames && m_locked) {
                m_locked = false;
                m_log.debug(eAudio, std::format("efm lock lost index {}", m_total_bits));
                if (m_efm_frames_since_lock > c_minimum_frames_before_c1_c2_valid)
                    m_log.debug(eAudio, reedSolomonStatistics());
            }
            new_frame = true;
        }

        if (new_frame) {
            m_bit_index = 0;
            m_byte_index = 0;
            m_bits_in_frame = 0;
        } else if (m_byte_index < 33) {
            if (m_bit_index == 16) {
                int efm_value = m_shift_register & 0x3fff; // 14 bits
                ByteWithErasureFlag octet = c_efm_toggles_to_byte_table[efm_value];
                m_frame[m_byte_index] = octet;
                {
                    float r = 1e9f;
                    for (float v : m_symbol_history)
                        r = std::min(r, std::abs(v));
                    m_frame_reliability[m_byte_index] = m_symbol_history.empty() ? 0.0f : r;
                }
                if (octet.isErased()) {
                    m_total_erasures_in_last_second++;
                    m_frame[m_byte_index] = ByteWithErasureFlag(estimateSymbol(), true);
                }
                if (m_symbol_debug_file != nullptr) {
                    uint8_t best, second;
                    float p_best, p_second;
                    estimateSymbolScored(best, second, p_best, p_second);
                    float rec[24] = {(float)m_total_efm_frame_count, (float)m_byte_index, octet.isErased() ? 0.0f : 1.0f,
                                     octet.isErased() ? 0.0f : (float)octet.byteValue(), (float)best, (float)second,
                                     (float)efm_value, (float)p_best, (float)p_second};
                    for (int j = 0; j < 15; j++)
                        rec[9 + j] = j < (int)m_symbol_history.size() ? m_symbol_history[j] : 0.0f;
                    fwrite(rec, sizeof rec, 1, m_symbol_debug_file);
                }

                if (m_byte_index == 0) {
                    if (efm_value == 0b00100000000001)
                        m_subcode_symbol_index = -2;
                    else if (efm_value == 0b00000000010010 && m_subcode_symbol_index == -2)
                        m_subcode_symbol_index = -1;
                    else if (m_subcode_symbol_index < 95 && m_subcode_symbol_index >= -1)
                        m_subcode_symbol_index++;
                    else
                        m_subcode_symbol_index = -3;
                }

                if (m_byte_index == 32) {
                    handleFrame(output_samples);
                    handleSubcode();
                    m_total_efm_frame_count++;
                    m_efm_frame_count_last_second++;
                }
                m_bit_index = 0;
                m_byte_index++;
            } else
                m_bit_index++;
        }
        m_prev_symbol = symbol;
    }

    auto t1 = chrono::high_resolution_clock::now();
    m_total_time_us_last_second += chrono::duration_cast<chrono::microseconds>(t1 - t0).count();

    if (log_now) {
        m_log.info(eAudio | ePerformance,
                   std::format("EFM time = {:.2f} s. Time spent decoding: {:.1f} ms; frame count: {}, "
                               "input erasures: {} ({:.0f} ppm), past c1 erasures: {} ({:.0f} ppm), output erasures: {} ({:.0f} ppm), "
                               "q crc failures: {:.1f} %, off-lattice syncs deferred: {}, re-framed on confirmation: {}",
                               m_total_efm_frame_count / 7350.0,
                               (double)m_total_time_us_last_second / 1000.0,
                               m_efm_frame_count_last_second,
                               m_total_erasures_in_last_second,
                               1000000.0 * m_total_erasures_in_last_second / m_efm_frame_count_last_second / 33,
                               m_total_erasures_past_c1_last_second,
                               1000000.0 * m_total_erasures_past_c1_last_second / m_efm_frame_count_last_second / 28,
                               m_total_erasures_out_last_second,
                               1000000.0 * m_total_erasures_out_last_second / m_efm_frame_count_last_second / 24,
                               100.0 * m_q_subcode_crc_failures_last_second / m_subcodes_last_second, m_reframes_deferred, m_reframes_confirmed));
        m_efm_frame_count_last_second = 0;
        m_total_time_us_last_second = 0;
        m_total_erasures_in_last_second = 0;
        m_total_erasures_past_c1_last_second = 0;
        m_total_erasures_out_last_second = 0;
        m_subcodes_last_second = 0;
        m_q_subcode_crc_failures_last_second = 0;
    }
    return output_samples;
}

std::string EfmDecoder::reedSolomonStatistics() {
    return "C1 statistics: " + m_c1.statistics() + "C2 statistics: " + m_c2.statistics();
}

void EfmDecoder::handleSubcode() {
    if (m_subcode_symbol_index < 0)
        return;
    m_subcode[m_subcode_symbol_index] = m_frame[0];
    if (m_subcode_symbol_index < 95)
        return;

    // we have collected a complete 96 bit subcode
    m_subcodes_last_second++;
    {
        std::array<uint8_t, 96> symbols{};
        std::array<bool, 96> erased{};
        for (int i = 0; i < 96; i++) {
            symbols[i] = m_subcode[i].byteValue();
            erased[i] = m_subcode[i].isErased();
        }
        m_subcode_decoder.addBlock(symbols, m_total_efm_frame_count, erased);
    }

    auto get_bit = [sc = &m_subcode](int i, char channel) -> bool {
        int bit = 7 - (channel - 'P');
        assert(bit >= 0 && bit <= 7);
        return sc->at(i).byteValue() & (1 << bit);
    };

    // Handle subcode P
    int p_bits_set = 0;
    for (int i = 0; i < 96; i++)
            if (get_bit(i, 'P'))
                p_bits_set++;

    if (p_bits_set > 48 != m_subcode_p_start_flag) {
        m_subcode_p_start_flag = p_bits_set > 48;
        m_log.debug(eAudio, std::format("Subcode P start flag = {}", m_subcode_p_start_flag));
    }

    // Handle subcode Q

    uint16_t crc = 0x0000;
    for (int i = 0; i < 96; i++) {
        const bool bit = i < 80 ? get_bit(i, 'Q') : !get_bit(i, 'Q');
        const bool msb = crc & 0x8000;
        crc = ((crc << 1) | bit) & 0xFFFF;
        if (msb)
            crc ^= 0x1021;
    }

    if (crc == 0) {
        // The whole Q frame at debug level, once a second: control+ADR, TNO,
        // index, track time, zero, absolute time (IEC 60908 17.5.1; ADR 4
        // with the same layout on laserdiscs, IEC 60857 amendment 2) -- what
        // a decoder that keys on the Q timecodes sees of this disc
        if (m_log.isEnabled(eDebug, eAudio) && ++m_q_frames_logged % 75 == 1) {
            uint8_t q[12] = {};
            for (int i = 0; i < 96; i++)
                if (get_bit(i, 'Q'))
                    q[i / 8] |= (uint8_t)(0x80 >> (i % 8));
            m_log.debug(eAudio, std::format(
                "Subcode Q: ctrl/adr {:02x} tno {:02x} idx {:02x} time {:02x}:{:02x}:{:02x} zero {:02x} "
                "abs {:02x}:{:02x}:{:02x} crc {:02x}{:02x}",
                q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11]));
        }
        std::optional<SubcodePUse> use;
        // Pre-emphasis
        if ((get_bit(0, 'Q')) == 0 && (get_bit(1, 'Q')) == 0) {
            bool pre_emphasis = get_bit(3, 'Q');
            use = pre_emphasis ? Audio2ChannelWithPreEmphasis : Audio2ChannelNoPreEmphasis;
        } else if ((get_bit(0, 'Q')) == 0 && (get_bit(1, 'Q')) == 1
            && (get_bit(3, 'Q')) == 0)
            use = DigitalData;
        else if ((get_bit(0, 'Q')) == 1)
            use = Broadcasting;

        if (use.has_value()) {
            m_subcode_q_undefined_control.reset();
            if (!m_subcode_q_use.has_value() || m_subcode_q_use.value() != use) {
                m_subcode_q_use = use;
                m_log.debug(eAudio, std::format("Subcode Q use = {}",
                    use.value() == Audio2ChannelWithPreEmphasis ? "Audio2ChannelWithPreEmphasis" :
                    use.value() == Audio2ChannelNoPreEmphasis ? "Audio2ChannelNoPreEmphasis" :
                    use.value() == DigitalData ? "DigitalData" :
                    "Broadcasting"));
            }
        } else {
            // IEC 60908 17.5 defines 0 0 X X, 0 1 X 0 and 1 X X X and leaves the rest for later,
            // so 0 1 X 1 lands here.  The CRC passed, so this is what the disc says rather than a
            // decoding error.  Warn once per distinct value instead of silently keeping the old use.
            const int control = (get_bit(0, 'Q') ? 8 : 0) | (get_bit(1, 'Q') ? 4 : 0)
                              | (get_bit(2, 'Q') ? 2 : 0) | (get_bit(3, 'Q') ? 1 : 0);
            if (m_subcode_q_undefined_control != control) {
                m_subcode_q_undefined_control = control;
                m_log.warn(eAudio, std::format(
                    "Subcode Q control field {:04b} is not defined in IEC 60908 17.5; keeping previous use", control));
            }
        }
    } else
        m_q_subcode_crc_failures_last_second++;
}

// ML estimation of the received symbol -- used only when we do not have a perfect match
uint8_t EfmDecoder::estimateSymbol() const {
    uint8_t best, second;
    float p_best, p_second;
    estimateSymbolScored(best, second, p_best, p_second);
    return best;
}

void EfmDecoder::estimateSymbolScored(uint8_t &best, uint8_t &second, float &p_best, float &p_second) const {
    // The most likely of the 256 valid symbols (either polarity) given the
    // soft values of the 15 channel bits, each bit's probability a clamped
    // linear function of its value.  This runs once per invalid symbol,
    // which on a badly damaged disc (a rotted or clipped capture) is most
    // of them, 240k per second, and took four fifths of the decoder's time
    // as a search over 512 candidates with 15 multiplications each, even
    // abandoning a candidate as soon as it fell below the best so far.
    // The product factors over the bits, so the 15 bits are split into
    // three groups of five and each group's 32 products are tabulated
    // first (62 multiplications a group, doubling the table a bit at a
    // time); a candidate is then two multiplications and a compare, with
    // no branch the predictor can miss.  Same result as the plain search,
    // first candidate on a tie.  The runner-up is the best scoring other
    // byte (not the other polarity of the best), for the symbol debug dump.
    float p_one[15], p_zero[15];
    for (int j = 0; j < 15; j++) {
        const float v = m_symbol_history[j];
        p_one[j] = v > 0.5f ? 1.0f : std::max(0.0f, v + 0.5f);
        p_zero[j] = v < -0.5f ? 1.0f : std::max(0.0f, 0.5f - v);
    }
    float table[3][32];
    for (int g = 0; g < 3; g++) {
        float *t = table[g];
        t[0] = 1.0f;
        for (int k = 0; k < 5; k++) {
            // entries 0 .. 2^k - 1 hold the products of the first k bits of
            // the group; bit k extends them to 2^(k+1)
            const int j = 5 * g + k;
            for (int m = (1 << k) - 1; m >= 0; m--) {
                t[2 * m + 1] = t[m] * p_one[j];
                t[2 * m] = t[m] * p_zero[j];
            }
        }
    }
    p_best = -1;
    p_second = -1;
    best = second = 0;
    for (int i = 0; i < 256; i++) {
        const auto &g0 = c_candidate_groups[2 * i];
        const auto &g1 = c_candidate_groups[2 * i + 1];
        const float p_sym = std::max(table[0][g0[0]] * table[1][g0[1]] * table[2][g0[2]],
                                     table[0][g1[0]] * table[1][g1[1]] * table[2][g1[2]]);
        if (p_sym > p_best) {
            p_second = p_best;
            second = best;
            p_best = p_sym;
            best = (uint8_t)i;
        } else if (p_sym > p_second) {
            p_second = p_sym;
            second = (uint8_t)i;
        }
    }
}

// Dumps data to the CIRC debug file, in the same format as can be done from the VHDL code
// in efm_cric.vhd (see the Disco-Link project)
void EfmDecoder::dumpArray(std::string const &prefix, std::span<ByteWithErasureFlag> const &data) {
    if (m_circ_debug_file != nullptr) {
        fprintf(m_circ_debug_file, "%s", prefix.c_str());
        for (auto i : data)
            fprintf(m_circ_debug_file, " %c %02X", i.isErased() ? '1' : '0', i.byteValue());
        fprintf(m_circ_debug_file, "\n");
    }
}

void EfmDecoder::handleFrame(std::vector<TwoChannelSampleWithErasureFlags> &output_samples) {

    dumpArray("F:", std::span(m_frame).subspan(1, 32));

    std::vector<ByteWithErasureFlag> c1_data(32);
    std::vector<float> c1_reliability(32);

    for (int i = 0; i < 32; i++) {
        m_initial_delay_lines[i][m_initial_delay_lines_ix[i]] = m_frame[i + 1];
        m_initial_reliability_lines[i][m_initial_delay_lines_ix[i]] = m_frame_reliability[i + 1];
        if (++m_initial_delay_lines_ix[i] == c_initial_delays[i].first + 1)
            m_initial_delay_lines_ix[i] = 0;
        auto v = m_initial_delay_lines[i][m_initial_delay_lines_ix[i]];
        c1_data[i] = c_initial_delays[i].second ? ByteWithErasureFlag{(uint8_t)~v.byteValue(), v.isErased()} : v;
        c1_reliability[i] = m_initial_reliability_lines[i][m_initial_delay_lines_ix[i]];
    }

    dumpArray("C1:", c1_data);
    m_c1.decode(c1_data, c1_reliability);
    dumpArray("D1:", c1_data);

    std::vector<ByteWithErasureFlag> c2_data(28);

    for (int i = 0; i < 28; i++) {
        m_c1_to_c2_delay_lines[i][m_c1_to_c2_delay_lines_ix[i]++] = c1_data[i];
        if (m_c1_to_c2_delay_lines_ix[i] == c_c1_to_c2_delays[i] + 1)
            m_c1_to_c2_delay_lines_ix[i] = 0;
        c2_data[i] = m_c1_to_c2_delay_lines[i][m_c1_to_c2_delay_lines_ix[i]];
        if (c2_data[i].isErased())
            m_total_erasures_past_c1_last_second++;
    }

    dumpArray("C2:", c2_data);
    m_c2.decode(c2_data);
    dumpArray("D2:", c2_data);

    ByteWithErasureFlag out[24];

    for (int i = 0; i < 24; i++) {
        m_output_delay_lines[i][m_output_delay_lines_ix[i]++] = c2_data[i < 12 ? i : i + 4];
        if (m_output_delay_lines_ix[i] == c_output_delays[i] + 1)
            m_output_delay_lines_ix[i] = 0;
        out[i] = m_output_delay_lines[i][m_output_delay_lines_ix[i]];
        if (out[i].isErased())
            m_total_erasures_out_last_second++;
    }

    if (!m_startup_done && m_locked && m_efm_frames_since_lock >= c_startup_frames)
        m_startup_done = true;
    const bool startup = !m_startup_done;

    for (int i = 0; i < 6; i++) {
        TwoChannelSampleWithErasureFlags sample{};

        auto [lh, ll] = c_left_output_map[i];
        bool lErased = out[lh].isErased() || out[ll].isErased() || startup;

        sample.samples[0] = (int16_t) ((out[lh].byteValue() << 8) | out[ll].byteValue());
        sample.erased[0] = lErased;

        auto [rh, rl] = c_right_output_map[i];
        bool rErased = out[rh].isErased() || out[rl].isErased() || startup;

        sample.samples[1] = (int16_t) ((out[rh].byteValue() << 8) | out[rl].byteValue());
        sample.erased[1] = rErased;

        output_samples.push_back(sample);
    }

    m_efm_frames_since_lock++;
    if (m_efm_frames_since_lock < c_minimum_frames_before_c1_c2_valid) {
        m_c1.resetStatistics();
        m_c2.resetStatistics();
    }
}
