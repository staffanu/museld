// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <memory>
#include "MuseConstants.h"
#include "Shaders.h"
#include "FieldBufferView.h"
#include "musevk/VulkanManager.h"
#include "musevk/VulkanUtil.h"

using namespace std;
using namespace musevk;

Shaders::Shaders(Logger &log, std::string const &executable_dir, VulkanManager &manager, CommandPool &command_pool)
: m_log(log),
  m_vulkan_manager(manager),
  m_equalizer_taps_buffer(make_shared<VulkanBuffer>(manager, Size(c_equalizer_num_taps, 1), sizeof(float),
                                                    vk::BufferUsageFlagBits::eStorageBuffer, eHostWrite)),
  m_non_linear_processed_buffer(createMuseBuffer(MUSE_TOTAL_HEIGHT, MUSE_TOTAL_WIDTH)),
  m_interpolated32_buffer(createMuseBuffer(MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH * 2)),
  m_field_Y_buffer(createMuseBuffer(MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH * 3)),
  m_field_r_buffer(createMuseBuffer(MUSE_BUF_HEIGHT / 2, MUSE_Y_BUF_WIDTH / 2)),
  m_field_b_buffer(createMuseBuffer(MUSE_BUF_HEIGHT / 2, MUSE_Y_BUF_WIDTH / 2)),
  m_field_r_h_buffer(createMuseBuffer(MUSE_BUF_HEIGHT / 2, MUSE_Y_BUF_WIDTH * 3)),
  m_field_b_h_buffer(createMuseBuffer(MUSE_BUF_HEIGHT / 2, MUSE_Y_BUF_WIDTH * 3)),
  m_inter_frame_Y_buffer(createMuseBuffer(MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH * 3)),
  m_inter_frame_r_buffer(createMuseBuffer(MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH)),
  m_inter_frame_b_buffer(createMuseBuffer(MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH)),
  m_current_movement_buffer_index(0),
  m_movement_buffers({ createMuseBuffer(MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH * 3),
                       createMuseBuffer(MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH * 3) }),
  m_movement_diff1_buffer(createMuseBuffer(MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH)),
  m_movement_coring_buffer(createMuseBuffer(MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH)),
  m_movement_enlarged_buffer(createMuseBuffer(MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH)),
  m_image_out(make_unique<VulkanImage>(m_vulkan_manager,
                                       MUSE_Y_BUF_WIDTH * 3, MUSE_BUF_HEIGHT * 2,
                                       vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc, eHostNone)),
  m_image_Y_out(make_unique<VulkanBuffer>(m_vulkan_manager, Size(MUSE_Y_BUF_WIDTH * 3, MUSE_BUF_HEIGHT * 2), 2,
                                          vk::BufferUsageFlagBits::eStorageBuffer, eHostRead)),
  m_image_U_out(make_unique<VulkanBuffer>(m_vulkan_manager, Size(MUSE_Y_BUF_WIDTH * 3 / 2, MUSE_BUF_HEIGHT * 2 / 2), 2,
                                          vk::BufferUsageFlagBits::eStorageBuffer, eHostRead)),
  m_image_V_out(make_unique<VulkanBuffer>(m_vulkan_manager, Size(MUSE_Y_BUF_WIDTH * 3 / 2, MUSE_BUF_HEIGHT * 2 / 2), 2,
                                          vk::BufferUsageFlagBits::eStorageBuffer, eHostRead)),
  m_filter_2_to_3_buffer(VulkanUtil::createDeviceBufferFloatsAsHalfFloats(m_vulkan_manager, command_pool,
          Size(23),
          {
                  // cutoff 0.13, transition 0.04, sampling freq 1, Rectangular: 23 coeffs.
                  0.011535573644165619, 0.028343512638849419, 0.029017564543303277, 0.009264361317176931,
                  -0.022812544748930134, -0.048790425225316521, -0.048220863875547020, -0.009337994190492636,
                  0.063321981397163357, 0.148716625702280530, 0.217248198720414731, 0.243428020153864499,
                  0.217248198720414731, 0.148716625702280530, 0.063321981397163357, -0.009337994190492636,
                  -0.048220863875547020, -0.048790425225316521, -0.022812544748930134, 0.009264361317176931,
                  0.029017564543303277, 0.028343512638849419, 0.011535573644165619
          })),
  m_filter_4_to_3_video_buffer(VulkanUtil::createDeviceBufferFloatsAsHalfFloats(m_vulkan_manager, command_pool,
          Size(31),
          {
                  // The still path's conversion of the inter-frame luma from 32.4 to 24.3 MHz
                  // (makeFieldFromConsecutiveFrames) is the MUSE standard's "12 MHz filter
                  // including the sample-rate conversion": the NHK book's Table 4.1, the assumed
                  // decoder filter the encoder's own 12 MHz filter is matched to, 31 taps on the
                  // 97.2 MHz unit clock this shader runs at (3x the input), symmetric about the
                  // centre, normalised here to unity (the book's taps sum to 3.03).  It is not
                  // flat: +1.6 dB at 6 MHz, +3.2 dB at 8, +3 at 10, -1.2 at 12.15, -33 at 16.2,
                  // and the response rises again above 16 MHz, which the book accepts since the
                  // encoder removed what was there.  Until 2026-11-17 this was a flat 37-tap
                  // weighted-least-squares design (pass band to 0.125 of the rate, stop band
                  // from 0.167), steeper than the standard's and without its peaking, so the
                  // cascade with the encoder was a little soft above 6 MHz.  The ringing seen
                  // two to three pixels before a sharp edge is not this filter's: it is in the
                  // signal once the standard de-emphasis is applied (the encoder's emphasis is
                  // an approximate inverse of it), and stayed the same with either filter.
                  0.000713329, -0.001319991, -0.004909967, -0.004023307,
                  0.014723235, 0.042666382, 0.048396344, 0.007259952,
                  -0.058899607, -0.084219439, -0.068762875, -0.031666456,
                  0.030419797, 0.146005693, 0.288294745, 0.350644329,
                  0.288294745, 0.146005693, 0.030419797, -0.031666456,
                  -0.068762875, -0.084219439, -0.058899607, 0.007259952,
                  0.048396344, 0.042666382, 0.014723235, -0.004023307,
                  -0.004909967, -0.001319991, 0.000713329
          })),
  m_filter_4_to_3_buffer(VulkanUtil::createDeviceBufferFloatsAsHalfFloats(m_vulkan_manager, command_pool,
          Size(65),
          {
                  // cutoff 0.135, transition 0.035, sample freq 1, Kaiser window: 65 coeffs.
                  // This is quite a few taps, but the filter is only used for the audio signal
                  // (since 2026-10; the video has its own above) so performance doesn't matter much.
                  // Notice that, when doing 4 to 3 sample rate down conversion, one would normally want
                  // to have a lowpass filter that suppresses everything under 0.125 times the sample
                  // rate before the final 4:1 decimation.  However, in this case we know that there are
                  // no components in the signal over that frequency anyway, so the reason for the filter
                  // is to make the 1:3 up-conversion smooth.  This means we need to cut off any frequencies
                  // over 0.167 times the sampling frequency, while we want to affect the signal under
                  // 0.125 times the sample frequency as little as possible.
                  0.001329657725712021, 0.001650118464922407, 0.000668722629665747, -0.001308443981552586,
                  -0.002966663724125349, -0.002778683363896495, -0.000255152033452631, 0.003298711158857500,
                  0.005315489178132282, 0.003709163972562652, -0.001283318477137274, -0.006648622108457175,
                  -0.008262207212897174, -0.003871674091341095, 0.004650013866937188, 0.011735652469569308,
                  0.011540184925742941, 0.002391507759707459, -0.010908101432565357, -0.019176942260459948,
                  -0.014762870517648519, 0.002289632262519543, 0.022319304663110585, 0.030742015503531256,
                  0.017490956423122830, -0.014357036013103791, -0.046824558381068852, -0.054682796877608665,
                  -0.019319390064878175, 0.058790199514721329, 0.156737171097993871, 0.237997148236301331,
                  0.269501621374165445, 0.237997148236301331, 0.156737171097993871, 0.058790199514721329,
                  -0.019319390064878175, -0.054682796877608665, -0.046824558381068852, -0.014357036013103791,
                  0.017490956423122830, 0.030742015503531256, 0.022319304663110585, 0.002289632262519543,
                  -0.014762870517648519, -0.019176942260459948, -0.010908101432565357, 0.002391507759707459,
                  0.011540184925742941, 0.011735652469569308, 0.004650013866937188, -0.003871674091341095,
                  -0.008262207212897174, -0.006648622108457175, -0.001283318477137274, 0.003709163972562652,
                  0.005315489178132282, 0.003298711158857500, -0.000255152033452631, -0.002778683363896495,
                  -0.002966663724125349, -0.001308443981552586, 0.000668722629665747, 0.001650118464922407,
                  0.001329657725712021
          })),
  m_audio_data(createMuseBuffer(88, MUSE_TOTAL_WIDTH * 3 / 4, eHostRead))
{
    m_apply_equalizer_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "apply_equalizer",
            {eBuffer, eBuffer, eBuffer}, sizeof(uint32_t),
            VulkanUtil::loadSpirv(executable_dir, "apply_equalizer.comp"),
            Size(MUSE_TOTAL_WIDTH * MUSE_TOTAL_HEIGHT, 1, 1)));
    m_apply_rescale_and_non_linear_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "apply_rescale_and_non_linear",
            {eBuffer, eBuffer}, sizeof(float) * 2,
            VulkanUtil::loadSpirv(executable_dir, "apply_rescale_and_non_linear.comp"), Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT)));
    m_apply_dropout_compensation_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "apply_dropout_compensation",
            {eBuffer, eBuffer}, 4,
            VulkanUtil::loadSpirv(executable_dir, "apply_dropout_compensation.comp"), Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT)));
    m_repair_clicks_find_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "repair_clicks_find",
            {eBuffer, eBuffer, eBuffer, eBuffer}, sizeof(float) * 5,
            VulkanUtil::loadSpirv(executable_dir, "repair_clicks_find.comp"), Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT)));
    m_repair_clicks_apply_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "repair_clicks_apply",
            {eBuffer, eBuffer, eBuffer, eBuffer}, 0,
            VulkanUtil::loadSpirv(executable_dir, "repair_clicks_apply.comp"), Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT)));
    m_click_flags_buffer = make_shared<VulkanBuffer>(m_vulkan_manager, Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT), sizeof(uint8_t),
                                                     vk::BufferUsageFlagBits::eStorageBuffer, musevk::eHostNone);
    m_apply_deemphasis_and_gamma_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "apply_deemphasis_and_gamma",
            {eBuffer, eBuffer}, 0,
            VulkanUtil::loadSpirv(executable_dir, "apply_deemphasis_and_gamma.comp"), Size(MUSE_TOTAL_WIDTH, MUSE_TOTAL_HEIGHT)));
    m_copy_y_for_interpolation_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "copy_y_for_interpolation",
            {eBuffer, eBuffer}, sizeof(uint32_t) * 3,
            VulkanUtil::loadSpirv(executable_dir, "copy_y_for_interpolation.comp"), Size(MUSE_Y_BUF_WIDTH, MUSE_BUF_HEIGHT), 8));
    m_resample_field_chroma_h_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "resample_field_chroma_h",
            {eBuffer, eBuffer, eBuffer, eBuffer}, sizeof(uint32_t),
            VulkanUtil::loadSpirv(executable_dir, "resample_field_chroma_h.comp"), Size(MUSE_Y_BUF_WIDTH * 3, MUSE_BUF_HEIGHT / 2)));
    m_diamond_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "diamond",
            vector<MemoryObjectType>{eBuffer}, sizeof(uint32_t) * 3, // spelt out: a one-element list is ambiguous to GCC
            VulkanUtil::loadSpirv(executable_dir, "filter_diamond.comp"), Size(0), 4));
    m_convert_sample_rate_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "convert_sample_rate",
            {eBuffer, eBuffer, eBuffer}, sizeof(uint32_t) * 13,
             VulkanUtil::loadSpirv(executable_dir, "convert_horiz_sample_rate.comp"),
            Size(0), 5));
    m_decode_c_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
                                                                  "decode_c",
                                                                  {eBuffer, eBuffer, eBuffer}, sizeof(uint32_t) * 3,
                                                                  VulkanUtil::loadSpirv(executable_dir, "decode_c.comp"),
                                                                  Size(MUSE_C_BUF_WIDTH, MUSE_BUF_HEIGHT * 2), 4));
    m_filter_c_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
                                                                  "filter_c",
                                                                  vector<MemoryObjectType>{eBuffer}, sizeof(uint32_t) * 2,
                                                                  VulkanUtil::loadSpirv(executable_dir, "filter_c.comp"),
                                                                  Size(MUSE_Y_BUF_WIDTH, MUSE_BUF_HEIGHT), 2));
    m_decode_c_single_field_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
                                                                               "decode_c_single_field",
                                                                               {eBuffer, eBuffer, eBuffer}, sizeof(uint32_t) * 2,
                                                                               VulkanUtil::loadSpirv(executable_dir, "decode_c_single_field.comp"),
                                                                               Size(MUSE_C_BUF_WIDTH, MUSE_BUF_HEIGHT / 2), 5));
    m_detect_motion_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "detect_motion",
            {eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eBuffer}, sizeof(uint32_t) * 4,
            VulkanUtil::loadSpirv(executable_dir, "detect_motion.comp"), Size(MUSE_Y_BUF_WIDTH, MUSE_BUF_HEIGHT)));
    m_combine_still_and_moving_algo = shared_ptr<ComputeShader>(new ComputeShader(m_vulkan_manager,
            "combine_still_and_moving",
            {eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eBuffer, eImage, eBuffer, eBuffer, eBuffer},
            sizeof(uint32_t) * 4,
            VulkanUtil::loadSpirv(executable_dir, "combine_still_and_moving.comp"),
            Size(MUSE_Y_BUF_WIDTH * 3, MUSE_BUF_HEIGHT * 2)));
}

