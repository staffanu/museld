// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <algorithm>
#include <optional>
#include <string>
#include <map>
#include <chrono>
#include <cmath>
#include <format>
#include "musevk/VulkanManager.h"
#include "musevk/TimestampQueryPool.h"
#include "MuseConstants.h"
#include "MuseDecoder.h"
#include "FrameBuffer.h"
#include "FieldBufferView.h"
#include "FrameReader.h"
#include "MuseInputBlock.h"
#include "Shaders.h"

using namespace std;

MuseDecoder::MuseDecoder(
        Logger &log, FrameReader<MuseInputBlock> &reader, musevk::VulkanManager &manager,
        musevk::CommandPool &command_pool, std::string const &executable_dir,
        bool decode_video, bool decode_all_fields, bool decode_audio,
        MuseAdaptiveEqualizer::Mode eq_mode, float eq_alpha,
        musevk::TimestampQueryPool *timestamp_query_pool)
: Decoder(),
  m_log(log),
  m_reader(reader),
  m_manager(manager),
  m_shaders(Shaders(log, executable_dir, m_manager, command_pool)),
  m_decode_video(decode_video),
  m_decode_all_fields(decode_all_fields),
  m_decode_audio(decode_audio),
  m_timestamp_query_pool(timestamp_query_pool),
  m_rescale{-1, -1},
  m_noise{-1, -1, -1, -1},
  m_clamp_mean_avg(0),
  m_clamp_mean_sq_avg(0),
  m_noise_psd{},
  m_noise_psd_windows(0),
  m_first_stage_complete_semaphore(manager.getDevice().createSemaphore(vk::SemaphoreCreateInfo())),
  m_first_stage_command_buffer(command_pool.createCommandBuffer(timestamp_query_pool)),
  m_second_stage_command_buffer(command_pool.createCommandBuffer(timestamp_query_pool)),
  m_timestamp_statistics(),
  m_frame_no(-1),
  m_field_index(0),
  m_total_elapsed_time_us(0),
  m_audio_decoder(log),
  m_efm_decoder(log, std::nullopt, std::nullopt),
  m_efm_pcm_processor(log),
  m_equalizer(log, eq_mode, eq_alpha),
  m_frame_buffers() {
    m_first_stage_command_buffer->setTimelineLabel("dec1");
    m_second_stage_command_buffer->setTimelineLabel("dec2");
}

MuseDecoder::~MuseDecoder() {
    while (!m_frame_buffers.empty()) {
        delete m_frame_buffers.back();
        m_frame_buffers.pop_back();
    }
    m_manager.getDevice().destroy(m_first_stage_complete_semaphore);
}

bool MuseDecoder::initialize() {
    // The ring: the displayed frame c_lookahead reads behind the newest, the
    // three latest up to it for the motion detection -- pretend they are all
    // there already.  The newest frame is always at index 0
    m_frame_seek_generation.fill(c_no_frame_yet);
    m_held_audio.clear();
    for (int i = 0; i < c_ring_size; i++)
        m_frame_buffers.push_back(
                new FrameBuffer(m_log, -i,
                                make_unique<musevk::VulkanBuffer>(
                                        m_manager, musevk::Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT), 2 /* sizeof(float16) */,
                                        vk::BufferUsageFlagBits::eStorageBuffer, musevk::eHostRead),
                                make_unique<musevk::VulkanBuffer>(
                                        m_manager, musevk::Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT), 2 /* sizeof(float16) */,
                                        vk::BufferUsageFlagBits::eStorageBuffer, musevk::eHostRead)));

    for (int i = 0; i < c_ring_size; i++)
        for (int parity = 0; parity <= 1; parity++) {
            m_frame_buffers[i]->get_field(parity).set_prev_field(
                    &m_frame_buffers[parity == 1 ? i : (i + 1) % c_ring_size]->get_field(1 - parity));
        }

    m_frame_no = 0;
    m_field_index = 0;
    m_total_elapsed_time_us = 0;

    return true;
}

