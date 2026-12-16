// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_PLAYERSTATE_H
#define MUSECPP_PLAYERSTATE_H

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "PositionSearch.h"
#include "Decoder.h"
#include "DisplayGeometry.h"
#include "muse/DiscToc.h"

// What the listener hears from a stereo audio track: both channels, or one of
// them on both ears (bilingual discs, or the left-only analog audio on AC3
// discs).  Applies to playback only; --write always keeps the full track.
enum class AudioChannelMode { eStereo, eLeft, eRight };

struct PlayerState {
    bool paused = false;
    int paused_countdown = 0;
    // The app is in the background (tvOS): paused, and nothing is submitted
    // to the GPU or presented until it is back in front
    bool in_background = false;
    bool paused_before_background = false;
    Decoder::FieldInterpolationMode field_interpolation_mode = Decoder::FieldInterpolationMode::eNormal;
    bool redo_last_field = false;
    // The displayed image was decoded (or re-decoded) on this pass of the
    // loop; false on a pass that presents the previous image again (paused
    // without a redo, an input timeout).  Overlays that blend rather than
    // overwrite draw only on a fresh image.
    bool picture_fresh = false;
    bool export_frame = false;
    bool use_3d_comb = true; // NTSC: temporal Y/C separation on still parts
    bool click_repair = true; // MUSE: the clicks of a weak carrier replaced from the neighbour frames
    bool film_mode = true;   // NTSC: reverse-telecine weave on a 3:2 cadence lock
    Decoder::TemporalNr temporal_nr = Decoder::TemporalNr::eOff; // SDTV: motion-gated temporal noise reduction
    bool edge_directed = true; // SDTV: the moving parts' missing lines interpolated along the edge direction
    bool enable_cursor = false;
    AudioChannelMode audio_channel_mode = AudioChannelMode::eStereo;
    Decoder::CxMode analog_cx_mode = Decoder::CxMode::eAuto;
    Decoder::BlackLevelMode black_level_mode = Decoder::BlackLevelMode::eAuto; // NTSC black setup
    float tint_degrees = 0.0f; // NTSC/PAL: the chroma hue rotation, a TV's tint control
    bool show_disc_code = false;
    // The MUSE disc's table of contents, kept from the most complete lead-in
    // frame seen of the disc playing (every chapter's start frame: a position
    // search could land on a chapter from it instead of probing).  A lead-in
    // whose table disagrees with it is another disc's and replaces it, and so
    // many programme frames in a row that do not fit it drop it: a capture
    // holding several discs, or a live input over a disc change
    std::shared_ptr<const DiscToc> disc_toc;
    int disc_toc_misfits = 0; // the fields in a row whose disc code did not fit disc_toc
    int zoom_factor = 1;
    std::pair<double, double> zoom_center{0.5, 0.5};
    AspectMode aspect_mode = AspectMode::eNormal;
    PictureFormat picture_format{};
    bool full_image = false;  // show the whole decoded image, blanking margins included
    double overscan = 0.0;    // else: fraction of the standard picture hidden per dimension
    // The part of the decoded image on screen this frame (zoom and aspect
    // cropping applied), in decoded-image pixels: the overlays keep their
    // text inside it
    double visible_x0 = 0, visible_y0 = 0, visible_x1 = 0, visible_y1 = 0;
    // Where that part sits in the window, as fractions of the window size
    double shown_x0 = 0, shown_y0 = 0, shown_x1 = 1, shown_y1 = 1;
    // A live input with no signal: the picture is blanked and the OSD says so
    bool no_signal = false;
    std::string osd_text; // Set to update text, moved to displayed_ during display
    std::string displayed_osd_text;
    int osd_text_remaining_frames = 0;
    int field_count = 0;
    double stream_seconds = 0.0;             // playback position derived from field_count,
                                             // adjusted for interactive seeks; relative to
                                             // the --seek position (can go negative when
                                             // seeking back across it)
    double stream_seek_offset_seconds = 0.0; // accumulated left/right-arrow seek deltas
    double stream_start_seconds = 0.0;       // the initial --seek position in the input
    std::string last_cursor_string;

    // Loaded subtitle track labels, and which track each of the two display
    // slots shows (-1 = off).  The [ and ] keys cycle the slots.
    std::vector<std::string> subtitle_track_names;
    int subtitle_primary = -1;   // bottom of the frame
    int subtitle_secondary = -1; // top of the frame
    // The CD+G graphics of the digital sound track (LD-G subtitles, karaoke
    // lyrics): the channels drawn (bit n for channel n; channel 0 alone by
    // default, as a player shows it), the channels the disc has used, and
    // the screen as the decoder last rendered it, drawn over the picture
    // below the text subtitles (GraphicsOverlay)
    uint16_t ldg_channels = 1;
    uint16_t ldg_channels_seen = 0;
    bool ldg_present = false; // the track has sent graphics packs (a channel is known only once a tile names it)
    std::shared_ptr<const Decoder::GraphicsFrame> ldg_frame;
    // Wanting graphics has the EFM track demodulated and decoded besides the
    // audio played; a disc that shows none in its first half minute of EFM
    // stops that (set here), until the channels are changed again
    bool ldg_probe_done = false;
    double ldg_probe_seconds = 0; // playback seconds the EFM track has been decoded without graphics

    Decoder::DecodedField last_decoded{};

    // Picture stops (the CAV still-frame code): pause on them unless the
    // user turns it off with the P key; each stop pauses once.  Off from
    // the start on a live input, whose source stops by itself (runPlayer)
    bool honor_picture_stops = true;
    bool repeat = false; // play the input again from its start when it ends (files only)
    std::optional<int64_t> last_picture_stop_offset;

    // A position search in progress (the Up/Down keys, the menu's go-to):
    // the loop performs its seeks, feeds it the frames decoded after each
    // one and shows nothing new until it ends.  search_generation is the
    // reader's seek generation of the pending probe, which the fed frames
    // must match; search_action_pending asks the loop to carry out
    // search->action().
    std::unique_ptr<PositionSearch> position_search;
    uint32_t search_generation = 0;
    bool search_action_pending = false;
    bool search_resume_paused = false; // playback was paused when the search began
    // After a search: the seek generation of where it landed.  Until the
    // displayed frame is of it (the NTSC decoder shows a frame behind the
    // read, so the first one after the landing is the last probe's) nothing
    // is presented or heard.
    std::optional<uint32_t> search_landing_generation;
    // OSD text to show once a frame of the given seek generation is on
    // screen (the search's result, which must not be drawn over the probe
    // image still showing)
    std::string osd_text_pending;
    uint32_t osd_text_pending_generation = 0;
};

#endif //MUSECPP_PLAYERSTATE_H
