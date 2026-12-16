// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_SHADERS_H
#define MUSECPP_SHADERS_H

#include <array>
#include <string>
#include <vector>
#include <csignal>
#include "musevk/VulkanBuffer.h"
#include "musevk/CommandPool.h"
#include "DropoutMode.h"
#include "ResultImages.h"

class Logger;

namespace musevk {
    class VulkanImage;
    class CommandBuffer;
    class VulkanManager;
    class ComputeShader;
}
class FieldBufferView;

class Shaders {
public:
    Shaders(Logger &log, std::string const &executable_dir, musevk::VulkanManager &manager, musevk::CommandPool &command_pool);

    Shaders(Shaders &other) = delete;
    void operator=(const Shaders &) = delete;

    std::shared_ptr<musevk::VulkanBuffer> createMuseBuffer(unsigned int height, unsigned int width, musevk::HostAccess host_access = musevk::eHostNone);

    void applyRescaleAndDeemphasisAndGamma(musevk::CommandBuffer &sq,
                                           std::shared_ptr <musevk::VulkanBuffer> const &video_input,
                                           std::shared_ptr <musevk::VulkanBuffer> const &dropout_input,
                                           std::shared_ptr <musevk::VulkanBuffer> const &buffer,
                                           const std::pair<float, float> &rescale, DropoutMode dropout_mode);

    // Adaptive equaliser FIR + float→fp16 input adapter.  Reads float video_input,
    // writes fp16 into `output` (the frame's raw buffer, which the click
    // detection reads later).  Must be called before
    // applyRescaleAndDeemphasisAndGamma, which takes that buffer as its video_input.
    //
    // When active is false the shader runs with a 1-tap identity filter — just a
    // float→fp16 conversion with no convolution work — so this method is always
    // called regardless of equaliser mode, and the rescale shader always sees fp16
    // input.
    static constexpr int c_equalizer_num_taps = 33;
    void applyEqualizer(musevk::CommandBuffer &sq,
                        std::shared_ptr<musevk::VulkanBuffer> const &video_input,
                        std::shared_ptr<musevk::VulkanBuffer> const &output,
                        std::array<float, c_equalizer_num_taps> const &taps,
                        bool active);

    void decodeIntraField(musevk::CommandBuffer &sq, FieldBufferView &field);
    // Replaces the clicks of `frame` (see repair_clicks.comp) from its same-phase
    // neighbours, the frames read two before and two after it
    // Replaces the clicks of `frame` (see repair_clicks_find.comp) found on the
    // raw basebands of it and its same-phase neighbours, the frames read two
    // before and two after it, from their frame buffers
    void repairClicks(musevk::CommandBuffer &sq,
                      std::shared_ptr<musevk::VulkanBuffer> const &raw,
                      std::shared_ptr<musevk::VulkanBuffer> const &next_raw,
                      std::shared_ptr<musevk::VulkanBuffer> const &prev_raw,
                      std::shared_ptr<musevk::VulkanBuffer> const &frame,
                      std::shared_ptr<musevk::VulkanBuffer> const &next_frame,
                      std::shared_ptr<musevk::VulkanBuffer> const &prev_frame,
                      std::pair<float, float> const &rescale);

    bool decodeInterFrameAndDetectMotion(musevk::CommandBuffer &sq,
                                         const std::vector<std::reference_wrapper<FieldBufferView>> &fields,
                                         bool use_prev_motion_info);

    void combineStillAndMovingParts(musevk::CommandBuffer &sq, bool force_field_only, bool force_inter_frame_only,
                                    unsigned int field_parity, bool output_yuv);

    ResultImages getResultImages();

    void convertAudioSampleRate(musevk::CommandBuffer &sq, std::shared_ptr<musevk::VulkanBuffer> const &frame);

    [[nodiscard]] std::shared_ptr<musevk::VulkanBuffer> getAudioData() const;

private:
    // phase is 0 if even rows should have even columns computed, 1 if odd rows should have even columns computed
    void copyYForInterpolation(musevk::CommandBuffer &sq, int descriptor_set_index,
                               std::shared_ptr<musevk::VulkanBuffer> const &frame,
                               std::shared_ptr<musevk::VulkanBuffer> const &output,
                               unsigned int field_parity, unsigned int frame_phase_y, bool zero_non_copied_entries);

    void filterImageDiamond(musevk::CommandBuffer &sq, int descriptor_set_index,
                            int phase, std::shared_ptr<musevk::VulkanBuffer> const &buffer);

    // The pair of fields whose 4:3 conversion the inter-frame luma buffer's
    // rows of one parity hold from the previous call (see
    // decodeInterFrameAndDetectMotion): the next call's second pair is the
    // previous call's first, so it is not made again
    struct ConvertedPair {
        int frame_a = -1, frame_b = -1, parity = -1, phase = -1;
        bool operator==(const ConvertedPair &) const = default;
    };
    ConvertedPair m_inter_frame_pair;
    void makeFieldFromConsecutiveFrames(musevk::CommandBuffer &sq,
                                        int copy_y_descriptor_set_first_index,
                                        int convert_sample_rate_descriptor_set_index,
                                        FieldBufferView &field_a, unsigned int field_a_frame_phase_y,
                                        FieldBufferView &field_b, unsigned int field_b_frame_phase_y,
                                        unsigned int fields_parity, unsigned int fields_phases);

    Logger &m_log;
    musevk::VulkanManager &m_vulkan_manager;

