// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include "CdGraphics.h"

#include <algorithm>
#include <type_traits>

CdGraphics::CdGraphics() : m_pixels(c_width * c_height, 0), m_base(c_width * c_height, 0) {
    for (auto &plane : m_plane)
        plane.assign(c_width * c_height, 0);
    for (auto &stamp : m_stamp)
        stamp.assign(c_width * c_height, 0);
}

void CdGraphics::clear() {
    std::fill(m_pixels.begin(), m_pixels.end(), 0);
    std::fill(m_base.begin(), m_base.end(), 0);
    for (auto &stamp : m_stamp)
        std::fill(stamp.begin(), stamp.end(), 0);
    m_stamp_counter = 0;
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

// A preset paints the base and wipes the tiles there
void CdGraphics::memoryPreset(int colour) {
    bool changed = m_border != colour;
    m_border = colour;
    for (size_t i = 0; i < m_pixels.size(); i++) {
        changed |= m_pixels[i] != colour;
        m_pixels[i] = m_base[i] = (uint8_t)colour;
    }
    for (auto &stamp : m_stamp)
        std::fill(stamp.begin(), stamp.end(), 0);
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
            const int i = y * c_width + x;
            changed |= m_pixels[i] != colour;
            m_pixels[i] = m_base[i] = (uint8_t)colour;
            for (auto &stamp : m_stamp)
                stamp[i] = 0;
        }
    if (changed)
        m_version++;
}

void CdGraphics::tileBlock(const uint8_t data[16], bool exclusive_or) {
    const int colour0 = data[0] & 15, colour1 = data[1] & 15;
    const int row = data[2] & 0x1f, column = data[3] & 0x3f;
    const int channel = tileChannel(data);
    m_tiles_by_channel[channel]++;
    const uint32_t stamp = ++m_stamp_counter;
    bool changed = false;
    for (int r = 0; r < c_tile_height; r++) {
        const int at = (row * c_tile_height + r) * c_width + column * c_tile_width;
        for (int c = 0; c < c_tile_width; c++) {
            const int colour = (data[4 + r] & (0x20 >> c)) ? colour1 : colour0;
            // XOR combines with what every channel has drawn, as on a player
            // showing them all
            const uint8_t value = exclusive_or ? (uint8_t)(m_pixels[at + c] ^ colour) : (uint8_t)colour;
            changed |= m_pixels[at + c] != value;
            m_pixels[at + c] = value;
            m_plane[channel][at + c] = value;
            m_stamp[channel][at + c] = stamp;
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
    // Every plane moves alike; the strip uncovered is base (the fill colour,
    // or the wrapped-around part) with no tile on it
    const auto shift = [&](auto &plane, bool values, int fill) {
        using T = typename std::remove_reference_t<decltype(plane)>::value_type;
        if (h_cmd) { // 1: the picture moves right by a tile, 2: left
            const int dx = h_cmd == 1 ? c_tile_width : -c_tile_width;
            std::vector<T> line(c_width);
            for (int y = 0; y < c_height; y++) {
                T *row = &plane[y * c_width];
                for (int x = 0; x < c_width; x++) {
                    const int from = x - dx;
                    if (from >= 0 && from < c_width)
                        line[x] = row[from];
                    else
                        line[x] = copy ? row[(from + c_width) % c_width] : (T)(values ? fill : 0);
                }
                std::copy(line.begin(), line.end(), row);
            }
        }
        if (v_cmd) { // 1: the picture moves down by a tile, 2: up
            const int dy = v_cmd == 1 ? c_tile_height : -c_tile_height;
            std::vector<T> screen(plane.size());
            for (int y = 0; y < c_height; y++) {
                const int from = y - dy;
                T *row = &screen[y * c_width];
                if (from >= 0 && from < c_height)
                    std::copy_n(&plane[from * c_width], c_width, row);
                else if (copy)
                    std::copy_n(&plane[((from + c_height) % c_height) * c_width], c_width, row);
                else
                    std::fill_n(row, c_width, (T)(values ? fill : 0));
            }
            plane.swap(screen);
        }
    };
    if (h_cmd || v_cmd) {
        shift(m_pixels, true, colour);
        shift(m_base, true, colour);
        for (int c = 0; c < 16; c++) {
            shift(m_plane[c], true, colour);
            shift(m_stamp[c], false, 0);
        }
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

int CdGraphics::storedIndexAt(int x, int y, uint16_t channels) const {
    const int i = y * c_width + x;
    if (channels == 0xffff)
        return m_pixels[i];
    uint32_t latest = 0;
    int value = m_base[i];
    for (int c = 0; c < 16; c++)
        if ((channels & (1 << c)) && m_stamp[c][i] > latest) {
            latest = m_stamp[c][i];
            value = m_plane[c][i];
        }
    return value;
}

uint16_t CdGraphics::channelsSeen() const {
    uint16_t seen = 0;
    for (int c = 0; c < 16; c++)
        if (m_tiles_by_channel[c])
            seen |= (uint16_t)(1 << c);
    return seen;
}

int CdGraphics::indexAt(int x, int y, uint16_t channels) const {
    // The display offset moves the picture up and to the left; what is
    // uncovered at the right and bottom shows the border colour
    const int sx = x + m_h_offset, sy = y + m_v_offset;
    if (sx >= c_width || sy >= c_height)
        return m_border;
    return storedIndexAt(sx, sy, channels);
}

std::vector<uint8_t> CdGraphics::renderRgba(uint16_t channels) const {
    std::vector<uint8_t> out(c_width * c_height * 4);
    uint8_t *p = out.data();
    for (int y = 0; y < c_height; y++)
        for (int x = 0; x < c_width; x++) {
            const int index = indexAt(x, y, channels);
            const Rgb c = m_palette[index];
            *p++ = c.r;
            *p++ = c.g;
            *p++ = c.b;
            *p++ = (uint8_t)(255 - m_transparency[index] * 255 / 63);
        }
    return out;
}