std::shared_ptr<musevk::VulkanBuffer> Shaders::createMuseBuffer(unsigned int height, unsigned int width, HostAccess host_access) {
    return make_unique<VulkanBuffer>(m_vulkan_manager, Size(width, height), 2 /* sizeof(float16) */, vk::BufferUsageFlagBits::eStorageBuffer, host_access);
}

void Shaders::applyEqualizer(CommandBuffer &sq,
                              shared_ptr<musevk::VulkanBuffer> const &video_input,
                              shared_ptr<musevk::VulkanBuffer> const &output,
                              std::array<float, c_equalizer_num_taps> const &taps,
                              bool active) {
    // The shader uses forward correlation `out[g] = Σ taps[i] · in[g + i − center]`,
    // so the CPU-side centered taps must be uploaded reversed.
    // When the equaliser is inactive we upload a single 1.0 tap with filter_size = 1,
    // which collapses the shader to a pure float→fp16 conversion of the input.
    float *dst = m_equalizer_taps_buffer->data<float>();
    uint32_t filter_size;
    if (active) {
        for (int i = 0; i < c_equalizer_num_taps; i++)
            dst[i] = taps[c_equalizer_num_taps - 1 - i];
        filter_size = c_equalizer_num_taps;
    } else {
        dst[0] = 1.0f;
        filter_size = 1;
    }
    m_equalizer_taps_buffer->synchronizeHostWrites(sq);
    m_apply_equalizer_algo->updateBufferDescriptorsInSet(0, {video_input, output, m_equalizer_taps_buffer});
    sq.enqueueComputeShader<uint32_t>(m_apply_equalizer_algo, {filter_size});
}