bool MuseDecoder::next(const DecodeControls &controls, DecodedField &out) {
    const bool efm_audio = controls.audio_track == AudioTrack::eEfm;
    // --write-audio muse,efm: both tracks decoded, each delivered as its own
    // track output besides the played one's
    const auto listed = [&](AudioTrack track) {
        return std::find(controls.extra_tracks.begin(), controls.extra_tracks.end(), track) != controls.extra_tracks.end();
    };
    const bool both_tracks = (efm_audio && listed(AudioTrack::eDefault)) || (!efm_audio && listed(AudioTrack::eEfm));
    const FieldInterpolationMode field_interpolation_mode = controls.field_interpolation_mode;
    const bool redo_last_field = controls.redo_last_field;
    const DropoutMode dropout_mode = controls.dropout_mode;
    const bool output_yuv = controls.output_yuv;

    out.audio_sample_count = 0;
    out.ac3_frames.clear();
    out.track_audio.clear();
    out.signature.reset();
    out.decoded = false;

    if (redo_last_field) // undo the field advance from the previous call
        m_field_index = (m_field_index + 1) % 2;

    auto t0 = chrono::high_resolution_clock::now();

    // A metadata probe (the chapter search) wants the disc code of the frame
    // just read and nothing else: the picture stays as it is, no audio
    const bool decode_video = m_decode_video && !controls.metadata_only;
    const bool decode_audio = m_decode_audio && !controls.metadata_only;

    std::unique_ptr<MuseInputBlock> input_block = nullptr;
    InputStatus input_status = InputStatus::eNormal;
    auto t_input_wait_start = chrono::high_resolution_clock::now();
    long input_wait_us = 0; // the part of the elapsed time spent waiting for the reader
    if (m_field_index == 0 && !redo_last_field) {
        tie(input_block, input_status) = m_reader.getNextInputBuffer();
        input_wait_us = chrono::duration_cast<chrono::microseconds>(chrono::high_resolution_clock::now() - t_input_wait_start).count();
        switch (input_status) {
            case InputStatus::eEof:
                return false;
            case InputStatus::eTimeout:
                m_log.info(eDecoder, "Input timeout");
                return true; // out.decoded stays false: nothing was decoded
            default:
                assert(input_block != nullptr);
            break;
        }
    }
    out.decoded = true;

    m_first_stage_command_buffer->begin();
    if (m_timestamp_query_pool != nullptr)
        m_timestamp_query_pool->reset(*m_first_stage_command_buffer);

    if (input_block != nullptr) {
        auto frame_buffer = m_frame_buffers.back();
        m_frame_buffers.pop_back();
        m_frame_buffers.push_front(frame_buffer);
        frame_buffer->set_frame_no(++m_frame_no, input_block->input_offset, input_block->input_samples_per_muse_sample);
        std::rotate(m_frame_seek_generation.rbegin(), m_frame_seek_generation.rbegin() + 1,
                    m_frame_seek_generation.rend());
        m_frame_seek_generation[0] = input_block->seek_generation;
        // The first frame after a seek: the audio deinterleaver holds the
        // bits of the previous place on the disc, which decoded as a burst
        // of noise at every search landing
        if (m_frame_seek_generation[1] != c_no_frame_yet && m_frame_seek_generation[1] != m_frame_seek_generation[0])
            m_audio_decoder.reset();
        shared_ptr<musevk::VulkanBuffer> input_vulkan_buffer = input_block->video_data;

        // Decode the control signal on the *raw* frame so the equaliser can pick the
        // right VITS interleave phase.  Done unconditionally (regardless of
        // m_decode_video) because the equaliser depends on it.  Uses the running
        // rescale from previous frames; on the very first frame m_rescale is the
        // sentinel {-1,-1} and phase decode will likely fail — that is fine because
        // the equaliser also needs a previous frame and skips on frame 0 anyway.
        float *input_float = input_vulkan_buffer->data<float>();
        frame_buffer->ProcessControlData(input_float, m_rescale);
        int phase_c = -1;
        if (auto const &cd = frame_buffer->get_field(0).own_control_data())
            phase_c = cd->frame_subsampling_phase_C.value_or(-1);
        if (phase_c < 0)
            if (auto const &cd = frame_buffer->get_field(1).own_control_data())
                phase_c = cd->frame_subsampling_phase_C.value_or(-1);

        // Adaptive equaliser: train (CPU) from the raw VITS.  The actual filter is
        // applied on the GPU below in the m_shaders pipeline.  The filter has unit
        // DC gain by construction, so estimating rescale on the raw (pre-EQ) buffer
        // gives the same flat-region anchors as estimating it on the EQ'd buffer.
        m_equalizer.updateFromFrame(input_float, m_frame_no, phase_c);

        auto noise_estimate = FrameBuffer::EstimateNoise(input_float);

        // A dropout covering more than half of a reference window defeats even
        // the median-based EstimateRescale, but it also makes the window's
        // robust sigma explode -- so skip the rescale update on such frames.
        // The noise EWMA below is not gated, so after a genuine change in noise
        // level the gate reopens by itself once the EWMA has caught up.
        bool reference_windows_clean =
                m_noise.sigma_clamp < 0 ||
                (noise_estimate.sigma_clamp < 4.0f * m_noise.sigma_clamp &&
                 noise_estimate.sigma_high < 4.0f * m_noise.sigma_high &&
                 noise_estimate.sigma_low < 4.0f * m_noise.sigma_low);
        if (reference_windows_clean) {
            auto rescale_estimate = FrameBuffer::EstimateRescale(input_float);
            if (m_rescale.first == -1 && m_rescale.second == -1)
                m_rescale = rescale_estimate;
            else
                m_rescale = {m_rescale.first * 0.9 + rescale_estimate.first * 0.1, m_rescale.second * 0.9 + rescale_estimate.second * 0.1};
        } else {
            m_log.debug(eDecoder, std::format(
                    "rescale update skipped: reference window σ spike (clamp {:.1f}/{:.1f}, high {:.1f}/{:.1f}, low {:.1f}/{:.1f})",
                    noise_estimate.sigma_clamp, m_noise.sigma_clamp,
                    noise_estimate.sigma_high, m_noise.sigma_high,
                    noise_estimate.sigma_low, m_noise.sigma_low));
        }
        if (m_noise.sigma_clamp < 0) {
            m_noise = noise_estimate;
            m_clamp_mean_avg = noise_estimate.clamp_mean;
            m_clamp_mean_sq_avg = (double)noise_estimate.clamp_mean * noise_estimate.clamp_mean;
        } else {
            m_noise.sigma_clamp = m_noise.sigma_clamp * 0.9f + noise_estimate.sigma_clamp * 0.1f;
            m_noise.sigma_high = m_noise.sigma_high * 0.9f + noise_estimate.sigma_high * 0.1f;
            m_noise.sigma_low = m_noise.sigma_low * 0.9f + noise_estimate.sigma_low * 0.1f;
            m_clamp_mean_avg = m_clamp_mean_avg * 0.9 + noise_estimate.clamp_mean * 0.1;
            m_clamp_mean_sq_avg = m_clamp_mean_sq_avg * 0.9 + (double)noise_estimate.clamp_mean * noise_estimate.clamp_mean * 0.1;
        }
        m_noise_psd_windows += FrameBuffer::AccumulateNoisePsd(input_float, m_noise_psd.data());
        if (m_frame_no % 30 == 0) {
            m_log.info(eDecoder, std::format("rescale: {}, {}", m_rescale.first, m_rescale.second));
            if (m_rescale.first > 0 && m_noise.sigma_clamp > 0) {
                float sigma_levels = m_noise.sigma_clamp / m_rescale.first;
                double wander_var = m_clamp_mean_sq_avg - m_clamp_mean_avg * m_clamp_mean_avg;
                m_log.info(eDecoder, std::format(
                        "noise: SNR {:.1f} dB over the 16-239 video range "
                        "(σ = {:.2f} levels at clamp, {:.2f} at high, {:.2f} at low; clamp wander σ = {:.2f})",
                        20.0f * log10(223.0f / sigma_levels),
                        sigma_levels,
                        m_noise.sigma_high / m_rescale.first,
                        m_noise.sigma_low / m_rescale.first,
                        sqrt(max(0.0, wander_var)) / m_rescale.first));
                if (m_noise_psd_windows > 0) {
                    // The linear de-emphasis kernel from apply_deemphasis_and_gamma.comp,
                    // evaluated on the accumulated noise spectrum.  The non-linear stage
                    // is identity within the 16-239 range and does not affect noise.
                    double total = 0, deemphasized = 0;
                    for (int k = 0; k < 256; k++) {
                        double w = 2 * M_PI * k / 256;
                        double h = 0.5 + 5.0 / 16 * cos(w) + 1.0 / 8 * cos(2 * w) + 1.0 / 16 * cos(3 * w);
                        double p = m_noise_psd[k] / m_noise_psd_windows;
                        total += p;
                        deemphasized += p * h * h;
                    }
                    total /= 256;
                    deemphasized /= 256;
                    double sigma_de = sqrt(deemphasized) / m_rescale.first;
                    m_log.info(eDecoder, std::format(
                            "noise spectrum: SNR after de-emphasis {:.1f} dB "
                            "(de-emphasis gain {:.1f} dB; spectrum total σ = {:.2f} levels)",
                            20.0 * log10(223.0 / sigma_de),
                            10.0 * log10(total / deemphasized),
                            sqrt(total) / m_rescale.first));
                }
            }
            const char *mode_str = m_equalizer.mode() == MuseAdaptiveEqualizer::Mode::eOff    ? "off"
                                 : m_equalizer.mode() == MuseAdaptiveEqualizer::Mode::eAdapt  ? "adapt"
                                                                                              : "frozen";
            m_log.info(eDecoder,
                       std::format("eq[{}]: updates={} phase_c={} err_e={:.4g} obs_pk={:.3f} dev_from_delta={:.4g}",
                                   mode_str,
                                   m_equalizer.updates(),
                                   phase_c,
                                   m_equalizer.lastErrorEnergy(),
                                   m_equalizer.lastObsPeak(),
                                   m_equalizer.deviationFromIdentity()));
            if (m_log.isEnabled(eDebug, eDecoder)) {
                std::string taps_str;
                for (float t : m_equalizer.taps())
                    taps_str += std::format(" {:+.5f}", t);
                m_log.debug(eDecoder, std::format("eq taps:{}", taps_str));
            }
        }


        // The input block data was written by the host, so make sure it is visible on the GPU
        input_block->video_data->synchronizeHostWrites(*m_first_stage_command_buffer);
        input_block->dropout_data->synchronizeHostWrites(*m_first_stage_command_buffer);

        // Run the EQ shader unconditionally — it is the float-to-fp16 input adapter,
        // and when the adaptive equaliser is off it degenerates to a 1-tap identity
        // (= a plain float→fp16 conversion of input_vulkan_buffer).  The rest of the
        // muse compute chain consumes fp16, so this is always the first shader stage.
        m_shaders.applyEqualizer(*m_first_stage_command_buffer, input_vulkan_buffer, frame_buffer->raw(),
                                 m_equalizer.taps(),
                                 m_equalizer.mode() != MuseAdaptiveEqualizer::Mode::eOff);

        m_shaders.applyRescaleAndDeemphasisAndGamma(*m_first_stage_command_buffer,
                                                    frame_buffer->raw(),
                                                    input_block->dropout_data,
                                                    frame_buffer->data(),
                                                    m_rescale, dropout_mode);
        frame_buffer->data()->synchronizeForHostRead(*m_first_stage_command_buffer); // for disc code processing
        m_shaders.convertAudioSampleRate(*m_first_stage_command_buffer, frame_buffer->data());

    }
    m_first_stage_command_buffer->submit({}, {}, {m_first_stage_complete_semaphore});

    // if not decoding all fields, we only decode on field 0 (when we read the data), but
    // actually decode the second field.  For field 1, the same field will be shown again.
    // Always begin the batch here since it will wait for the first stage semaphore to complete
    // (or it won't be unsignaled)
    // The displayed frame is c_lookahead reads behind the newest: until that
    // slot has been read into, at the start of a run, there is nothing to show
    // (and no audio to deliver, see below), and the call reports no field
    const int d = c_lookahead;
    const bool display_slot_read = m_frame_seek_generation[d] != c_no_frame_yet;
    if (!display_slot_read)
        out.decoded = false;

    m_second_stage_command_buffer->begin();
    if (decode_video && display_slot_read && (m_decode_all_fields || m_field_index == 0)) {
        int decoded_field_index = m_decode_all_fields ? m_field_index : 1;

        out.last_frame_buffer_input_offset = m_frame_buffers[d]->getInputOffset();
        out.input_samples_per_muse_sample = m_frame_buffers[d]->getInputSamplesPerMuseSample();
        out.field_parity = decoded_field_index;

        // The frames on either side of the displayed one are its temporal
        // neighbours only when the same seek read them: after a seek (and a
        // position search's probes, which read frames from all over the disc
        // into the ring) the first frames are decoded within themselves.  (A
        // slot not yet read at the start of a run is left as it always was.)
        auto other_seek = [this, d](int slot) {
            return m_frame_seek_generation[slot] != c_no_frame_yet
                   && m_frame_seek_generation[slot] != m_frame_seek_generation[d];
        };

        // The click repair of the displayed frame, before anything reads it:
        // a sample that departs from both its same-phase neighbours, the
        // frames read c_lookahead before and after it, where those two agree
        // (see repair_clicks_find.comp).  Only when the whole ring was read by
        // the one seek: a slot not yet read holds nothing the test can use
        bool ring_of_one_seek = true;
        for (int slot = 0; slot < c_ring_size; slot++)
            ring_of_one_seek = ring_of_one_seek && m_frame_seek_generation[slot] == m_frame_seek_generation[d];
        if (controls.click_repair && input_block != nullptr && m_field_index == 0 && ring_of_one_seek) {
            m_shaders.repairClicks(*m_second_stage_command_buffer,
                                   m_frame_buffers[d]->raw(), m_frame_buffers[0]->raw(), m_frame_buffers[2 * d]->raw(),
                                   m_frame_buffers[d]->data(), m_frame_buffers[0]->data(), m_frame_buffers[2 * d]->data(),
                                   m_rescale);
        }

        m_shaders.decodeIntraField(*m_second_stage_command_buffer, m_frame_buffers[d]->get_field(decoded_field_index));
        auto fields = vector<reference_wrapper<FieldBufferView>>{
                m_frame_buffers[d]->get_field(decoded_field_index),
                m_frame_buffers[d + 1 - decoded_field_index]->get_field(1 - decoded_field_index),
                m_frame_buffers[d + 1]->get_field(decoded_field_index),
                m_frame_buffers[d + 2 - decoded_field_index]->get_field(1 - decoded_field_index),
                m_frame_buffers[d + 2]->get_field(decoded_field_index)};

        const bool neighbours_match = !other_seek(d + 1) && !other_seek(d + 2);
        if (neighbours_match && m_shaders.decodeInterFrameAndDetectMotion(*m_second_stage_command_buffer, fields, true)) {
            m_log.debug(eVideo, std::format("Field {} inter-frame interpolation success", decoded_field_index));
            m_shaders.combineStillAndMovingParts(*m_second_stage_command_buffer,
                                                 field_interpolation_mode == FieldInterpolationMode::eForceIntraField,
                                                 field_interpolation_mode == FieldInterpolationMode::eForceInterFrame,
                                                 decoded_field_index,
                                                 output_yuv);
        } else {
            m_log.debug(eVideo, std::format("Field {} inter-frame interpolation failed -- using intra-field interpolation", decoded_field_index));
            m_shaders.combineStillAndMovingParts(*m_second_stage_command_buffer, /* force field only */ true, /* force inter frame only */ false,
                                                 decoded_field_index, output_yuv);
        }
    }
    m_second_stage_command_buffer->submit({m_first_stage_complete_semaphore}, {vk::PipelineStageFlagBits::eComputeShader}, {});

    m_first_stage_command_buffer->wait();

    if (input_block != nullptr) {
        m_frame_buffers[0]->processDiscCode();
        if (controls.record_signature && !controls.metadata_only) {
            // The luminance samples of the two fields (lines 47-562 and
            // 609-1124, samples 107-480) of the frame buffer the disc code is
            // read from: rescaled to digital levels, de-emphasized, and with
            // the transmission gamma undone when that stage is on
            const disc_signature::FieldGeometry geometry{
                    MUSE_TOTAL_WIDTH, {46, 608}, MUSE_BUF_HEIGHT, 106, MUSE_Y_BUF_WIDTH};
            disc_signature::Frame &signature = out.signature.emplace();
            disc_signature::computeBlocks(m_frame_buffers[0]->data()->data<uint16_t>(), geometry, signature.blocks);
            signature.setDiscInfo(m_frame_buffers[0]->getDiscCode().get(), 30, 1);
        }
    }

    if (decode_audio && m_field_index == 0) {
        // Each wanted track decodes into a TrackAudio; the played one's is
        // then the field's audio, and both go to track_audio when both are wanted
        std::optional<TrackAudio> efm, muse;
        if ((efm_audio || both_tracks) && input_block != nullptr) {
            efm.emplace(TrackAudio{AudioTrack::eEfm, MODE_EFM, {}, {}});
            auto raw = m_efm_decoder.decode(input_block->efm_data, m_frame_no % 30 == 0);
            for (const auto &s : m_efm_pcm_processor.processSamples(raw, m_efm_decoder.preEmphasis())) {
                if (efm->samples.size() >= MAX_AUDIO_OUTPUT_SAMPLES) break;
                efm->samples.push_back(AudioFrame{{s.samples[0], s.samples[1]}});
            }
        }
        if (!efm_audio || both_tracks) {
            muse.emplace(TrackAudio{AudioTrack::eDefault, MODE_UNKNOWN, {}, {}});
            static_assert(MAX_AUDIO_OUTPUT_SAMPLES <= 2048);
            AudioFrame samples[MAX_AUDIO_OUTPUT_SAMPLES];
            int count = 0;
            m_audio_decoder.decodeFrame(m_frame_no, m_shaders.getAudioData(), &muse->mode, &count, samples);
            muse->samples.assign(samples, samples + count);
        }
        // This read's audio joins the hold; the audio delivered now is the
        // displayed frame's, decoded c_lookahead reads ago (nothing until the
        // hold has filled, when nothing is displayed either)
        m_held_audio.push_back(HeldAudio{std::move(muse), std::move(efm)});
        if ((int)m_held_audio.size() > c_lookahead) {
            HeldAudio held = std::move(m_held_audio.front());
            m_held_audio.pop_front();
            const auto &played = efm_audio ? held.efm : held.muse;
            if (played) {
                out.audio_mode = played->mode;
                out.audio_sample_count = (int)played->samples.size();
                std::copy(played->samples.begin(), played->samples.end(), out.audio_samples);
            }
            if (both_tracks) {
                if (held.muse) out.track_audio.push_back(std::move(*held.muse));
                if (held.efm) out.track_audio.push_back(std::move(*held.efm));
            }
        }
    }

    if (input_block != nullptr)
        m_reader.returnBuffer(input_block); // EFM audio uses the buffer, so we cannot return it until now

    if (m_second_stage_command_buffer->isSubmitted())
        m_second_stage_command_buffer->wait();

    if (m_timestamp_query_pool != nullptr)
        m_timestamp_statistics.add_timestamps(m_timestamp_query_pool->getTimestamps());

    auto t1 = chrono::high_resolution_clock::now();
    long time_us = chrono::duration_cast<chrono::microseconds>(t1 - t0).count();
    m_total_elapsed_time_us += time_us;
    m_log.info(ePerformance, std::format("Field {} elapsed time {} ms; {} ms/frame; input wait {:.1f} ms",
                                         m_field_index, time_us / 1000,
                                         m_frame_no != 0 ? m_total_elapsed_time_us / 1000 / m_frame_no : -1,
                                         input_wait_us / 1000.0));

    if (input_status == InputStatus::eBuffersFilled)
        m_field_index = 0; // skip second field -- next field will be from the next frame
    else
        m_field_index = (m_field_index + 1) % 2;

    // The displayed frame's disc code, c_lookahead frames behind the read.  A
    // probe reports the frame just read instead: it is what the seek produced,
    // and waiting for it to move up would multiply the probe's cost
    const int reported = controls.metadata_only ? 0 : c_lookahead;
    out.disc_info = m_frame_buffers[reported]->getDiscCode();
    out.disc_toc = m_frame_buffers[reported]->getDiscToc();
    out.disc_info_input_offset = m_frame_buffers[reported]->getInputOffset();
    out.seek_generation = m_frame_seek_generation[reported];

    return true;
}

