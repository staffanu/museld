// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_AUDIODECODER_H
#define MUSECPP_AUDIODECODER_H

#include <cstdint>
#include <array>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "musevk/VulkanBuffer.h"
#include "bch/BchDecoder.h"
#include "AudioChannelDecoder.h"
#include "AudioDefs.h"
#include "efm/concealment/ErasureConcealer.h"

class Logger;

class AudioDecoder {
public:
    explicit AudioDecoder(Logger &log);
    AudioDecoder(const AudioDecoder &) = delete;
    void operator=(const AudioDecoder &) = delete;


    // Forgets the bit stream: the deinterleaver, the block queue and the
    // sync lock.  For a seek, after which the bits in the deinterleaver
    // belong to another place on the disc; what the decoder has learnt (the
    // symbol positions, the mode) is kept
    void reset();

    // output samples are written to the first two or all four channels depending on the detected mode
    void decodeFrame(int frame_no,
                     std::shared_ptr<musevk::VulkanBuffer> const &audio_converted_freq,
                     AudioMode *audio_mode,
                     int *sample_count,
                     AudioFrame output_samples[MAX_AUDIO_OUTPUT_SAMPLES]);

private:
    static std::vector<std::pair<float, float>> defaultSymbolLocations();
    static AudioMode detectModeFromControlData(uint32_t control_data);
    // Bit k (1..22, the first bit sent) of a 22-bit control code as the
    // decoder holds it, the first bit the top one
    static bool controlBit(uint32_t control_data, int k) { return (control_data >> (22 - k)) & 1; }
    // The row code the control code asks for, unless MUSELD_MUSE_AUDIO_BCH
    // (disc, broadcast) forces one
    BchDecoder &rowDecoder();

    static const std::vector<std::pair<float, float>> c_default_symbol_locations;
    static const int c_deinterleave_stages = 25;
    static const int c_deinterleave_buffer_size =  (c_deinterleave_stages - 1) * 1350 + 1;
    static const std::array<std::array<bool, 3>, 8> c_symbol_bits;
    static const std::array<bool, 16> c_sync_pattern;

    Logger &m_log;
    bool m_deinterleave_data[c_deinterleave_buffer_size];
    int m_deinterleave_buffer_start; // start of circular buffer
    int m_deinterleave_fill_bits; // bits taken in so far, counted only until the deinterleaver is full
    int m_q;

    int m_consecutive_failed_syncs;

    std::vector<std::pair<float, float>> m_symbol_locations;
    std::deque<bool> m_queue;

    std::deque<uint32_t> m_control_signals; // 22 bits used
    uint32_t m_active_control_signal; // 22 bits used
    AudioMode m_active_audio_mode;

    // The rows of the bit-interleave matrix are coded with the broadcast
    // standard's (82,74) SEC-DED BCH (BO.786) or, when bit 17 of the control
    // code says so, the Hi-Vision LD standard's (82,67) DEC-TED shortening of
    // the same field's BCH(127,113) with the parity bit (EIAJ CP-3303, as
    // summarised by Hioki in the ITE journal 48(3), 1994: disc errors come in
    // bursts; the row's audio and range columns are the same in both, the
    // independent data narrower).  Every disc sets the bit, and an LD row is
    // a valid broadcast codeword as well (the disc code's generator has the
    // broadcast one's as a factor), so the broadcast decoder reads a disc
    // with single-error correction only.
    BchDecoder m_bch_decoder_broadcast;
    BchDecoder m_bch_decoder_disc;
    BchDecoder m_range_bch_decoder;

    AModeChannelDecoder aModeChannel1Decoder;
    AModeChannelDecoder aModeChannel2Decoder;
    AModeChannelDecoder aModeChannel3Decoder;
    AModeChannelDecoder aModeChannel4Decoder;
    BModeChannelDecoder bModeChannel1Decoder;
    BModeChannelDecoder bModeChannel2Decoder;

    // Erasure concealment of the decoded PCM, as the EFM track has: one
    // concealer per channel pair (1-2, and 3-4 in mode A)
    std::unique_ptr<ErasureConcealer> m_concealers[2];
    // Since the last statistics line
    int m_samples_decoded;
    int m_samples_erased;
    int m_blocks_without_sync;
    int m_rows_uncorrectable;
    int m_range_words_uncorrectable;

    long m_total_time_us;
};


#endif //MUSECPP_AUDIODECODER_H