void Shaders::applyRescaleAndDeemphasisAndGamma(
        CommandBuffer &sq,
        shared_ptr<musevk::VulkanBuffer> const &video_input,
        shared_ptr<musevk::VulkanBuffer> const &dropout_input,
        shared_ptr<musevk::VulkanBuffer> const &buffer,
        pair<float, float> const &rescale, DropoutMode dropout_mode) {
    m_apply_rescale_and_non_linear_algo->updateBufferDescriptorsInSet(0, {video_input, m_non_linear_processed_buffer});
    sq.enqueueComputeShader<float>(m_apply_rescale_and_non_linear_algo, {rescale.first, rescale.second});

    if (dropout_mode != DropoutMode::eDisabled) {
        m_apply_dropout_compensation_algo->
            updateBufferDescriptorsInSet(0, {m_non_linear_processed_buffer, dropout_input});
        sq.enqueueComputeShader<uint32_t>(m_apply_dropout_compensation_algo, { dropout_mode == DropoutMode::eHighlight ? 2u : 0u });
    }

    m_apply_deemphasis_and_gamma_algo->updateBufferDescriptorsInSet(0, {m_non_linear_processed_buffer, buffer});
    sq.enqueueComputeShader<float>(m_apply_deemphasis_and_gamma_algo, {});
}