    std::shared_ptr<musevk::ComputeShader> m_apply_equalizer_algo;
    std::shared_ptr<musevk::ComputeShader> m_apply_rescale_and_non_linear_algo;
    std::shared_ptr<musevk::ComputeShader> m_apply_dropout_compensation_algo;
    std::shared_ptr<musevk::ComputeShader> m_repair_clicks_find_algo;
    std::shared_ptr<musevk::ComputeShader> m_repair_clicks_apply_algo;
    std::shared_ptr<musevk::VulkanBuffer> m_click_flags_buffer; // MUSE_TOTAL_HEIGHT × MUSE_TOTAL_WIDTH × u8
    std::shared_ptr<musevk::ComputeShader> m_apply_deemphasis_and_gamma_algo;
    std::shared_ptr<musevk::ComputeShader> m_copy_y_for_interpolation_algo;
    std::shared_ptr<musevk::ComputeShader> m_resample_field_chroma_h_algo;
    std::shared_ptr<musevk::ComputeShader> m_diamond_algo;
    std::shared_ptr<musevk::ComputeShader> m_convert_sample_rate_algo;
    std::shared_ptr<musevk::ComputeShader> m_decode_c_algo;
    std::shared_ptr<musevk::ComputeShader> m_filter_c_algo;
    std::shared_ptr<musevk::ComputeShader> m_decode_c_single_field_algo;
    std::shared_ptr<musevk::ComputeShader> m_detect_motion_algo;
    std::shared_ptr<musevk::ComputeShader> m_combine_still_and_moving_algo;

    // adaptive equaliser: small host-writable buffer for taps (updated each frame),
    // and a full-frame device buffer for the EQ output
    std::shared_ptr<musevk::VulkanBuffer> m_equalizer_taps_buffer;     // c_equalizer_num_taps × float

    // temporary data used for the output of non-linear processing to the de-emphasis filter
    std::shared_ptr<musevk::VulkanBuffer> m_non_linear_processed_buffer; // MUSE_TOTAL_HEIGHT * MUSE_TOTAL_WIDTH

    // temporary data used by the single field decoder and inter-frame interpolation
    std::shared_ptr<musevk::VulkanBuffer> m_interpolated32_buffer; // MUSE_BUF_HEIGHT * MUSE_BUF_Y_WIDTH * 2

    // output from single field decoder -- when combining the two results
    std::shared_ptr<musevk::VulkanBuffer> m_field_Y_buffer; // MUSE_BUF_HEIGHT, MUSE_Y_BUF_WIDTH * 3
    std::shared_ptr<musevk::VulkanBuffer> m_field_r_buffer; // MUSE_BUF_HEIGHT / 2 * MUSE_BUF_Y_WIDTH / 2
    std::shared_ptr<musevk::VulkanBuffer> m_field_b_buffer; // MUSE_BUF_HEIGHT / 2 * MUSE_BUF_Y_WIDTH / 2
    // The field chroma interpolated horizontally to the output grid (resample_field_chroma_h.comp)
    std::shared_ptr<musevk::VulkanBuffer> m_field_r_h_buffer; // MUSE_BUF_HEIGHT / 2 * MUSE_Y_BUF_WIDTH * 3
    std::shared_ptr<musevk::VulkanBuffer> m_field_b_h_buffer;

    // output from inter-frame interpolation
    std::shared_ptr<musevk::VulkanBuffer> m_inter_frame_Y_buffer; // MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH * 3
    std::shared_ptr<musevk::VulkanBuffer> m_inter_frame_r_buffer; // MUSE_BUF_HEIGHT * 2 * MUSE_BUF_Y_WIDTH
    std::shared_ptr<musevk::VulkanBuffer> m_inter_frame_b_buffer; // MUSE_BUF_HEIGHT * 2 * MUSE_BUF_Y_WIDTH

    int m_current_movement_buffer_index;
    std::vector<std::shared_ptr<musevk::VulkanBuffer>> m_movement_buffers; // MUSE_BUF_HEIGHT * 2, MUSE_Y_BUF_WIDTH * 3
    std::shared_ptr<musevk::VulkanBuffer> m_movement_diff1_buffer; // MUSE_BUF_HEIGHT * MUSE_BUF_Y_WIDTH, the one-frame difference between the detector passes
    std::shared_ptr<musevk::VulkanBuffer> m_movement_coring_buffer; // MUSE_BUF_HEIGHT * MUSE_BUF_Y_WIDTH
    std::shared_ptr<musevk::VulkanBuffer> m_movement_enlarged_buffer; // MUSE_BUF_HEIGHT * MUSE_BUF_Y_WIDTH

    // used for final result
    std::shared_ptr<musevk::VulkanImage> m_image_out;
    std::shared_ptr<musevk::VulkanBuffer> m_image_Y_out; // only used if writing to file using ffmpeg
    std::shared_ptr<musevk::VulkanBuffer> m_image_U_out; // ..
    std::shared_ptr<musevk::VulkanBuffer> m_image_V_out; // ..

    // sample rate converted audio data
    std::shared_ptr<musevk::VulkanBuffer> m_audio_data;

    // filter definitions
    std::shared_ptr<musevk::VulkanBuffer> m_filter_2_to_3_buffer;
    std::shared_ptr<musevk::VulkanBuffer> m_filter_4_to_3_video_buffer;
    std::shared_ptr<musevk::VulkanBuffer> m_filter_4_to_3_buffer;
};

#endif //MUSECPP_SHADERS_H
