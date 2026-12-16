// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSELD_GRAPHICS_OVERLAY_H
#define MUSELD_GRAPHICS_OVERLAY_H

#include <memory>
#include <string>

#include "Decoder.h"
#include "logging/Logger.h"
#include "musevk/ComputeShader.h"
#include "musevk/VulkanBuffer.h"
#include "musevk/VulkanManager.h"

struct PlayerState;
struct ResultImages;
namespace musevk { class CommandBuffer; }

// Draws the CD+G graphics plane of the disc's digital sound track (the LD-G
// subtitles of some laserdiscs, the lyrics of karaoke ones) over the picture:
// the decoder hands a rendered 300 x 216 RGBA screen with each field whose
// audio it belongs to (Decoder::GraphicsFrame, the chosen channels drawn and
// the disc's transparency applied), and the overlay keeps the latest, uploads
// it when it changes and blends it over the standard picture's rectangle of
// the decoded image, below the text subtitles.
class GraphicsOverlay {
public:
    GraphicsOverlay(Logger &log, const std::string &executable_dir, musevk::VulkanManager &vulkan_manager);
    GraphicsOverlay(const GraphicsOverlay &) = delete;
    GraphicsOverlay &operator=(const GraphicsOverlay &) = delete;

    // Draws state.ldg_frame when there is one and the picture is fresh
    void render(musevk::CommandBuffer &command_buffer, ResultImages &images, const PlayerState &state);

private:
    Logger &m_log;
    musevk::VulkanManager &m_vulkan_manager;
    std::shared_ptr<musevk::VulkanBuffer> m_screen_buffer; // host-writable, c_width * c_height RGBA8
    std::shared_ptr<musevk::ComputeShader> m_shader;
    std::shared_ptr<const Decoder::GraphicsFrame> m_uploaded; // the frame in the buffer
};

#endif // MUSELD_GRAPHICS_OVERLAY_H
