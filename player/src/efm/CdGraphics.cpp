// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "CdGraphics.h"

#include <algorithm>

CdGraphics::CdGraphics() : m_pixels(c_width * c_height, 0) {}

void CdGraphics::clear() {
    std::fill(m_pixels.begin(), m_pixels.end(), 0);
    m_palette.fill({});
    m_transparency.fill(0);
    m_tiles_by_channel.fill(0);
    m_border = 0;
    m_h_offset = m_v_offset = 0;
    m_version++;
}

bool CdGraphics::applyPack(const uint8_t symbols[24]) {
    const int first = symbols[0] & 0x3f;
    if (first != 0x09 && first != 0x0a) { // mode 1, item 1 (CD+G) or 2 (CD+EG)
        m_refused++;
        return false;
    }
    uint8_t data[16];
    for (int i = 0; i < 16; i++)
        data[i] = symbols[4 + i] & 0x3f;
    switch (symbols[1] & 0x3f) {
        case 1:
            memoryPreset(data[0] & 15);
            break;
        case 2:
            borderPreset(data[0] & 15);
            break;
        case 6:
        case 38: {
            const int row = data[2] & 0x1f, column = data[3] & 0x3f;
            if (row >= c_rows || column >= c_columns) {
                m_refused++;
                return false;
            }
            tileBlock(data, (symbols[1] & 0x3f) == 38);
            break;
        }
        case 20:
        case 24: {
            const int h_cmd = (data[1] >> 4) & 3, h_off = data[1] & 7;
            const int v_cmd = (data[2] >> 4) & 3, v_off = data[2] & 15;
            if (h_cmd == 3 || h_off > 5 || v_cmd == 3 || v_off > 11) {
                m_refused++;
                return false;
            }
            scroll(data, (symbols[1] & 0x3f) == 24);
            break;
        }
        case 28: {
            bool changed = false;
            for (int i = 0; i < 16; i++) {
                changed |= m_transparency[i] != data[i];
                m_transparency[i] = data[i];
            }
            if (changed)
                m_version++;
            break;
        }
        case 30:
            loadColours(data, 0);
            break;
        case 31:
            loadColours(data, 8);
            break;
        default:
            m_refused++;
            return false;
    }
    m_applied++;
    return true;
}

void CdGraphics::memoryPreset(int colour) {
    bool changed = m_border != colour;
    m_border = colour;
    for (auto &p : m_pixels) {
        changed |= p != colour;
        p = (uint8_t)colour;
    }
    if (changed)
        m_version++;
}

void CdGraphics::borderPreset(int colour) {
    bool changed = m_border != colour;
    m_border = colour;
    for (int y = 0; y < c_height; y++)
        for (int x = 0; x < c_width; x++) {
            if (y >= c_tile_height && y < c_height - c_tile_height && x >= c_tile_width && x < c_width - c_tile_width)
                continue;
            uint8_t &p = m_pixels[y * c_width + x];
            changed |= p != colour;
            p = (uint8_t)colour;
        }
    if (changed)
        m_version++;
}

void CdGraphics::tileBlock(const uint8_t data[16], bool exclusive_or) {
    const int colour0 = data[0] & 15, colour1 = data[1] & 15;
    const int row = data[2] & 0x1f, column = data[3] & 0x3f;
    const int channel = tileChannel(data);
    m_tiles_by_channel[channel]++;
    if (!(m_channels & (1 << channel)))
        return;
    bool changed = false;
    for (int r = 0; r < c_tile_height; r++) {
        uint8_t *line = &m_pixels[(row * c_tile_height + r) * c_width + column * c_tile_width];
        for (int c = 0; c < c_tile_width; c++) {
            const int colour = (data[4 + r] & (0x20 >> c)) ? colour1 : colour0;
            const uint8_t value = exclusive_or ? (uint8_t)(line[c] ^ colour) : (uint8_t)colour;
            changed |= line[c] != value;
            line[c] = value;
        }
    }
    if (changed)
        m_version++;
}

void CdGraphics::scroll(const uint8_t data[16], bool copy) {
    const int colour = data[0] & 15;
    const int h_cmd = (data[1] >> 4) & 3, h_off = data[1] & 7;
    const int v_cmd = (data[2] >> 4) & 3, v_off = data[2] & 15;
    bool changed = m_h_offset != h_off || m_v_offset != v_off;
    m_h_offset = h_off;
    m_v_offset = v_off;
    if (h_cmd) { // 1: the picture moves right by a tile, 2: left
        const int dx = h_cmd == 1 ? c_tile_width : -c_tile_width;
        std::vector<uint8_t> line(c_width);
        for (int y = 0; y < c_height; y++) {
            uint8_t *row = &m_pixels[y * c_width];
            for (int x = 0; x < c_width; x++) {
                const int from = x - dx;
                if (from >= 0 && from < c_width)
                    line[x] = row[from];
                else
                    line[x] = copy ? row[(from + c_width) % c_width] : (uint8_t)colour;
            }
            std::copy(line.begin(), line.end(), row);
        }
        changed = true;
    }
    if (v_cmd) { // 1: the picture moves down by a tile, 2: up
        const int dy = v_cmd == 1 ? c_tile_height : -c_tile_height;
        std::vector<uint8_t> screen(m_pixels.size());
        for (int y = 0; y < c_height; y++) {
            const int from = y - dy;
            uint8_t *row = &screen[y * c_width];
            if (from >= 0 && from < c_height)
                std::copy_n(&m_pixels[from * c_width], c_width, row);
            else if (copy)
                std::copy_n(&m_pixels[((from + c_height) % c_height) * c_width], c_width, row);
            else
                std::fill_n(row, c_width, (uint8_t)colour);
        }
        m_pixels.swap(screen);
        changed = true;
    }
    if (changed)
        m_version++;
}

void CdGraphics::loadColours(const uint8_t data[16], int first) {
    bool changed = false;
    for (int i = 0; i < 8; i++) {
        const int b0 = data[2 * i], b1 = data[2 * i + 1];
        const int r = (b0 >> 2) & 15, g = ((b0 & 3) << 2) | ((b1 >> 4) & 3), b = b1 & 15;
        const Rgb rgb{(uint8_t)(r * 17), (uint8_t)(g * 17), (uint8_t)(b * 17)};
        changed |= !(m_palette[first + i] == rgb);
        m_palette[first + i] = rgb;
    }
    if (changed)
        m_version++;
}

int CdGraphics::indexAt(int x, int y) const {
    // The display offset moves the picture up and to the left; what is
    // uncovered at the right and bottom shows the border colour
    const int sx = x + m_h_offset, sy = y + m_v_offset;
    if (sx >= c_width || sy >= c_height)
        return m_border;
    return m_pixels[sy * c_width + sx];
}

std::vector<uint8_t> CdGraphics::renderRgba() const {
    std::vector<uint8_t> out(c_width * c_height * 4);
    uint8_t *p = out.data();
    for (int y = 0; y < c_height; y++)
        for (int x = 0; x < c_width; x++) {
            const int index = indexAt(x, y);
            const Rgb c = m_palette[index];
            *p++ = c.r;
            *p++ = c.g;
            *p++ = c.b;
            *p++ = (uint8_t)(255 - m_transparency[index] * 255 / 63);
        }
    return out;
}