void Shaders::repairClicks(CommandBuffer &sq,
                           shared_ptr<VulkanBuffer> const &raw, shared_ptr<VulkanBuffer> const &next_raw,
                           shared_ptr<VulkanBuffer> const &prev_raw,
                           shared_ptr<VulkanBuffer> const &frame, shared_ptr<VulkanBuffer> const &next_frame,
                           shared_ptr<VulkanBuffer> const &prev_frame, pair<float, float> const &rescale) {
    // In MUSE levels (the raw baseband through the rescale, before the non-linear step): a
    // departure of 150 starts a run, a summed departure of 450 is half the
    // cycle's area of about 900, and 60 is what the same-phase neighbours
    // of a still stroke stay within (the Top Gun card, 2026-12-05: 68 of its
    // 70 two-sided clicks of that area found, 1.4 others per frame)
    constexpr float threshold = 150.f, area = 450.f, agreement = 60.f;
    m_repair_clicks_find_algo->updateBufferDescriptorsInSet(0, {raw, next_raw, prev_raw, m_click_flags_buffer});
    sq.enqueueComputeShader<float>(m_repair_clicks_find_algo, {threshold, area, agreement, rescale.first, rescale.second});
    m_repair_clicks_apply_algo->updateBufferDescriptorsInSet(0, {m_click_flags_buffer, frame, next_frame, prev_frame});
    sq.enqueueComputeShader<float>(m_repair_clicks_apply_algo, {});
}