Decoder::SourceDimensions MuseDecoder::getSourceDimensions() const {
    return {MUSE_Y_BUF_WIDTH * 3, MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH, MUSE_BUF_HEIGHT};
}

std::optional<Decoder::PixelFileOffsets> MuseDecoder::computePixelFileOffsets(
        int field_x, int field_y, int field_parity,
        int64_t buffer_file_offset, double input_samples_per_muse_sample) const {
    int64_t field_start = buffer_file_offset // start of sound data
            + (int64_t)((field_parity ? 565 : 2) * MUSE_TOTAL_WIDTH * input_samples_per_muse_sample);
    PixelFileOffsets r;
    r.field_start = field_start;
    r.y  = field_start + (int64_t)(input_samples_per_muse_sample * ((field_y + 44) * MUSE_TOTAL_WIDTH + (field_x + 106)));
    r.cr = field_start + (int64_t)(input_samples_per_muse_sample * ((field_y + 40) / 2 * 2) * MUSE_TOTAL_WIDTH + field_x / 4 + 11);
    r.cb = field_start + (int64_t)(input_samples_per_muse_sample * ((field_y + 40) / 2 * 2 + 1) * MUSE_TOTAL_WIDTH + field_x / 4 + 11);
    return r;
}

void MuseDecoder::outputBenchmarkResults() {
    m_timestamp_statistics.print_stats(3);
}

ResultImages MuseDecoder::getResultImages() {
    return m_shaders.getResultImages();
}
