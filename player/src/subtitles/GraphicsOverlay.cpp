// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "GraphicsOverlay.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "PlayerState.h"
#include "ResultImages.h"
#include "efm/CdGraphics.h"
#include "musevk/CommandBuffer.h"
#include "musevk/VulkanUtil.h"

namespace {
struct PushBlock {
    uint32_t dst_x0, dst_y0, dst_width, dst_height;
    uint32_t src_width, src_height;
};
} // namespace

GraphicsOverlay::GraphicsOverlay(Logger &log, const std::string &executable_dir, musevk::VulkanManager &vulkan_manager)
        : m_log(log), m_vulkan_manager(vulkan_manager) {
    m_screen_buffer = std::make_shared<musevk::VulkanBuffer>(
            m_vulkan_manager, musevk::Size(CdGraphics::c_width * CdGraphics::c_height), sizeof(uint32_t),
            vk::BufferUsageFlagBits::eStorageBuffer, musevk::eHostWrite);
    m_shader = std::make_shared<musevk::ComputeShader>(
            m_vulkan_manager, "render_graphics",
            std::vector<musevk::MemoryObjectType>{musevk::eBuffer, musevk::eImage, musevk::eImage}, sizeof(PushBlock),
            musevk::VulkanUtil::loadSpirv(executable_dir, "render_graphics.comp"), musevk::Size(0));
}

void GraphicsOverlay::render(musevk::CommandBuffer &command_buffer, ResultImages &images, const PlayerState &state) {
    const auto &frame = state.ldg_frame;
    if (!frame || !state.picture_fresh)
        return;
    if (frame != m_uploaded) {
        std::memcpy(m_screen_buffer->data<uint32_t>(), frame->rgba.data(), frame->rgba.size());
        m_screen_buffer->synchronizeHostWrites(command_buffer);
        m_uploaded = frame;
    }
    // The plane covers the standard picture: its columns of the decoded
    // image and all of its rows (the active lines)
    const auto &img = images.out_image;
    const int x0 = std::clamp((int)std::lround(state.picture_format.picture_x0), 0, (int)img->getWidth());
    const int x1 = std::clamp((int)std::lround(state.picture_format.picture_x1), 0, (int)img->getWidth());
    const int height = (int)img->getHeight();
    if (x1 <= x0 || height <= 0)
        return;
    img->enqueueTransitionLayout(command_buffer, vk::ImageLayout::eGeneral,
                                 vk::PipelineStageFlagBits::eTopOfPipe,
                                 vk::PipelineStageFlagBits::eComputeShader,
                                 vk::AccessFlags(),
                                 vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite);
    auto current = m_shader->getBuffersForDescriptorSet(0);
    if (current.size() != 3 || current[0] != m_screen_buffer || current[1] != img || current[2] != img)
        m_shader->updateBufferDescriptorsInSet(0, {m_screen_buffer, img, img});
    m_shader->updateWorkgroup(musevk::Size(x1 - x0, height));
    const PushBlock pc{(uint32_t)x0, 0, (uint32_t)(x1 - x0), (uint32_t)height,
                       (uint32_t)CdGraphics::c_width, (uint32_t)CdGraphics::c_height};
    std::vector<PushBlock> push{pc};
    command_buffer.enqueueComputeShader(m_shader, push);
}