void Shaders::decodeIntraField(CommandBuffer &sq, FieldBufferView &field) {
    if (field.control_data())
        field.control_data().value().log_control_data();

    int field_parity = field.m_field_parity;
    int frame_phase_y = field.control_data() ?
                        field.control_data().value().frame_subsampling_phase_Y.value_or(0) : 0;
    int frame_phase_c = field.control_data() ?
                        field.control_data().value().frame_subsampling_phase_C.value_or(0) : 0;
//    int field_phase = field.control_data().value().field_subsampling_phase_Y.value_or(0);

    copyYForInterpolation(sq, 0, field.m_data, m_interpolated32_buffer, field_parity, frame_phase_y, true);
    filterImageDiamond(sq, 0, frame_phase_y, m_interpolated32_buffer);

    m_convert_sample_rate_algo->updateBufferDescriptorsInSet(0, {m_filter_2_to_3_buffer, m_interpolated32_buffer, m_field_Y_buffer});
    m_convert_sample_rate_algo->updateWorkgroup(Size(m_inter_frame_Y_buffer->size().x_size, m_inter_frame_Y_buffer->size().y_size / 2));
    sq.enqueueComputeShader(
            m_convert_sample_rate_algo,
            vector{m_filter_2_to_3_buffer->size().x_size, 3u, 2u, 0u, 0u,
                   m_interpolated32_buffer->size().y_size, m_interpolated32_buffer->size().x_size,
                   0u, 1u, 0u, 1u, 0u, 1u}, 0);

    m_decode_c_single_field_algo->updateBufferDescriptorsInSet(0, {field.m_data, m_field_r_buffer, m_field_b_buffer});
    sq.enqueueComputeShader(m_decode_c_single_field_algo, vector{frame_phase_c, field_parity}, 0);

    filterImageDiamond(sq, 2, frame_phase_c ^ field_parity, m_field_r_buffer);
    filterImageDiamond(sq, 3, 1 - frame_phase_c ^ field_parity, m_field_b_buffer);

    // The horizontal half of the combine shader's chroma cubic, once per chroma row
    m_resample_field_chroma_h_algo->updateBufferDescriptorsInSet(0, {m_field_r_buffer, m_field_b_buffer, m_field_r_h_buffer, m_field_b_h_buffer});
    sq.enqueueComputeShader(m_resample_field_chroma_h_algo, vector{(unsigned)field_parity});
}

void Shaders::copyYForInterpolation(CommandBuffer &sq, int descriptor_set_index,
                                    shared_ptr<VulkanBuffer> const &frame,
                                    shared_ptr<VulkanBuffer> const &output,
                                    unsigned int field_parity, unsigned int frame_phase_y, bool zero_non_copied_entries) {
    m_copy_y_for_interpolation_algo->updateBufferDescriptorsInSet(descriptor_set_index, {frame, output});
    sq.enqueueComputeShader(
            m_copy_y_for_interpolation_algo,
            vector{field_parity, frame_phase_y, zero_non_copied_entries ? 1u : 0u},
            descriptor_set_index);
}

void Shaders::combineStillAndMovingParts(CommandBuffer &sq, bool force_field_only, bool force_inter_frame_only,
                                         unsigned int field_parity, bool output_yuv) {
    m_image_out->enqueueTransitionLayout(sq, vk::ImageLayout::eGeneral,
                                         vk::PipelineStageFlagBits::eTopOfPipe,
                                         vk::PipelineStageFlagBits::eComputeShader,
                                         vk::AccessFlags(), vk::AccessFlagBits::eShaderWrite);
    m_combine_still_and_moving_algo->updateBufferDescriptorsInSet(
            0,
            {m_field_Y_buffer, m_field_r_h_buffer,
             m_field_b_h_buffer, m_inter_frame_Y_buffer,
             m_inter_frame_r_buffer, m_inter_frame_b_buffer,
             m_movement_buffers[m_current_movement_buffer_index], m_image_out,
             m_image_Y_out, m_image_U_out, m_image_V_out});
    sq.enqueueComputeShader(m_combine_still_and_moving_algo,
                            vector{force_field_only ? 1u : 0u, force_inter_frame_only ? 1u : 0u, field_parity, output_yuv ? 1u : 0u});

    if (output_yuv) {
        m_image_Y_out->synchronizeForHostRead(sq);
        m_image_U_out->synchronizeForHostRead(sq);
        m_image_V_out->synchronizeForHostRead(sq);
    }
}

void Shaders::filterImageDiamond(CommandBuffer &sq, int descriptor_set_index,
                                 int phase, shared_ptr<VulkanBuffer> const &buffer) {
    m_diamond_algo->updateBufferDescriptorsInSet(descriptor_set_index, {buffer});
    m_diamond_algo->updateWorkgroup(Size(buffer->size().x_size / 2, buffer->size().y_size));
    sq.enqueueComputeShader(
            m_diamond_algo,
            vector{buffer->size().y_size, buffer->size().x_size, (unsigned)phase},
            descriptor_set_index);
}

// There are 5 fields in the vector.  Index 0 is the newest.
bool Shaders::decodeInterFrameAndDetectMotion(CommandBuffer &sq,
                                              const vector<reference_wrapper<FieldBufferView>> &fields,
                                              bool use_prev_motion_info) {
    assert(fields.size() >= 5);
    if (!all_of(fields.cbegin(), fields.cend(),
                [](const reference_wrapper<FieldBufferView> f) -> bool {
                    return f.get().control_data() &&
                           f.get().control_data().value().field_subsampling_phase_Y &&
                           f.get().control_data().value().frame_subsampling_phase_Y &&
                           f.get().control_data().value().frame_subsampling_phase_C;
                })) {
        // Normal for the first fields after a start or seek, until all five have their control data
        m_log.debug(eVideo, "Unknown phases for inter frame interpolation");
        return false;
    }

    vector<int> field_parities = vector<int> {
            fields[0].get().m_field_parity,
            fields[1].get().m_field_parity,
            fields[2].get().m_field_parity,
            fields[3].get().m_field_parity };
    vector<int> frame_phases_y = vector<int> {
            fields[0].get().control_data().value().frame_subsampling_phase_Y.value(),
            fields[1].get().control_data().value().frame_subsampling_phase_Y.value(),
            fields[2].get().control_data().value().frame_subsampling_phase_Y.value(),
            fields[3].get().control_data().value().frame_subsampling_phase_Y.value() };
    vector<int> field_phases_y = vector<int> {
            fields[0].get().control_data().value().field_subsampling_phase_Y.value(),
            fields[1].get().control_data().value().field_subsampling_phase_Y.value(),
            fields[2].get().control_data().value().field_subsampling_phase_Y.value(),
            fields[3].get().control_data().value().field_subsampling_phase_Y.value() };
    vector<int> frame_phases_c = vector<int> {
            fields[0].get().control_data().value().frame_subsampling_phase_C.value(),
            fields[1].get().control_data().value().frame_subsampling_phase_C.value(),
            fields[2].get().control_data().value().frame_subsampling_phase_C.value(),
            fields[3].get().control_data().value().frame_subsampling_phase_C.value() };

    if (!(field_parities[0] == field_parities[2] && field_parities[1] == field_parities[3] && field_parities[0] != field_parities[1]) ||
        !(field_phases_y[0] == field_phases_y[2] && field_phases_y[1] == field_phases_y[3] && field_phases_y[0] != field_phases_y[1]) ||
        !(frame_phases_y[0] != frame_phases_y[2] && frame_phases_y[1] != frame_phases_y[3])) {
        m_log.warn(eVideo, "Inconsistent phases for inter frame interpolation");
        return false;
    }

    // The five fields are consecutive in time, so this call's second pair
    // (fields 1 and 3, the previous field and its frame-mate) is the previous
    // call's first pair (its fields 0 and 2), converted then into the rows of
    // the parity this call's second pair goes to: those rows still hold it,
    // since the first pair's conversion writes the other parity's rows and the
    // diamond rewrites only the missing lattice points, from the known ones.
    // So the second pair is made again only when the buffer does not hold it
    // (the first inter-frame field after an intra-only stretch or a seek, a
    // redo of the same field), which saves two copies and a 4:3 conversion
    // per field, about 2 ms of the Apple TV's 16.7 (2026-11-25)
    const ConvertedPair second{fields[1].get().frame_no(), fields[3].get().frame_no(), field_parities[1], field_phases_y[1]};
    if (!(m_inter_frame_pair == second))
        makeFieldFromConsecutiveFrames(sq, 3, 2, fields[1], frame_phases_y[1], fields[3], frame_phases_y[3], field_parities[1],
                                       field_phases_y[1]);
    makeFieldFromConsecutiveFrames(sq, 1, 1, fields[0], frame_phases_y[0], fields[2], frame_phases_y[2], field_parities[0],
                                   field_phases_y[0]);
    m_inter_frame_pair = ConvertedPair{fields[0].get().frame_no(), fields[2].get().frame_no(), field_parities[0], field_phases_y[0]};
    filterImageDiamond(sq, 1, field_parities[0] ^ field_phases_y[0], m_inter_frame_Y_buffer);

    for (int i = 0; i < 4; i++) {
            m_decode_c_algo->updateBufferDescriptorsInSet(i, {fields[i].get().m_data, m_inter_frame_r_buffer, m_inter_frame_b_buffer});
            sq.enqueueComputeShader(m_decode_c_algo, vector{frame_phases_c[i], field_parities[i], i == 0 ? 1 : 0}, i);
    }

    m_filter_c_algo->updateBufferDescriptorsInSet(0, {m_inter_frame_r_buffer});
    sq.enqueueComputeShader(m_filter_c_algo, vector{1u /* is_red */, 0u /* algo stage */}, 0);
    sq.enqueueComputeShader(m_filter_c_algo, vector{1u /* is_red */, 1u /* algo stage */}, 0);
    m_filter_c_algo->updateBufferDescriptorsInSet(1, {m_inter_frame_b_buffer});
    sq.enqueueComputeShader(m_filter_c_algo, vector{0u /* is_red */, 0u /* algo stage */}, 1);
    sq.enqueueComputeShader(m_filter_c_algo, vector{0u /* is_red */, 1u /* algo stage */}, 1);

    m_current_movement_buffer_index = 1 - m_current_movement_buffer_index;
    m_detect_motion_algo->updateBufferDescriptorsInSet(0, {
            fields[0].get().getVulkanBuffer(),
            fields[2].get().getVulkanBuffer(),
            fields[4].get().getVulkanBuffer(),
            m_movement_buffers[1 - m_current_movement_buffer_index],
            m_movement_buffers[m_current_movement_buffer_index],
            m_movement_diff1_buffer,
            m_movement_coring_buffer,
            m_movement_enlarged_buffer,
    });
    for (int stage = 1; stage <= 4; stage++)
        sq.enqueueComputeShader(m_detect_motion_algo, vector{fields[0].get().m_field_parity, use_prev_motion_info ? 1 : 0, stage, frame_phases_y[0]});

    return true;
}

void Shaders::makeFieldFromConsecutiveFrames(CommandBuffer &sq,
                                             int copy_y_descriptor_set_first_index,
                                             int convert_sample_rate_descriptor_set_index,
                                             FieldBufferView &field_a, unsigned int field_a_frame_phase_y,
                                             FieldBufferView &field_b, unsigned int field_b_frame_phase_y,
                                             unsigned int fields_parity, unsigned int fields_phases) {
    copyYForInterpolation(sq, copy_y_descriptor_set_first_index, field_a.m_data, m_interpolated32_buffer, fields_parity,
                          field_a_frame_phase_y, false);
    copyYForInterpolation(sq, copy_y_descriptor_set_first_index + 1, field_b.m_data, m_interpolated32_buffer,
                          fields_parity, field_b_frame_phase_y, false);

    // Measurement hook: MUSELD_VIDEO_43_FILTER=audio runs the video through the audio's 65-tap filter for A/B
    static const bool video_uses_audio_filter = [] { const char *e = getenv("MUSELD_VIDEO_43_FILTER"); return e && std::string(e) == "audio"; }();
    const auto &filter_4_to_3 = video_uses_audio_filter ? m_filter_4_to_3_buffer : m_filter_4_to_3_video_buffer;
    m_convert_sample_rate_algo->updateBufferDescriptorsInSet(convert_sample_rate_descriptor_set_index, {filter_4_to_3, m_interpolated32_buffer, m_inter_frame_Y_buffer});
    m_convert_sample_rate_algo->updateWorkgroup(Size(m_inter_frame_Y_buffer->size().x_size, m_inter_frame_Y_buffer->size().y_size / 2));
    sq.enqueueComputeShader(
            m_convert_sample_rate_algo,
            vector{filter_4_to_3->size().x_size, 3u, 4u, 0u, 0u, m_interpolated32_buffer->size().y_size,
                        m_interpolated32_buffer->size().x_size, (1 - fields_parity), 2u, fields_phases, 2u, 2 * fields_phases, 1u}, convert_sample_rate_descriptor_set_index);
}

ResultImages Shaders::getResultImages() {
    return ResultImages { m_image_out, m_image_Y_out, m_image_U_out, m_image_V_out};
}

void Shaders::convertAudioSampleRate(musevk::CommandBuffer &sq, shared_ptr<VulkanBuffer> const &frame) {
    for (int i = 0; i < 2; i++) {
        m_convert_sample_rate_algo->updateBufferDescriptorsInSet(3 + i, {m_filter_4_to_3_buffer, frame, m_audio_data});
        m_convert_sample_rate_algo->updateWorkgroup(Size(MUSE_TOTAL_WIDTH, 44));
        sq.enqueueComputeShader(
                m_convert_sample_rate_algo,
                vector{m_filter_4_to_3_buffer->size().x_size, 3u, 4u,
                       2u + 562u * i, 2u, 44u, (uint32_t)MUSE_TOTAL_WIDTH,
                       44u * i, 1u, 0u, 1u, 0u, 0u},
                3 + i);
    }
    m_audio_data->synchronizeForHostRead(sq);
}

shared_ptr<VulkanBuffer> Shaders::getAudioData() const {
    return m_audio_data;
}
