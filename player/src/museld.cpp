// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cstring>
#include <algorithm>
#include <filesystem>
#include <format>
#include <charconv>
#include <functional>
#include <chrono>
#include <csignal>
#include <thread>
#include <utility>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#elif defined(__APPLE__)
#  include <mach-o/dyld.h>
#  include <TargetConditionals.h>
#endif

#include <SDL3/SDL.h>
#ifdef __APPLE__
// tvOS: main() becomes the UIKit entry point, and SDL runs the application
// delegate around it (the Xcode scheme's launch arguments arrive as argv).
// No effect on macOS.
#  include <SDL3/SDL_main.h>
#endif

#include "musevk/TimestampQueryPool.h"
#include "musevk/VulkanManager.h"
#include "musevk/CommandPool.h"
#include "logging/StreamLogger.h"
#include "AudioPlayback.h"
#include "CompressedAudioDecoder.h"
#include "FrameReader.h"
#include "TextRenderer.h"
#include "Decoder.h"
#include "PositionSearch.h"
#include "PlayerState.h"
#include "muse/DiscCode.h"
#include "PlayerActions.h"
#include "OsdOverlay.h"
#include "FrameBlitter.h"
#include "DisplayGeometry.h"
#include "FrameExporter.h"
#include "InputController.h"
#include "ui/Menu.h"
#include "ui/MenuOverlay.h"
#include "ui/PlayerMenu.h"
#include "ui/Browser.h"
#include "ui/DirectoryListing.h"
#include "ui/SavedState.h"
#include "SampleCapture.h"
#if defined(__APPLE__) && TARGET_OS_TV
#include "tvos/GpuCheck.h"
#include "tvos/ThermalState.h"
#endif
#include "subtitles/Eia608Decoder.h"
#include "subtitles/SrtParser.h"
#include "subtitles/SubtitleDiscovery.h"
#include "subtitles/SubtitleFont.h"
#include "subtitles/SubtitleOverlay.h"
#include "subtitles/GraphicsOverlay.h"
#include "input/InputReader.h"
#include "input/InputReaderFactory.h"
#include "InputProbe.h"
#include "input/PreparedInput.h"
#include "input/ByteSource.h"
#ifdef HAVE_OCR
# include <map>
# include "ocr/OcrBandCapture.h"
# include "ocr/OcrWorker.h"
# include "ocr/TranslationWorker.h"
#endif
#include "muse/MuseFrameReader.h"
#include "muse/PhaseCorrect16MHzFrameReader.h"
#include "muse/MuseDecoder.h"
#include "muse/MuseConstants.h"
#include <numeric>
#include "sdtv/VideoStandard.h"
#include "sdtv/SdtvFrameReader.h"
#include "sdtv/SdtvDecoder.h"
#include "VideoWriterOptions.h"
#include "CliOptions.h"

#ifdef HAVE_LIBAV
# include "VideoFileWriter.h"
#else
class VideoFileWriter {}; // stub for non-libav builds; never instantiated
#endif

#define INPUT_BUFFER_COUNT 6

using namespace std;

// The subtitle files available for one input file; the [ and ] keys cycle the
// primary (bottom) and secondary (top) display slots through these.
struct SubtitleSetup {
    std::vector<std::pair<std::string, std::string>> files; // {OSD label, path}, alphabetical
    int primary_index = -1; // initial primary track
    bool primary_explicit = false; // ... named by --subtitles (else the discovery's choice)
    std::optional<std::string> font_path;
    double offset_seconds = 0.0; // delays the subtitles (negative shows them earlier)
    // Directory holding the PP-OCR detection and recognition .onnx models;
    // set iff live subtitle OCR is enabled (--ocr)
    std::optional<std::string> ocr_models_dir;
    // OpenAI-compatible server translating the OCR track into a live "OCR-EN"
    // track; set iff --ocr-translate is given
    std::optional<std::string> ocr_translate_url;
    std::string ocr_translate_model; // empty: first model from /v1/models
    std::string ocr_translate_key;   // empty: no Authorization header
    std::string ocr_script = "cjk"; // cjk | latin | any: rows without it are dropped
    std::string ocr_source_language = "Japanese";
    std::string ocr_target_language = "English";
    // Non-empty: save the OCR (and OCR-EN) cues at exit as <stem>.OCR.srt /
    // <stem>.OCR-EN.srt with their original imprint timing (--ocr-write)
    std::string ocr_write_stem;
    // NTSC input: decode the line-21 EIA-608 closed captions into a live "CC"
    // track (MUSE carries none, so the track is not offered there)
    bool ntsc_cc = false;
    // Non-empty: save the CC cues at exit as <stem>.CC.srt (--cc-write)
    std::string cc_write_stem;
    // Start with the CC track in the primary slot (--cc): the captions show
    // from the start without the [ key, which a TV remote does not have
    bool cc_show = false;
    // Non-empty: record the picture signature of the frames played into this
    // file (--signature-write), which a later play of the disc is recognized
    // by to pick its subtitles
    std::string signature_write_path;
};

// Applies live text updates (from the OCR worker or the closed caption
// decoder) to their subtitle track (render thread only).  An update opens a
// cue at its stream time and the next one closes it; near-identical cues split
// by a momentary detection dropout are bridged by reopening the previous
// entry, mirroring tools/subocr/subocr.py.
struct LiveSubtitleFeed {
    static constexpr double c_merge_gap_seconds = 0.7;
    static constexpr double c_open_end = 1e9;          // end of a cue still on screen
    static constexpr double c_max_end_extension = 2.5; // cap on the late-display compensation

    int open_entry = -1;
    double open_display_delay = 0.0; // how late the open cue appeared on screen
    std::vector<std::string> last_lines;
    double last_end = -1e9;
    // Cues with their original imprint timing, unaffected by the display-side
    // lateness compensation below; this is what --ocr-write saves
    std::vector<SubtitleEntry> file_entries;

    void apply(const std::vector<std::string> &lines, double seconds, double now,
               SubtitleTrack &track, SubtitleFont &font) {
        // After a backward seek, drop cues from the abandoned timeline; the
        // rewatched span is re-decoded and re-appended, keeping entries sorted
        while (!track.entries.empty() && track.entries.back().start_seconds > seconds) {
            track.entries.pop_back();
            open_entry = -1;
        }
        while (!file_entries.empty() && file_entries.back().start_seconds > seconds)
            file_entries.pop_back();
        if (open_entry >= 0) {
            // Recognition latency made the cue appear open_display_delay late
            // on screen; keep it up correspondingly longer so its display time
            // is not shortened.  A later cue takes over the screen the moment
            // it is appended, so the overlap is harmless.
            track.entries[open_entry].end_seconds =
                    seconds + std::min(open_display_delay, c_max_end_extension);
            last_lines = track.entries[open_entry].lines;
            last_end = seconds;
            file_entries.push_back({track.entries[open_entry].start_seconds, seconds,
                                    last_lines});
            open_entry = -1;
        }
        if (lines.empty()) return;
        if (!track.entries.empty() && lines == last_lines
            && seconds - last_end <= c_merge_gap_seconds) {
            open_entry = (int)track.entries.size() - 1; // flicker: reopen the previous cue
            track.entries[open_entry].end_seconds = c_open_end;
            if (!file_entries.empty()) file_entries.pop_back(); // re-closed with the full span
            return;
        }
        for (const auto &line : lines)
            font.warmUpLine(utf8ToCodepoints(line));
        track.entries.push_back({seconds, c_open_end, lines});
        open_entry = (int)track.entries.size() - 1;
        open_display_delay = std::max(0.0, now - seconds);
    }

    // Close the still-open cue into the file record at end of playback.
    void finish(double now, SubtitleTrack &track) {
        if (open_entry < 0) return;
        file_entries.push_back({track.entries[open_entry].start_seconds, now,
                                track.entries[open_entry].lines});
        open_entry = -1;
    }
};

// Fields in a row whose MUSE disc code does not fit the table of contents
// kept before the table is taken for another disc's (five frames: a misread
// code or two around a search landing must not drop it)
static constexpr int c_disc_toc_misfit_fields = 10;

#ifdef HAVE_OCR
// The bottom fraction of the frame the OCR watches for burned-in subtitles
static constexpr double c_ocr_band_fraction = 0.28;
// Locates the detection and recognition models in the --ocr directory: the
// .onnx files whose names contain "det" and "rec".
static std::pair<std::string, std::string> findOcrModels(const std::string &dir) {
    std::string det, rec;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".onnx") continue;
        const std::string name = entry.path().filename().string();
        if (name.find("det") != std::string::npos) det = entry.path().string();
        else if (name.find("rec") != std::string::npos) rec = entry.path().string();
    }
    return {det, rec};
}

// Correlates translated cues with their Japanese originals and applies them to
// the live "OCR-EN" track.  An English cue inherits its Japanese cue's span:
// the translation typically arrives well before the cue leaves the screen, and
// the entry's start lying slightly in the past makes it display immediately.
struct TranslatedSubtitleFeed {
    struct Span { double start; double end; }; // end < 0: cue still on screen

    struct OpenEn {
        int index;            // index of the open-ended EN entry
        double display_delay; // how late its translation appeared on screen
    };

    long next_id = 1;
    long open_id = 0;           // ja cue currently on screen
    std::map<long, Span> spans; // cues whose translation is pending or open
    std::map<long, OpenEn> open_en_entries;
    std::vector<SubtitleEntry> file_entries; // original imprint timing, for --ocr-write

    // Track the ja-side update; returns the id to submit for translation
    // (0 = nothing new to translate).
    long onOcrUpdate(const OcrWorker::Update &update, SubtitleTrack &en_track) {
        // Backward seek: mirror LiveSubtitleFeed's truncation, and forget
        // pending cues from the abandoned timeline so late translations of
        // them are not applied
        if (!en_track.entries.empty() && en_track.entries.back().start_seconds > update.seconds) {
            while (!en_track.entries.empty()
                   && en_track.entries.back().start_seconds > update.seconds)
                en_track.entries.pop_back();
            std::erase_if(open_en_entries, [&](const auto &kv) {
                return kv.second.index >= (int)en_track.entries.size();
            });
            std::erase_if(spans, [&](const auto &kv) {
                return kv.second.start > update.seconds;
            });
            while (!file_entries.empty() && file_entries.back().start_seconds > update.seconds)
                file_entries.pop_back();
            if (open_id && !spans.count(open_id)) open_id = 0;
        }
        if (open_id) {
            if (auto it = open_en_entries.find(open_id); it != open_en_entries.end()) {
                // Same lateness compensation as the ja track: the translation
                // appeared display_delay late, so let it linger as long
                auto &entry = en_track.entries[it->second.index];
                entry.end_seconds = update.seconds
                        + std::min(it->second.display_delay, LiveSubtitleFeed::c_max_end_extension);
                file_entries.push_back({entry.start_seconds, update.seconds, entry.lines});
                open_en_entries.erase(it);
                spans.erase(open_id); // translated and closed: done
            } else {
                spans[open_id].end = update.seconds; // translation still pending
            }
            open_id = 0;
        }
        if (update.lines.empty()) return 0;
        const long id = next_id++;
        spans[id] = {update.seconds, -1.0};
        open_id = id;
        return id;
    }

    struct Applied {
        double start;        // the cue's start time
        double late_seconds; // > 0: cue had left the screen this long before
                             // its translation arrived (shown for a grace
                             // period from now instead)
    };

    // Applies one finished translation.  `now` is the current stream time: a
    // translation can arrive after its cue already left the screen (OCR +
    // translation latency exceeding the cue duration), and is then shown from
    // now for a bounded grace period instead of being appended entirely in the
    // past and never displaying.
    std::optional<Applied> onTranslation(const TranslationWorker::Result &result, double now,
                                         SubtitleTrack &en_track, SubtitleFont &font) {
        auto it = spans.find(result.id);
        if (it == spans.end() || result.lines.empty()) return std::nullopt;
        const Span span = it->second;
        // A backward seek may have replayed earlier cues since: keep sorted
        if (!en_track.entries.empty()
            && span.start < en_track.entries.back().start_seconds) {
            spans.erase(it);
            return std::nullopt;
        }
        double end = span.end < 0 ? LiveSubtitleFeed::c_open_end : span.end;
        double late_seconds = 0.0;
        if (span.end >= 0 && now >= span.end) {
            late_seconds = now - span.end;
            end = now + std::min(2.5, span.end - span.start);
        }
        for (const auto &line : result.lines)
            font.warmUpLine(utf8ToCodepoints(line));
        en_track.entries.push_back({span.start, end, result.lines});
        if (span.end < 0) {
            open_en_entries[result.id] = {(int)en_track.entries.size() - 1,
                                          std::max(0.0, now - span.start)};
        } else {
            file_entries.push_back({span.start, span.end, result.lines});
            spans.erase(it);
        }
        return Applied{span.start, late_seconds};
    }

    // Close still-open cues into the file record at end of playback.
    void finish(double now, SubtitleTrack &en_track) {
        for (const auto &[id, open] : open_en_entries)
            file_entries.push_back({en_track.entries[open.index].start_seconds, now,
                                    en_track.entries[open.index].lines});
        open_en_entries.clear();
    }
};
#endif

// "English" -> "EN": the short code naming the translated OCR track and its
// saved file ("OCR-EN", <input>.OCR-EN.srt).
static std::string languageCode(const std::string &language) {
    std::string code;
    for (char c : language) {
        if (code.size() == 2) break;
        if (isalpha((unsigned char)c)) code += (char)toupper((unsigned char)c);
    }
    return code.empty() ? "XX" : code;
}

// Returns the other type the content watch found, when the loop ended for
// that; nullopt when the input ended or the user quit
// The CD+G channel mask of a settings list ("0,1", or off) and back; a list
// that is not channels 0-15 is refused
static uint16_t ldgChannelsFromList(const std::string &list) {
    if (list == "off")
        return 0;
    uint16_t mask = 0;
    size_t at = 0;
    while (at <= list.size()) {
        const size_t end = std::min(list.find(',', at), list.size());
        const std::string part = list.substr(at, end - at);
        int c = -1;
        if (part.empty() || std::from_chars(part.data(), part.data() + part.size(), c).ptr != part.data() + part.size()
            || c < 0 || c > 15)
            throw std::runtime_error(std::format("'{}' is not a list of LD-G channels 0-15 (or off)", list));
        mask |= (uint16_t)(1 << c);
        at = end + 1;
    }
    return mask;
}

static constexpr double c_ldg_probe_seconds = 15;

static std::string ldgChannelsList(uint16_t mask) {
    std::string list;
    for (int c = 0; c < 16; c++)
        if (mask & (1 << c))
            list += std::format("{}{}", list.empty() ? "" : ",", c);
    return list.empty() ? "off" : list;
}

static std::optional<InputProbeResult::Type> runPlayer(Logger &log,
                      musevk::VulkanManager &manager,
                      Decoder &decoder,
                      ReaderControls &reader_controls,
                      SDL_Window *window,
                      bool full_screen, bool no_keys,
                      AspectMode initial_aspect_mode,
                      const PictureFormat &picture_format,
                      bool initial_full_image, double initial_overscan,
                      bool start_paused,
                      Decoder::FieldInterpolationMode initial_field_interpolation_mode,
                      bool initial_use_3d_comb,
                      bool initial_click_repair,
                      bool initial_film_mode,
                      Decoder::TemporalNr initial_temporal_nr,
                      bool initial_edge_directed,
                      Decoder::CxMode initial_cx_mode,
                      Decoder::BlackLevelMode initial_black_level_mode,
                      float initial_tint_degrees,
                      DropoutMode dropout_mode,
                      AudioTrack audio_track, bool audio_fallback,
                      bool is_muse,
                      SavedState &saved_state, const std::string &input_name,
                      const DiscSettings &given, const std::optional<DiscSettings> &carried,
                      std::optional<DiscSettings> &settings_at_end,
                      std::optional<std::string> &open_next,
                      bool benchmark_shaders,
                      bool output_yuv,
                      const std::unique_ptr<VideoFileWriter> &vfw,
                      AudioPlayback *audio_playback,
                      const std::string &executable_dir,
                      const SubtitleSetup &subtitle_setup,
                      const std::optional<std::string> &export_frame_filename,
                      double export_frame_after_seconds,
                      double write_duration_seconds,
                      double seconds_per_iteration,
                      int pace_slack_fields,
                      double initial_seek_seconds,
                      std::optional<PositionSearch::Target> start_position, bool returns_to_browser) {
    vk::Device &device = manager.getDevice();
    std::optional<InputProbeResult::Type> switched;

    // A unique handle: released on every exit path, an exception's unwinding
    // included (as a raw handle it leaked whenever the player loop threw)
    vk::UniqueSemaphore image_available_semaphore_holder = device.createSemaphoreUnique(vk::SemaphoreCreateInfo{});
    const vk::Semaphore image_available_semaphore = image_available_semaphore_holder.get();

    {
        musevk::CommandPool command_pool(manager);
        auto command_buffer = command_pool.createCommandBuffer();
        command_buffer->setTimelineLabel("show");
        TextRenderer text_renderer(executable_dir, manager, command_pool);

        auto images = decoder.getResultImages();
        const auto src_dims = decoder.getSourceDimensions();

        PlayerState state;
        state.stream_start_seconds = initial_seek_seconds;
        // A live source has a transport of its own: a disc player feeding
        // museld stops on the picture stop itself, and a pause here on top
        // of it would have to be released separately (and again on every
        // frame while the player sits on its still).  P turns them on.
        state.honor_picture_stops = !reader_controls.input_is_live;
        state.paused_countdown = start_paused ? 5 : 0;
        state.field_interpolation_mode = initial_field_interpolation_mode;
        state.use_3d_comb = initial_use_3d_comb;
        state.click_repair = initial_click_repair;
        state.film_mode = initial_film_mode;
        state.temporal_nr = initial_temporal_nr;
        state.edge_directed = initial_edge_directed;
        state.analog_cx_mode = initial_cx_mode;
        state.black_level_mode = initial_black_level_mode;
        state.tint_degrees = initial_tint_degrees;
        state.aspect_mode = initial_aspect_mode;
        state.picture_format = picture_format;
        state.full_image = initial_full_image;
        state.overscan = initial_overscan;
        // The disc settings -- the aspect, the overscan, the audio track, the
        // black level, the tint, the CX mode and the channels heard (the subtitle choice below, once
        // the tracks exist) -- by how recent the intent is, each set a partial
        // one that fills only the fields it holds: over the defaults, what the
        // disc was last played with, then the options given on this command
        // line, then what the keys changed on the previous input of this run (a
        // disc's other side is usually played next).  The other decode toggles
        // and full screen start from their defaults every time
        const auto apply_settings = [&](const DiscSettings &d, const char *why) {
            static const std::pair<const char *, AspectMode> aspects[] = {
                    {"normal", AspectMode::eNormal}, {"zoom", AspectMode::eZoom},
                    {"squeeze", AspectMode::eSqueeze}, {"stretch", AspectMode::eStretch}};
            for (const auto &[name, mode] : aspects)
                if (d.aspect == name && (mode != AspectMode::eSqueeze || picture_format.can_squeeze))
                    state.aspect_mode = mode;
            if (d.overscan == "full") {
                state.full_image = true;
            } else if (!d.overscan.empty()) {
                state.full_image = false;
                state.overscan = std::clamp(atof(d.overscan.c_str()), 0.0, 0.1);
            }
            AudioTrack track = audio_track;
            if (d.audio == "default") track = AudioTrack::eDefault;
            else if (d.audio == "efm") track = AudioTrack::eEfm;
            else if (d.audio == "ac3" && reader_controls.has_ac3_audio) track = AudioTrack::eAc3;
            if (track != audio_track && reader_controls.setAudioTrack) {
                audio_track = track;
                reader_controls.setAudioTrack(audio_track);
            }
            if (d.black_level == "auto") state.black_level_mode = Decoder::BlackLevelMode::eAuto;
            else if (d.black_level == "m") state.black_level_mode = Decoder::BlackLevelMode::eM;
            else if (d.black_level == "j") state.black_level_mode = Decoder::BlackLevelMode::eJ;
            if (d.cx == "auto") state.analog_cx_mode = Decoder::CxMode::eAuto;
            else if (d.cx == "off") state.analog_cx_mode = Decoder::CxMode::eOff;
            else if (d.cx == "on") state.analog_cx_mode = Decoder::CxMode::eOn;
            if (!d.tint.empty())
                state.tint_degrees = std::clamp((float)atof(d.tint.c_str()), -PlayerActions::c_tint_range, PlayerActions::c_tint_range);
            if (d.channels == "stereo") state.audio_channel_mode = AudioChannelMode::eStereo;
            else if (d.channels == "left") state.audio_channel_mode = AudioChannelMode::eLeft;
            else if (d.channels == "right") state.audio_channel_mode = AudioChannelMode::eRight;
            if (d.repeat == "on") state.repeat = !reader_controls.input_is_live;
            else if (d.repeat == "off") state.repeat = false;
            if (!d.ldg.empty())
                state.ldg_channels = ldgChannelsFromList(d.ldg);
            std::string fields;
            for (const auto &[name, value] : {std::pair{"aspect", &d.aspect}, std::pair{"overscan", &d.overscan},
                                              std::pair{"audio", &d.audio}, std::pair{"subtitles", &d.subtitle},
                                              std::pair{"second subtitles", &d.subtitle2}, std::pair{"black level", &d.black_level},
                                              std::pair{"CX", &d.cx}, std::pair{"tint", &d.tint},
                                              std::pair{"channels", &d.channels}, std::pair{"repeat", &d.repeat},
                                              std::pair{"LD-G channels", &d.ldg}})
                if (!value->empty())
                    fields += std::format("{}{} {}", fields.empty() ? "" : ", ", name, *value);
            log.info(eApplication, std::format("{}: {}", why, fields));
        };
        if (sample_capture::isSample(input_name))
            apply_settings(sample_capture::settings(), "The sample capture's own settings");
        const std::optional<DiscSettings> remembered = saved_state.discSettings(input_name);
        if (remembered)
            apply_settings(*remembered, "Remembered for this disc");
        if (!given.empty())
            apply_settings(given, "Given on the command line");
        if (carried)
            apply_settings(*carried, "Carried over from the previous input");
        // The settings as they stand now and at the end, for recording what
        // differs from the defaults and carrying what the keys change
        const auto settings_now = [&] {
            DiscSettings d;
            d.aspect = state.aspect_mode == AspectMode::eZoom ? "zoom" : state.aspect_mode == AspectMode::eSqueeze ? "squeeze"
                     : state.aspect_mode == AspectMode::eStretch ? "stretch" : "normal";
            d.overscan = state.full_image ? "full" : std::format("{:g}", state.overscan);
            d.audio = audio_track == AudioTrack::eEfm ? "efm" : audio_track == AudioTrack::eAc3 ? "ac3" : "default";
            const auto slot_label = [&](int slot) {
                return slot < 0 ? std::string("off")
                     : slot < (int)state.subtitle_track_names.size() ? state.subtitle_track_names[(size_t)slot] : std::string();
            };
            if (!state.subtitle_track_names.empty()) {
                d.subtitle = slot_label(state.subtitle_primary);
                d.subtitle2 = slot_label(state.subtitle_secondary);
            }
            d.black_level = state.black_level_mode == Decoder::BlackLevelMode::eM ? "m"
                          : state.black_level_mode == Decoder::BlackLevelMode::eJ ? "j" : "auto";
            d.cx = state.analog_cx_mode == Decoder::CxMode::eOff ? "off"
                 : state.analog_cx_mode == Decoder::CxMode::eOn ? "on" : "auto";
            d.tint = std::format("{:g}", state.tint_degrees);
            d.channels = state.audio_channel_mode == AudioChannelMode::eLeft ? "left"
                       : state.audio_channel_mode == AudioChannelMode::eRight ? "right" : "stereo";
            d.repeat = state.repeat ? "on" : "off";
            d.ldg = ldgChannelsList(state.ldg_channels);
            return d;
        };
        // The fields of a that differ from b
        const auto settings_diff = [](const DiscSettings &a, const DiscSettings &b) {
            DiscSettings d;
            if (a.aspect != b.aspect) d.aspect = a.aspect;
            if (a.overscan != b.overscan) d.overscan = a.overscan;
            if (a.audio != b.audio) d.audio = a.audio;
            if (a.subtitle != b.subtitle) d.subtitle = a.subtitle;
            if (a.subtitle2 != b.subtitle2) d.subtitle2 = a.subtitle2;
            if (a.black_level != b.black_level) d.black_level = a.black_level;
            if (a.cx != b.cx) d.cx = a.cx;
            if (a.tint != b.tint) d.tint = a.tint;
            if (a.channels != b.channels) d.channels = a.channels;
            if (a.repeat != b.repeat) d.repeat = a.repeat;
            if (a.ldg != b.ldg) d.ldg = a.ldg;
            return d;
        };
        DiscSettings start_settings = settings_now();   // the subtitle fields are filled once the tracks exist
        DiscSettings default_settings{"normal", "0", "default", "", "", "auto", "auto", "0", "stereo", "off", "0"};

        OsdOverlay osd;
        FrameBlitter blitter;
        InputController input(log, no_keys);
        // The on-screen menu: the same settings as the keys, for the remote
        // (M on a keyboard, the Menu button on tvOS); a quit from its root
        bool menu_quit = false;
#if defined(__APPLE__) && TARGET_OS_TV
        constexpr bool is_tvos = true;
#else
        constexpr bool is_tvos = false;
#endif
        Menu menu;
        MenuOverlay menu_overlay;
        // The browser's pages first, so the root can link to them
        Browser browser(menu, saved_state, !is_tvos, [&open_next, &menu](const std::string &location) {
            open_next = location;
            menu.close();
        });
        if (const auto sample = sample_capture::locate(executable_dir))
            browser.setSample(sample_capture::c_label, *sample);
        MenuPage *contents_page = nullptr;
        buildPlayerMenu(menu, PlayerMenuBindings{state, reader_controls, dropout_mode, audio_track, full_screen, window,
                                                 log, is_muse, is_tvos, returns_to_browser, &menu_quit, &contents_page},
                        browser.openPage());
        input.setMenu(&menu);
        if (const char *open_page = getenv("MUSELD_MENU_OPEN"); open_page != nullptr) {
            // A screenshot or a test run: start with the menu up, on the root or on
            // the page named (MUSELD_MENU_OPEN=Picture), or with an item of a page
            // selected (MUSELD_MENU_OPEN="Playback/Go to time...")
            menu.open();
            std::string path = open_page;
            while (!path.empty()) {
                const size_t slash = path.find('/');
                const std::string label = path.substr(0, slash);
                path = slash == std::string::npos ? std::string() : path.substr(slash + 1);
                for (const auto &line : menu.lines()) {
                    if (line.label == label) {
                        menu.handleKey(MenuKey::eSelect);
                        break;
                    }
                    menu.handleKey(MenuKey::eDown);
                }
            }
        }
        FrameExporter frame_exporter(log, manager, command_pool);

        // All tracks are parsed and warmed into the shared glyph atlas up front,
        // so the [ and ] keys can switch tracks without any loading hitch.  The
        // OCR feature adds a live track to the same list; its entries (and
        // glyphs) arrive during playback, so the display path is shared between
        // file and live subtitles.
        std::unique_ptr<SubtitleOverlay> subtitle_primary_overlay;
        std::unique_ptr<SubtitleOverlay> subtitle_secondary_overlay;
        // The digital sound track's CD+G graphics (SDTV discs)
        std::unique_ptr<GraphicsOverlay> graphics_overlay;
        if (!is_muse)
            graphics_overlay = std::make_unique<GraphicsOverlay>(log, executable_dir, manager);
        std::shared_ptr<std::vector<SubtitleTrack>> subtitle_tracks;
        std::shared_ptr<SubtitleFont> subtitle_font;
        int ocr_track_index = -1;
        int ocr_en_track_index = -1;
        int cc_track_index = -1;
        if (!subtitle_setup.files.empty() || subtitle_setup.ocr_models_dir
            || subtitle_setup.ntsc_cc) {
            try {
                auto tracks = std::make_shared<std::vector<SubtitleTrack>>();
                for (const auto &[label, path] : subtitle_setup.files) {
                    auto entries = loadSubtitleFile(path);
                    log.info(eApplication, std::format("Loaded {} subtitle entries from {} [{}]",
                                                       entries.size(), path, label));
                    tracks->push_back({label, std::move(entries)});
                }
                if (subtitle_setup.ntsc_cc) {
                    cc_track_index = (int)tracks->size();
                    tracks->push_back({"CC", {}});
                }
                if (subtitle_setup.ocr_models_dir) {
                    ocr_track_index = (int)tracks->size();
                    tracks->push_back({"OCR", {}});
                    if (subtitle_setup.ocr_translate_url) {
                        ocr_en_track_index = (int)tracks->size();
                        tracks->push_back({"OCR-" + languageCode(subtitle_setup.ocr_target_language), {}});
                    }
                }
                std::filesystem::path font_path = subtitle_setup.font_path
                    ? std::filesystem::path(*subtitle_setup.font_path)
                    : std::filesystem::path(executable_dir) / "fonts" / "NotoSansJP-Regular.ttf";
                const int frame_h = (int)decoder.getResultImages().out_image->getHeight();
                const int pixel_height = std::max(20, frame_h / 12);
                auto font = std::make_shared<SubtitleFont>(log, font_path, pixel_height, picture_format.pixel_aspect,
                                                           manager, command_pool);
                for (const auto &track : *tracks)
                    for (const auto &e : track.entries)
                        for (const auto &line : e.lines)
                            font->warmUpLine(utf8ToCodepoints(line));
                font->finalizeAtlas(command_pool);
                subtitle_primary_overlay = std::make_unique<SubtitleOverlay>(
                    log, tracks, font, false, subtitle_setup.offset_seconds, executable_dir, manager, command_pool);
                subtitle_secondary_overlay = std::make_unique<SubtitleOverlay>(
                    log, tracks, font, true, subtitle_setup.offset_seconds, executable_dir, manager, command_pool);
                for (const auto &track : *tracks)
                    state.subtitle_track_names.push_back(track.label);
                // With no file track chosen, the translated OCR track (when
                // enabled) beats the raw Japanese one as the default
                state.subtitle_primary = subtitle_setup.primary_index >= 0
                    ? subtitle_setup.primary_index
                    : (ocr_en_track_index >= 0 ? ocr_en_track_index : ocr_track_index);
                if (state.subtitle_primary < 0 && subtitle_setup.cc_show && cc_track_index >= 0)
                    state.subtitle_primary = cc_track_index;
                // The disc's remembered tracks, by their labels ("off" is a choice too)
                const auto remembered_slot = [&](const std::string &label, int &slot) {
                    if (label == "off") { slot = -1; return; }
                    for (size_t i = 0; i < state.subtitle_track_names.size(); i++)
                        if (state.subtitle_track_names[i] == label)
                            slot = (int)i;
                };
                default_settings.subtitle = state.subtitle_primary >= 0 ? state.subtitle_track_names[(size_t)state.subtitle_primary] : "off";
                default_settings.subtitle2 = "off";
                const std::string given_label = subtitle_setup.primary_explicit && subtitle_setup.primary_index >= 0
                                              ? state.subtitle_track_names[(size_t)subtitle_setup.primary_index] : std::string();
                const std::optional<DiscSettings> given_slots = given_label.empty() ? std::nullopt
                                                              : std::optional<DiscSettings>(DiscSettings{"", "", "", given_label, "", "", "", ""});
                for (const auto *d : {&remembered, &given_slots, &carried})
                    if (*d) {
                        remembered_slot((*d)->subtitle, state.subtitle_primary);
                        remembered_slot((*d)->subtitle2, state.subtitle_secondary);
                    }
                const DiscSettings at_start = settings_now();
                start_settings.subtitle = at_start.subtitle;
                start_settings.subtitle2 = at_start.subtitle2;
                subtitle_tracks = std::move(tracks);
                subtitle_font = std::move(font);
            } catch (const std::exception &x) {
                log.error(eApplication, std::format("Subtitles disabled: {}", x.what()));
                subtitle_primary_overlay.reset();
                subtitle_secondary_overlay.reset();
                subtitle_tracks.reset();
                subtitle_font.reset();
                ocr_track_index = -1;
                ocr_en_track_index = -1;
                cc_track_index = -1;
                state.subtitle_track_names.clear();
                state.subtitle_primary = state.subtitle_secondary = -1;
            }
        }

        // Line-21 closed captions: byte pairs arrive with the decoded fields
        // and turn into cues on the live "CC" track, on this thread like the
        // OCR updates.
        Eia608Decoder cc_decoder(log);
        LiveSubtitleFeed cc_feed;
        double cc_last_seconds = -1e9;
#ifdef HAVE_LIBAV
        // The cues written to the --write file's caption stream so far.  A
        // cue goes in once it is settled: the feed reopens a cue the same
        // text repeats within its merge gap, so the record is final only
        // that long after a cue's end (a cue dropped by a backward seek
        // stays in the file; a write run does not seek)
        size_t cc_written = 0;
        const auto writeSettledCaptions = [&](bool all) {
            if (!vfw) return;
            cc_written = std::min(cc_written, cc_feed.file_entries.size());
            while (cc_written < cc_feed.file_entries.size()) {
                const auto &e = cc_feed.file_entries[cc_written];
                if (!all && e.end_seconds + LiveSubtitleFeed::c_merge_gap_seconds > state.stream_seconds)
                    break;
                vfw->addClosedCaption(e.start_seconds, e.end_seconds, state.stream_seconds, e.lines);
                cc_written++;
            }
        };
#endif

#ifdef HAVE_OCR
        // The OCR worker is owned here, directly by the render thread; band
        // samples go out and text updates come back between frames, so all
        // track and glyph-atlas mutation happens on this thread.
        std::unique_ptr<OcrWorker> ocr_worker;
        std::unique_ptr<OcrBandCapture> ocr_band_capture;
        std::unique_ptr<TranslationWorker> ocr_translator;
        LiveSubtitleFeed ocr_feed;
        TranslatedSubtitleFeed ocr_translated_feed;
        int ocr_sample_countdown = 0;
        const int ocr_sample_every = std::max(1, (int)std::round(1.0 / (3.0 * seconds_per_iteration)));
        if (ocr_track_index >= 0) {
            auto [det_model, rec_model] = findOcrModels(*subtitle_setup.ocr_models_dir);
            if (det_model.empty() || rec_model.empty()) {
                log.error(eApplication, std::format("OCR disabled: no det/rec .onnx models in {}",
                                                    *subtitle_setup.ocr_models_dir));
                ocr_track_index = -1;
            } else {
                const OcrScriptFilter script_filter =
                        subtitle_setup.ocr_script == "latin" ? OcrScriptFilter::eLatin
                        : subtitle_setup.ocr_script == "any" ? OcrScriptFilter::eAny
                                                             : OcrScriptFilter::eCjk;
                ocr_worker = std::make_unique<OcrWorker>(log, det_model, rec_model, script_filter);
                ocr_band_capture = std::make_unique<OcrBandCapture>(manager, command_pool,
                                                                    c_ocr_band_fraction);
                if (ocr_en_track_index >= 0)
                    ocr_translator = std::make_unique<TranslationWorker>(
                            log, *subtitle_setup.ocr_translate_url,
                            subtitle_setup.ocr_translate_model, subtitle_setup.ocr_translate_key,
                            subtitle_setup.ocr_source_language,
                            subtitle_setup.ocr_target_language);
            }
        }
#endif

        auto t0 = chrono::high_resolution_clock::now();
        int disc_code_logged_minute = 0; // minute 0 is not logged: the decoder is still locking
        std::string disc_code_logged;    // M4: the last disc code logged, one line per change

        // Real-time pacing where the swap chain's vsync cannot provide it:
        // the loop presents one field per refresh, which is real time for
        // 60 Hz material on a 60 Hz display but 20 % fast for PAL's 50
        // fields/s.  Each decoded field then waits for its stream time
        // against this wall clock, re-based whenever a loop iteration does
        // not advance the stream (a pause, an input timeout).
        auto pace_origin = chrono::steady_clock::now();
        int64_t paced_fields = 0;
        int fallback_verify_until = -1; // the field count by which a provisional switch to EFM must have locked

        // The tracks a --write file takes besides the one played, decoded
        // alongside it (the reader demodulates them, set by process_file)
        std::vector<AudioTrack> extra_tracks;
#ifdef HAVE_LIBAV
        if (vfw)
            for (const auto &stream : vfw->audioStreams())
                extra_tracks.push_back(stream.track);
#endif
        // --signature-write: the signature of every frame read goes to the
        // file as it is played
        std::unique_ptr<disc_signature::Writer> signature_writer;
        if (!subtitle_setup.signature_write_path.empty()) {
            const double fps = reader_controls.frames_per_second;
            const auto header = is_muse ? disc_signature::Header::forStandard(disc_signature::Standard::eMuse, 30, 1)
                    : fps < 27 ? disc_signature::Header::forStandard(disc_signature::Standard::ePal, 25, 1)
                    : disc_signature::Header::forStandard(disc_signature::Standard::eNtsc, 30000, 1001);
            try {
                signature_writer = std::make_unique<disc_signature::Writer>(subtitle_setup.signature_write_path, header);
            } catch (const std::exception &x) {
                throw std::runtime_error(std::format("--signature-write: {}", x.what()));
            }
        }
        // The tracks decoded besides the one played: the file's, and the EFM
        // track whenever its graphics are wanted (the reader demodulates it then)
        const auto wanted_extra_tracks = [&] {
            std::vector<AudioTrack> tracks = extra_tracks;
            if (!is_muse && state.ldg_channels && (state.ldg_present || !state.ldg_probe_done)
                && audio_track != AudioTrack::eEfm
                && std::find(tracks.begin(), tracks.end(), AudioTrack::eEfm) == tracks.end())
                tracks.push_back(AudioTrack::eEfm);
            return tracks;
        };
        std::vector<AudioTrack> demodulated_extra_tracks = extra_tracks; // what the reader was last told
        const auto update_extra_tracks = [&] {
            const auto wanted = wanted_extra_tracks();
            if (wanted != demodulated_extra_tracks && reader_controls.setExtraAudioTracks) {
                reader_controls.setExtraAudioTracks(wanted);
                demodulated_extra_tracks = wanted;
            }
        };
        update_extra_tracks();
        auto make_controls = [&](bool redo) {
            update_extra_tracks();
            return Decoder::DecodeControls{
                    audio_track,
                    state.analog_cx_mode,
                    state.field_interpolation_mode,
                    redo,
                    state.use_3d_comb,
                    state.film_mode,
                    dropout_mode,
                    output_yuv,
                    state.black_level_mode,
                    // metadata_only: a probe; a redo during the search is the
                    // one clean decode of the displayed field it starts with
                    state.position_search != nullptr && !redo,
                    state.temporal_nr,
                    state.edge_directed,
                    wanted_extra_tracks(),
                    signature_writer != nullptr,
                    state.tint_degrees,
                    state.click_repair,
                    state.ldg_channels,
            };
        };

        // Moves playback to an input sample offset and keeps the stream clock
        // (the subtitle fallback time base) in step: afterwards the stream
        // position reads as the file position of that offset.  Returns false
        // when the reader cannot seek there.
        auto seekToInputSample = [&](int64_t offset) -> bool {
            if (!reader_controls.seekToInputSample || reader_controls.samples_per_second <= 0)
                return false;
            const auto generation = reader_controls.seekToInputSample(offset);
            if (!generation)
                return false;
            state.search_generation = *generation;
            const double file_seconds = (double)offset / reader_controls.samples_per_second;
            state.stream_seek_offset_seconds = file_seconds - state.stream_start_seconds
                                               - state.field_count * seconds_per_iteration;
            return true;
        };

        // Carries out the position search's pending action.  The search ends
        // where the position was found, or back where it started on failure.
        auto runPositionSearchAction = [&]() {
            using Kind = PositionSearch::Action::Kind;
            const auto &action = state.position_search->action();
            switch (action.kind) {
                case Kind::eWait:
                    break;
                case Kind::eSeek:
                    if (!seekToInputSample(action.offset)) {
                        // A reader that can seek but was refused this position
                        // (the input's end, a container limit) stays put
                        state.osd_text = reader_controls.seekToInputSample && reader_controls.samples_per_second > 0
                                         ? "SEEK FAILED" : "SEARCH NOT AVAIL";
                        state.position_search.reset();
                        break;
                    }
                    state.osd_text = "SEARCH";
                    break;
                case Kind::eDone:
                case Kind::eFailed: {
                    const bool found = action.kind == Kind::eDone;
                    const int64_t destination = found ? action.seek_offset : state.position_search->originOffset();
                    const std::string name = PositionSearch::describe(state.position_search->target().kind, action.value);
                    log.info(eApplication, found
                             ? std::format("Position search: {} found at input sample {} after {} probes",
                                           name, action.offset, state.position_search->probes())
                             : std::format("Position search: {} after {} probes, returning to input sample {}",
                                           action.reason, state.position_search->probes(), destination));
                    if (seekToInputSample(destination)) {
                        state.search_landing_generation = state.search_generation;
                    } else if (state.search_resume_paused) {
                        // Nothing to wait for: back to the pause from here
                        state.paused_countdown = 5;
                        state.search_resume_paused = false;
                    }
                    // Shown with the first frame from there, not on the probe image.
                    // A search begun paused goes back to the pause once that frame
                    // is shown (below), not now: a countdown from here ran out
                    // before the landing frame was decoded on the Apple TV, whose
                    // serial FLAC reader takes longer over a seek, and the paused
                    // loop then decoded nothing more -- SEARCH stayed on the
                    // screen until the viewer resumed by hand (2026-11-25)
                    state.osd_text_pending = found ? name : action.reason;
                    state.osd_text_pending_generation = state.search_generation;
                    state.position_search.reset();
                    break;
                }
            }
        };

        // Keys pressed while the input was opening (a second or two from the
        // browser) are not meant for the player: dropped before the first poll
        input.discardPending();
        bool opening_announced = false;
        bool search_holds_input_end = false;
        int search_idle_at_end = 0; // input timeouts in a row with the reader waiting at the end
        while ((state.paused && !state.redo_last_field)
               || decoder.next(make_controls(state.redo_last_field), state.last_decoded)) {

            // A position search owns the decoder while it runs: its probe
            // frames are not played (no clock, picture, audio, captions or
            // file output), only read for their disc code
            const bool searching = state.position_search != nullptr;
            if (state.search_landing_generation && state.last_decoded.decoded
                && state.last_decoded.seek_generation == *state.search_landing_generation) {
                state.search_landing_generation.reset();
                log.debug(eApplication, std::format("Position search: landed, the frame at input sample {} is shown",
                                                    state.last_decoded.disc_info_input_offset));
                if (state.search_resume_paused) {
                    // This field and the frame's other one, then the pause: on
                    // the frame searched for (five fields paused two frames past it)
                    state.paused_countdown = 2;
                    state.search_resume_paused = false;
                }
            }
            // The picture, sound and everything that follows them are held
            // back while a search runs and until its landing frame is the
            // one displayed (a function: --chapter starts a search below)
            auto hidden = [&state] { return state.position_search != nullptr || state.search_landing_generation.has_value(); };
            // A probe near the end of a capture may find no signal there and
            // run into the end of the input, which would finish the reader:
            // it waits there instead while a search is on
            // Repeat holds it there too, and seeks back to the start once the
            // reader waits at the end with nothing more decoded; turning
            // repeat off at the end releases the hold, and the input ends
            const bool hold_input_end = searching || (state.repeat && !reader_controls.input_is_live);
            if (hold_input_end != search_holds_input_end && reader_controls.holdAtInputEnd) {
                reader_controls.holdAtInputEnd(hold_input_end);
                search_holds_input_end = hold_input_end;
            }
            if (!searching && state.repeat && !state.last_decoded.decoded
                && reader_controls.atInputEnd && reader_controls.atInputEnd()) {
                log.info(eApplication, "Repeat: the input ended, playing it again from the start");
                if (!PlayerActions::seekBy(state, reader_controls, -1e12))
                    state.repeat = false; // an input that cannot seek ends as it would
            }

            // A live input that now carries another type: this player is
            // done, the caller starts one for that type on the same stream
            if (reader_controls.otherTypeDetected)
                if (auto other = reader_controls.otherTypeDetected()) {
                    switched = other;
                    break;
                }
            if (reader_controls.signalPresent)
                state.no_signal = !reader_controls.signalPresent();

            // Taken out of the field once written: a pass that does not
            // decode (paused) sees the same field again
            if (signature_writer && state.last_decoded.signature) {
                signature_writer->append(*state.last_decoded.signature);
                state.last_decoded.signature.reset();
            }

            // Only fields that were actually decoded: next() also returns true
            // when the input timed out, and counting those would make
            // --export-frame-at fire early and the frame rate below flattering.
            if (!state.paused && state.last_decoded.decoded && !hidden())
                state.field_count++;
            state.stream_seconds = state.field_count * seconds_per_iteration
                                   + state.stream_seek_offset_seconds;
            // The while condition skipped the decoder on a paused pass without a redo
            state.picture_fresh = !(state.paused && !state.redo_last_field) && state.last_decoded.decoded;
            state.redo_last_field = false;

            // --chapter, --time, --frame: once the disc code carries the
            // coordinate asked for, go there.  Before that every frame is a
            // candidate, and a disc without the code just plays from the start.
            if (start_position && !searching && state.last_decoded.decoded && state.last_decoded.disc_info
                && PositionSearch::coordinate(positionReading(state), start_position->kind)) {
                if (!startPositionSearch(state, reader_controls, log, *start_position))
                    log.warn(eApplication, std::format("{}: {}", PositionSearch::describe(start_position->kind, start_position->value),
                                                       state.osd_text));
                start_position.reset();
            }

            if (!searching && !state.osd_text_pending.empty() && state.last_decoded.decoded
                && state.last_decoded.seek_generation == state.osd_text_pending_generation) {
                state.osd_text = std::move(state.osd_text_pending);
                state.osd_text_pending.clear();
            }

            if (searching) {
                // Frames from before the pending probe's seek (still in the
                // pipeline) say nothing about where it landed
                if (!state.search_action_pending && state.last_decoded.decoded
                    && state.last_decoded.seek_generation == state.search_generation) {
                    if (state.position_search->feed(positionReading(state)).kind != PositionSearch::Action::Kind::eWait)
                        state.search_action_pending = true;
                    search_idle_at_end = 0;
                } else if (!state.search_action_pending && !state.last_decoded.decoded
                           && reader_controls.atInputEnd && reader_controls.atInputEnd()) {
                    // The probe reached the end of the input, and what was
                    // read on the way has had three timeouts to come out as
                    // a frame: there is none
                    if (++search_idle_at_end >= 3) {
                        log.info(eApplication, "Position search: no frame between the probe and the end of the input");
                        if (state.position_search->probeReachedEnd().kind != PositionSearch::Action::Kind::eWait)
                            state.search_action_pending = true;
                        search_idle_at_end = 0;
                    }
                }
                if (state.search_action_pending) {
                    state.search_action_pending = false;
                    search_idle_at_end = 0;
                    runPositionSearchAction();
                }
            } else if (state.honor_picture_stops && !vfw && !export_frame_filename && !no_keys && !state.paused
                       && state.last_decoded.decoded && state.last_decoded.disc_info
                       && state.last_decoded.disc_info->pictureStop()
                       && state.last_decoded.field_parity == 1 // the frame is complete on screen
                       && state.last_picture_stop_offset != state.last_decoded.disc_info_input_offset) {
                // The disc asks for a still here (IEC 60857 10.1.4); once per
                // stop, so resuming plays on through it.  Not under --no-keys:
                // a still that no key can release would hang the run
                state.last_picture_stop_offset = state.last_decoded.disc_info_input_offset;
                state.paused = true;
                state.osd_text = "PICTURE STOP";
                log.info(eApplication, std::format("Picture stop at input sample {}",
                                                   state.last_decoded.disc_info_input_offset));
            }

            // Once a minute of stream time, log the decoded field count against the
            // disc's own time code.  The offset is what to shift .srt files made from
            // a --write render by (whisper times are file-relative), and a changing
            // offset means playback and disc time are drifting apart.
            if (const double stream_seconds = state.field_count * seconds_per_iteration;
                static_cast<int>(stream_seconds / 60.0) != disc_code_logged_minute
                && state.last_decoded.disc_info) {
                disc_code_logged_minute = static_cast<int>(stream_seconds / 60.0);
                if (auto disc_seconds = state.last_decoded.disc_info->playbackTimeSeconds()) {
                    log.info(eApplication,
                             std::format("Stream {:.2f} s ({} fields), disc code {:.2f} s, offset {:+.2f} s",
                                         stream_seconds, state.field_count, *disc_seconds,
                                         *disc_seconds - stream_seconds));
                }
            }

            // M4: every change of the disc code with its input offset, to find a disc
            // frame in a capture
            if (log.isEnabled(eDebug, eApplication) && state.last_decoded.disc_info) {
                std::string code;
                for (const auto &line : state.last_decoded.disc_info->asStrings())
                    code += (code.empty() ? "" : "; ") + line;
                if (code != disc_code_logged) {
                    disc_code_logged = code;
                    log.debug(eApplication, std::format("disc code at input offset {} ({:.3f} s): {}",
                                                        state.last_decoded.disc_info_input_offset,
                                                        state.field_count * seconds_per_iteration, code));
                }
            }

            // The MUSE table of contents, from the lead-in: kept, and logged
            // when it arrives or a better read of it comes.  A lead-in whose
            // table disagrees with the one kept is another disc's (a capture
            // of several discs, a live input over a disc change) and replaces
            // it whatever its read, and a run of programme frames that do not
            // fit the table kept (past the side's last frame, or outside their
            // chapter's span) drops it, for a cut straight into another disc's
            // programme.  A player's own searches and side changes leave the
            // table alone: the same disc stays consistent with its own table.
            if (const auto &toc = state.last_decoded.disc_toc; toc) {
                const bool other_disc = state.disc_toc && !toc->agreesWith(*state.disc_toc);
                if (!state.disc_toc || other_disc || toc->linesRead() > state.disc_toc->linesRead()) {
                    if (other_disc)
                        log.info(eApplication, "another disc's table of contents replaces the one kept");
                    state.disc_toc = toc;
                    state.disc_toc_misfits = 0;
                    for (const auto &line : toc->asStrings())
                        log.info(eApplication, line);
                    setContentsPage(menu, contents_page, state, reader_controls, log);
                }
            } else if (const auto code = std::dynamic_pointer_cast<const DiscCode>(state.last_decoded.disc_info);
                       state.disc_toc && code && code->chapter() && code->frameNumber()) {
                if (state.disc_toc->fitsFrame(code->side(), *code->chapter(), *code->frameNumber()))
                    state.disc_toc_misfits = 0;
                else if (++state.disc_toc_misfits >= c_disc_toc_misfit_fields) {
                    log.info(eApplication, std::format("the disc code ({}) does not fit the table of contents kept: another disc, table dropped",
                                                       code->asStrings().back()));
                    state.disc_toc = nullptr;
                    state.disc_toc_misfits = 0;
                    setContentsPage(menu, contents_page, state, reader_controls, log);
                }
            }

            // Scripted export: decode until the requested stream position is reached
            bool scripted_export = false;
            if (export_frame_filename && !hidden() &&
                state.field_count * seconds_per_iteration >= export_frame_after_seconds) {
                state.export_frame = true;
                scripted_export = true;
            }

            // Export before the OSD and subtitles are drawn into the image, so
            // the file contains only the decoded picture
            // The export takes the frame as decoded, before the overlays are drawn into
            // it; MUSELD_EXPORT_OVERLAYS=1 takes it after them instead (a check of the
            // OSD or the menu, which a screenshot would otherwise be needed for)
            static const bool export_with_overlays = getenv("MUSELD_EXPORT_OVERLAYS") != nullptr;
            bool export_after_present = false;
            if (state.export_frame && !hidden()) {
                state.export_frame = false;
                if (export_with_overlays) {
                    export_after_present = true;
                } else {
                    auto path = frame_exporter.exportFrame(*images.out_image,
                                                           scripted_export ? export_frame_filename : std::nullopt);
                    if (scripted_export)
                        break;
                    state.osd_text = path ? std::format("SAVED {}", std::filesystem::path(*path).filename().string())
                                          : "EXPORT FAILED";
                }
            }

            if (state.last_decoded.graphics) {
                const auto &g = state.last_decoded.graphics;
                if (g->packs_drawn && !state.ldg_present) {
                    state.ldg_present = true;
                    log.info(eApplication, "graphics on the digital sound track (LD-G)");
                }
                if (state.ldg_channels_seen != g->channels_seen) {
                    std::string list;
                    for (int c = 0; c < 16; c++)
                        if (g->channels_seen & (1 << c))
                            list += std::format("{}{}", list.empty() ? "" : ", ", c);
                    log.info(eApplication, std::format("LD-G graphics on the digital sound track, channel{} {}",
                                                       list.find(',') == std::string::npos ? "" : "s", list));
                    state.ldg_channels_seen = g->channels_seen;
                }
                state.ldg_frame = g;
                state.last_decoded.graphics.reset();
            }
            // A disc without graphics on its digital sound track (or without
            // the track) does not keep the EFM decoder running for them
            if (!is_muse && state.ldg_channels && !state.ldg_present && !state.ldg_probe_done
                && state.last_decoded.decoded && !state.paused && audio_track != AudioTrack::eEfm) {
                state.ldg_probe_seconds += seconds_per_iteration;
                if (state.ldg_probe_seconds >= c_ldg_probe_seconds) {
                    state.ldg_probe_done = true;
                    log.info(eApplication, std::format("no graphics on the digital sound track in {:.0f} s: its decoding "
                                                       "for them stops (changing the LD-G channels looks again)",
                                                       state.ldg_probe_seconds));
                }
            }
            if (cc_track_index >= 0 && state.last_decoded.cc_bytes && subtitle_tracks && !hidden()) {
                // After a seek the caption memories describe the abandoned
                // stream position; a forward jump also loses the pop-on load
                // in progress, so start over in both directions
                if (state.stream_seconds < cc_last_seconds
                    || state.stream_seconds > cc_last_seconds + 5.0)
                    cc_decoder.reset();
                cc_last_seconds = state.stream_seconds;
                const auto [cc1, cc2] = *state.last_decoded.cc_bytes;
                if (auto lines = cc_decoder.process(cc1, cc2)) {
                    if (!lines->empty()) {
                        std::string text;
                        for (const auto &line : *lines) {
                            if (!text.empty()) text += " | ";
                            text += line;
                        }
                        const double file_seconds = state.stream_start_seconds + state.stream_seconds;
                        const long msec = std::lround(std::abs(file_seconds) * 1000);
                        log.info(eApplication,
                                 std::format("CC [{}{:02}:{:02}.{}] {}",
                                             file_seconds < 0 ? "-" : "", msec / 60000,
                                             msec / 1000 % 60, msec % 1000 / 100, text));
                    }
                    cc_feed.apply(*lines, state.stream_seconds, state.stream_seconds,
                                  (*subtitle_tracks)[cc_track_index], *subtitle_font);
                    subtitle_font->refreshAtlasIfDirty(command_pool);
                }
#ifdef HAVE_LIBAV
                writeSettledCaptions(false);
#endif
            }

#ifdef HAVE_OCR
            if (ocr_worker) {
                if (!state.paused && state.last_decoded.decoded && !hidden()
                    && ++ocr_sample_countdown >= ocr_sample_every) {
                    ocr_sample_countdown = 0;
                    int band_width, band_height;
                    auto rgb = ocr_band_capture->capture(*images.out_image, band_width, band_height);
                    ocr_worker->submitBand(std::move(rgb), band_width, band_height,
                                           state.stream_seconds);
                }
                for (const auto &update : ocr_worker->drainUpdates()) {
                    // Log with the subtitle's absolute position in the capture
                    // (independent of --seek) so a specific cue is easy to
                    // refer to
                    if (!update.lines.empty()) {
                        std::string text;
                        for (const auto &line : update.lines) {
                            if (!text.empty()) text += " | ";
                            text += line;
                        }
                        const double file_seconds = state.stream_start_seconds + update.seconds;
                        const long msec = std::lround(std::abs(file_seconds) * 1000);
                        log.info(eApplication,
                                 std::format("OCR [{}{:02}:{:02}.{}] {}",
                                             file_seconds < 0 ? "-" : "", msec / 60000,
                                             msec / 1000 % 60, msec % 1000 / 100, text));
                    }
                    ocr_feed.apply(update.lines, update.seconds, state.stream_seconds,
                                   (*subtitle_tracks)[ocr_track_index], *subtitle_font);
                    if (ocr_translator) {
                        const long id = ocr_translated_feed.onOcrUpdate(
                                update, (*subtitle_tracks)[ocr_en_track_index]);
                        if (id) ocr_translator->submit(id, update.lines);
                    }
                }
                if (ocr_translator) {
                    for (const auto &result : ocr_translator->drainResults()) {
                        auto applied = ocr_translated_feed.onTranslation(
                                result, state.stream_seconds,
                                (*subtitle_tracks)[ocr_en_track_index], *subtitle_font);
                        if (applied && !result.lines.empty()) {
                            std::string text;
                            for (const auto &line : result.lines) {
                                if (!text.empty()) text += " | ";
                                text += line;
                            }
                            const double file_seconds = state.stream_start_seconds + applied->start;
                            const long msec = std::lround(std::abs(file_seconds) * 1000);
                            const std::string late = applied->late_seconds > 0
                                ? std::format(" (cue ended {:.1f} s before the translation "
                                              "arrived; showing it briefly)", applied->late_seconds)
                                : "";
                            log.info(eApplication,
                                     std::format("{} [{}{:02}:{:02}.{}] {}{}",
                                                 (*subtitle_tracks)[ocr_en_track_index].label,
                                                 file_seconds < 0 ? "-" : "", msec / 60000,
                                                 msec / 1000 % 60, msec % 1000 / 100, text, late));
                        }
                    }
                }
                subtitle_font->refreshAtlasIfDirty(command_pool);
            }
#endif

#ifdef HAVE_LIBAV
            // Only a decoded field goes into the file: next() also returns on an
            // input timeout with nothing decoded, and the images then hold whatever
            // was there before (zeros, before the first field)
            if (vfw && !hidden() && state.last_decoded.decoded) {
                // The frame's disc time and chapter, for the file's start
                // timecode and chapter marks
                std::optional<double> disc_seconds;
                std::optional<int> disc_chapter;
                if (const auto &disc_info = state.last_decoded.disc_info) {
                    disc_seconds = disc_info->playbackTimeSeconds();
                    disc_chapter = disc_info->chapter();
                }
                // Each stream's track: from the per-track output where the
                // decoder gives one (several tracks decoded), else the played
                // track's audio, which is the one stream's
                const auto &decoded = state.last_decoded;
                std::vector<VideoFileWriter::AudioInput> audio;
                for (const auto &stream : vfw->audioStreams()) {
                    VideoFileWriter::AudioInput input;
                    const auto per_track = std::find_if(decoded.track_audio.begin(), decoded.track_audio.end(),
                                                        [&](const auto &t) { return t.track == stream.track; });
                    if (per_track != decoded.track_audio.end()) {
                        input.mode = per_track->mode;
                        input.count = (int)per_track->samples.size();
                        input.samples = per_track->samples.data();
                        input.ac3_frames = &per_track->ac3_frames;
                    } else if (decoded.track_audio.empty() && stream.track == audio_track) {
                        input.mode = decoded.audio_mode;
                        input.count = decoded.audio_sample_count;
                        input.samples = decoded.audio_samples;
                        input.ac3_frames = &decoded.ac3_frames;
                    }
                    audio.push_back(input);
                }
                vfw->addVideoFrameWithAudio(images.out_Y, images.out_U, images.out_V, audio,
                                            disc_seconds, disc_chapter);
                // Breaking out finalizes the file in the writer's destructor
                if (state.field_count * seconds_per_iteration >= write_duration_seconds)
                    break;
            }
#endif

            if (audio_playback && state.last_decoded.audio_sample_count != 0
                && state.last_decoded.audio_mode != MODE_UNKNOWN && !state.paused && !hidden()) {
                // Channel selection for the listener (bilingual discs, or the
                // left-only analog audio on AC3 discs).  Mutating the decoded
                // samples is safe here: the file writer above has already
                // consumed them, so it always gets the full stereo track.
                // The multichannel modes (4-channel MUSE, 5.1 AC3/DTS) carry
                // no bilingual pairing, so a stereo channel choice has no
                // meaning there.
                if (state.audio_channel_mode != AudioChannelMode::eStereo && PlayerActions::audioChannelChoiceHeard(state)) {
                    const int source = state.audio_channel_mode == AudioChannelMode::eLeft ? 0 : 1;
                    for (int i = 0; i < state.last_decoded.audio_sample_count; i++) {
                        auto &f = state.last_decoded.audio_samples[i];
                        f.samples[0] = f.samples[1] = f.samples[source];
                    }
                }
                audio_playback->add_samples(state.last_decoded.audio_mode,
                                            state.last_decoded.audio_sample_count,
                                            state.last_decoded.audio_samples);
            }

            if (state.in_background) {
                // tvOS: GPU work in the background gets the app killed.  Idle
                // until the events bring it back (decoding is paused as well).
                SDL_Delay(50);
            } else if (state.search_landing_generation) {
                // The frame decoded is not yet the one the search landed on:
                // the window keeps showing the picture the search left
            } else {
                auto swap_chain_image = manager.acquireNextImage(image_available_semaphore);
                // (after the acquire: it may have recreated the swap chain at a new size)
                const vk::Extent2D swap_extent = manager.getSwapChainExtent();
                const DisplayGeometry geometry = computeDisplayGeometry({
                        state.aspect_mode, state.picture_format, state.full_image, state.overscan,
                        state.zoom_factor, state.zoom_center.first, state.zoom_center.second,
                        FrameBlitter::displayPixelAspect(window, log), (int)swap_extent.width, (int)swap_extent.height});
                if (static DisplayGeometry logged{}; std::memcmp(&logged, &geometry, sizeof geometry) != 0) {
                    logged = geometry;
                    log.info(eVideo, std::format("Picture: image columns {:.1f}..{:.1f}, rows {:.1f}..{:.1f} shown at {},{}..{},{} of {}x{}",
                                                 geometry.src_x0, geometry.src_x1, geometry.src_y0, geometry.src_y1,
                                                 geometry.dst_x0, geometry.dst_y0, geometry.dst_x1, geometry.dst_y1,
                                                 swap_extent.width, swap_extent.height));
                }
                state.visible_x0 = geometry.src_x0;
                state.visible_y0 = geometry.src_y0;
                state.visible_x1 = geometry.src_x1;
                state.visible_y1 = geometry.src_y1;
                state.shown_x0 = (double)geometry.dst_x0 / swap_extent.width;
                state.shown_y0 = (double)geometry.dst_y0 / swap_extent.height;
                state.shown_x1 = (double)geometry.dst_x1 / swap_extent.width;
                state.shown_y1 = (double)geometry.dst_y1 / swap_extent.height;

                command_buffer->begin();
                if (state.no_signal || !decoder.decodesVideo())
                    blitter.clear(*command_buffer, images); // black, not the last picture (nor the last overlays with --no-video)
                if (graphics_overlay && state.ldg_channels)
                    graphics_overlay->render(*command_buffer, images, state);
                state.last_cursor_string = osd.render(*command_buffer, images, state, decoder, window, text_renderer);
                browser.poll(); // a web server's listing that has arrived
                menu_overlay.render(*command_buffer, images, state, menu, text_renderer);
                if (subtitle_primary_overlay)
                    subtitle_primary_overlay->render(*command_buffer, images, state, decoder,
                                                     state.subtitle_primary);
                if (subtitle_secondary_overlay)
                    subtitle_secondary_overlay->render(*command_buffer, images, state, decoder,
                                                       state.subtitle_secondary);
                blitter.present(*command_buffer, images, geometry, swap_chain_image, image_available_semaphore);

                manager.present(swap_chain_image);
            }
            if (export_after_present) {
                auto path = frame_exporter.exportFrame(*images.out_image,
                                                       scripted_export ? export_frame_filename : std::nullopt);
                if (scripted_export)
                    break;
                state.osd_text = path ? std::format("SAVED {}", std::filesystem::path(*path).filename().string())
                                      : "EXPORT FAILED";
            }

            if (pace_slack_fields >= 0) {
                auto stream_offset = [&](int64_t fields) {
                    return chrono::duration_cast<chrono::steady_clock::duration>(
                            chrono::duration<double>(fields * seconds_per_iteration));
                };
                const auto now = chrono::steady_clock::now();
                if (!state.paused && state.last_decoded.decoded) {
                    paced_fields++;
                    const auto due = pace_origin + stream_offset(paced_fields);
                    // Where the display's refresh sets the cadence the clock
                    // only guards against it failing to (macOS stops blocking
                    // on the refresh while the window is covered or minimized,
                    // and the loop then runs at decode speed): it sleeps once
                    // the loop is pace_slack_fields ahead of the stream clock,
                    // never for the fraction of a field that 59.94 against
                    // 60 Hz accumulates between refreshes
                    if (due - now > stream_offset(pace_slack_fields))
                        std::this_thread::sleep_until(due - stream_offset(pace_slack_fields));
                    else if (now - due > stream_offset(2))
                        pace_origin = now - stream_offset(paced_fields); // fell behind (the initial lock,
                                                                         // a stall): resume from here, no catch-up burst
                } else {
                    pace_origin = now - stream_offset(paced_fields);
                }
            }

#if defined(__APPLE__) && TARGET_OS_TV
            // The thermal state beside the timing log: the box slows its GPU when hot
            {
                static std::string thermal_state;
                static auto thermal_checked = chrono::steady_clock::now();
                if (const auto now = chrono::steady_clock::now(); now - thermal_checked >= chrono::seconds(1)) {
                    thermal_checked = now;
                    if (const char *name = tvos::thermalStateName(); thermal_state != name) {
                        log.info(ePerformance, std::format("Thermal state: {}", name));
                        thermal_state = name;
                    }
                }
            }
#endif
            if (state.paused_countdown != 0 && --state.paused_countdown == 0) {
                state.paused = true;
                // A text still showing (a search's result, which this pause
                // follows by five fields) stays, with the pause after it
                state.osd_text = state.osd_text_remaining_frames > 0 && !state.displayed_osd_text.empty()
                               ? state.displayed_osd_text + "   PAUSE" : "PAUSE";
            }
            if (!input.poll(window, state, reader_controls, dropout_mode, audio_track, full_screen) || menu_quit)
                break;
            // A disc without analog audio (a digital-only PAL disc) plays its EFM
            // track: once, when the analog demodulator has heard no carrier for a
            // while, and only while no track was chosen by hand or remembered.
            // The switch is provisional until the EFM decoder locks: a capture
            // that starts before the player has its carriers up (the NTSC test
            // disc's first second) would otherwise be left on a track the disc
            // does not have, so without a lock in time the analog track is back
            if (audio_fallback && reader_controls.analogSilentSeconds) {
                constexpr double c_analog_fallback_seconds = 2.0;
                constexpr int c_efm_lock_fields = 150; // 2.5 s to find the EFM track after the switch
                if (audio_track != AudioTrack::eDefault && fallback_verify_until < 0) {
                    audio_fallback = false; // chosen by hand or remembered
                } else if (fallback_verify_until < 0) {
                    // not while there is no signal at all (a disc change): the
                    // next disc decides, once its carriers are there
                    if (!state.no_signal && reader_controls.analogSilentSeconds() >= c_analog_fallback_seconds) {
                        audio_track = AudioTrack::eEfm;
                        reader_controls.setAudioTrack(audio_track);
                        fallback_verify_until = state.field_count + c_efm_lock_fields;
                        state.osd_text = "EFM AUDIO (NO ANALOG)";
                        log.info(eApplication | eAudio, "No analog audio carrier: switching to the EFM track (--analog keeps the analog track)");
                    }
                } else if (audio_track != AudioTrack::eEfm) {
                    audio_fallback = false; // changed by hand meanwhile
                } else if (state.last_decoded.efm_locked.value_or(false)) {
                    audio_fallback = false; // the EFM track is there: the switch stands
                    log.info(eApplication | eAudio, "EFM track locked: the switch stands");
                } else if (state.field_count >= fallback_verify_until) {
                    audio_fallback = false;
                    audio_track = AudioTrack::eDefault;
                    reader_controls.setAudioTrack(audio_track);
                    state.osd_text = "ANALOG AUDIO (NO EFM)";
                    log.info(eApplication | eAudio, "No EFM track either: back to the analog track");
                }
            }
            if (open_next) {
                // The menu's Open page chose another input: one more frame says so
                // on the OSD, since opening it takes a moment, then this player leaves
                if (opening_announced)
                    break;
                opening_announced = true;
                const std::string name = open_next->substr(open_next->find_last_of('/') + 1);
                state.osd_text = "OPENING " + (name.size() > 40 ? "..." + name.substr(name.size() - 37) : name);
            }
            // A scripted check of playing on to another input, as the browser's choice does
            if (static const char *next = getenv("MUSELD_OPEN_NEXT"); next != nullptr && state.field_count == 60)
                open_next = next;
        }

        // Save the collected cues with their original imprint timing, as
        // absolute positions in the input so the files line up when played
        // from the start (--subtitles auto-discovers them by these names)
        auto absoluteEntries = [&](std::vector<SubtitleEntry> entries) {
            for (auto &e : entries) {
                e.start_seconds += initial_seek_seconds;
                e.end_seconds += initial_seek_seconds;
            }
            std::sort(entries.begin(), entries.end(),
                      [](const auto &a, const auto &b) {
                          return a.start_seconds < b.start_seconds;
                      });
            return entries;
        };

        if (cc_track_index >= 0 && subtitle_tracks) {
            cc_feed.finish(state.stream_seconds, (*subtitle_tracks)[cc_track_index]);
#ifdef HAVE_LIBAV
            writeSettledCaptions(true);
#endif
        }
        if (signature_writer) {
            if (signature_writer->good())
                log.info(eApplication, std::format("Wrote the signature of {} frames to {}",
                                                   signature_writer->frameCount(), subtitle_setup.signature_write_path));
            else
                log.error(eApplication, std::format("Writing the signature to {} failed after {} frames",
                                                    subtitle_setup.signature_write_path, signature_writer->frameCount()));
        }
        if (cc_track_index >= 0 && !subtitle_setup.cc_write_stem.empty() && subtitle_tracks) {
            try {
                const std::string cc_path = subtitle_setup.cc_write_stem + ".CC.srt";
                writeSrt(cc_path, absoluteEntries(cc_feed.file_entries));
                log.info(eApplication, std::format("Wrote {} CC cues to {}",
                                                   cc_feed.file_entries.size(), cc_path));
            } catch (const std::exception &x) {
                log.error(eApplication, std::format("Saving CC subtitles failed: {}", x.what()));
            }
        }

#ifdef HAVE_OCR
        if (ocr_worker && !subtitle_setup.ocr_write_stem.empty() && subtitle_tracks) {
            try {
                ocr_feed.finish(state.stream_seconds, (*subtitle_tracks)[ocr_track_index]);
                const std::string ja_path = subtitle_setup.ocr_write_stem + ".OCR.srt";
                writeSrt(ja_path, absoluteEntries(ocr_feed.file_entries));
                log.info(eApplication, std::format("Wrote {} OCR cues to {}",
                                                   ocr_feed.file_entries.size(), ja_path));
                if (ocr_translator) {
                    ocr_translated_feed.finish(state.stream_seconds,
                                               (*subtitle_tracks)[ocr_en_track_index]);
                    const std::string en_path = subtitle_setup.ocr_write_stem + ".OCR-"
                            + languageCode(subtitle_setup.ocr_target_language) + ".srt";
                    writeSrt(en_path, absoluteEntries(ocr_translated_feed.file_entries));
                    log.info(eApplication, std::format("Wrote {} translated cues to {}",
                                                       ocr_translated_feed.file_entries.size(),
                                                       en_path));
                }
            } catch (const std::exception &x) {
                log.error(eApplication, std::format("Saving OCR subtitles failed: {}", x.what()));
            }
        }
#endif

        auto t1 = chrono::high_resolution_clock::now();
        auto time_us = (double) chrono::duration_cast<chrono::microseconds>(t1 - t0).count();
        if (state.field_count > 0) {
            log.info(eApplication | ePerformance,
                std::format("Total {} frames.  Avg {:.3f} ms/frame ({:.3f} frames/s)",
                            state.field_count / 2,
                            time_us / 1000.0 / state.field_count * 2,
                            1000000.0 / time_us * state.field_count / 2));
        }
        if (benchmark_shaders)
            decoder.outputBenchmarkResults();
        {
            // What to play this disc with next time: what differs from the
            // defaults (an entry with nothing in it is removed); and for the
            // next input of this run, what changed while this one played
            const DiscSettings now = settings_now();
            const DiscSettings to_remember = settings_diff(now, default_settings);
            if (!input_name.empty() && !inputIsLive(input_name)) {
                const std::optional<DiscSettings> before = saved_state.discSettings(input_name);
                if (to_remember.empty() ? before.has_value() : before != to_remember)
                    saved_state.setDiscSettings(input_name, to_remember);
            }
            settings_at_end = settings_diff(now, start_settings);
        }
    }
    return switched;
}

// video_standard: the composite standard of an SD (SdtvInputBlock) input, unused for MUSE
enum InputType {
    eMuseRf,
    eNtscRf,
    ePalRf,
    eMuse16MHz,
    eMuseOversampled,
};

// The RF types the content watch can tell apart, in both directions
static std::optional<InputProbeResult::Type> probeTypeOf(InputType type) {
    switch (type) {
        case eNtscRf: return InputProbeResult::Type::eNtscRf;
        case ePalRf: return InputProbeResult::Type::ePalRf;
        case eMuseRf: return InputProbeResult::Type::eMuseRf;
        default: return std::nullopt;
    }
}
static std::optional<InputType> inputTypeOf(InputProbeResult::Type type) {
    switch (type) {
        case InputProbeResult::Type::eNtscRf: return eNtscRf;
        case InputProbeResult::Type::ePalRf: return ePalRf;
        case InputProbeResult::Type::eMuseRf: return eMuseRf;
        default: return std::nullopt;
    }
}

// The window and the Vulkan device, which outlive one process_file() call:
// a live input that changes type is played on by another call with the same
// surface.  Declared in destruction-reverse order: the device (and its
// surface) goes before the window it was created on.
struct PlayerSurface {
    struct SdlWindow {
        SDL_Window *window = nullptr;
        bool initialized = false; // SDL_Init succeeded (SDL_Quit is owed)
        ~SdlWindow() {
            if (window != nullptr)
                SDL_DestroyWindow(window);
            if (initialized)
                SDL_Quit();
        }
    } sdl;
    std::optional<musevk::VulkanManager> manager;
};

// How process_file() ended: with switch_to set, the live input turned out to
// carry another type, and `input` is the stream to continue from
struct PlayOutcome {
    std::optional<InputType> switch_to;
    std::unique_ptr<InputReader> input;
    std::optional<std::string> open_next; // the browser chose another input to play
    // The disc settings in effect when playback ended (what the state file
    // records for the disc), for the next input of the run to start from
    std::optional<DiscSettings> settings_at_end;
};

// The window and the device, made on the first call and kept across input
// types and inputs (PlayerSurface)
static musevk::VulkanManager &ensureSurface(PlayerSurface &surface, Logger &log, const char *title, int window_w, int window_h,
                                            bool full_screen, bool no_keys, bool no_sync) {
    if (surface.sdl.window == nullptr) {
        // Gamepads for the Siri Remote (and any controller): InputController maps
        // their buttons onto the keys
        // Diagnostic hook: MUSELD_TRACE_EVENTS=1 prints every application, display
        // and window event SDL posts, and takes SIGINT/SIGTERM itself (printing
        // them) so that SDL does not turn a signal into a quit event
        static const bool trace_events = getenv("MUSELD_TRACE_EVENTS") != nullptr;
        if (trace_events) {
            // std::signal, not sigaction: Windows has no sigaction
            void (*const handler)(int) = [](int sig) {
                const char *m = sig == SIGTERM ? "museld: SIGTERM received\n" : "museld: SIGINT received\n";
                (void)!write(2, m, strlen(m));
            };
            std::signal(SIGTERM, handler);
            std::signal(SIGINT, handler);
        }
#if defined(__APPLE__) && TARGET_OS_TV
        // No terminal on tvOS, so a SIGINT/SIGTERM cannot mean "quit" the way
        // SDL takes it: a devicectl console launch sends one as the app comes up
        // (seen 2026-11-10), which ended the browser screen at once
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        // The Siri Remote is not a gamepad here: as one, its touch surface is a raw
        // direction pad that goes pressed in whatever direction the thumb has moved
        // from where it landed (a swipe up delivered Up and Right together, which
        // moved the cursor and stepped the value), and its Menu button is a synthetic
        // press SDL's own source calls unreliable (a tester was stuck on a menu page,
        // 2026-11-28).  Left to tvOS, it arrives as a keyboard: one arrow per
        // recognised swipe or ring click, Return for select, Escape for Menu/Back,
        // Pause for play/pause -- the path an HDMI-CEC remote takes.  Game
        // controllers still come as gamepads
        SDL_SetHint(SDL_HINT_TV_REMOTE_AS_JOYSTICK, "0");
#endif
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
            throw runtime_error(std::format("SDL_Init: {}", SDL_GetError()));
        surface.sdl.initialized = true;
#if defined(__APPLE__) && TARGET_OS_TV
        // An Apple TV HD (A8) would show a black picture: say so instead (an
        // alert the viewer dismisses with the remote), before any window exists
        {
            std::string gpu;
            if (!tvos::gpuCanRunMuseld(gpu)) {
                log.error(eApplication, std::format("This Apple TV's GPU ({}) cannot run museld", gpu));
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "museld needs an Apple TV 4K",
                                         "This Apple TV's graphics processor cannot run museld's video pipeline. "
                                         "An Apple TV 4K (2017 or later) is needed.", nullptr);
                throw runtime_error(std::format("the GPU ({}) is below Metal's Apple 3 family", gpu));
            }
        }
#endif
        if (trace_events)
            SDL_AddEventWatch([](void *, SDL_Event *e) {
                if (e->type < SDL_EVENT_KEY_DOWN)
                    fprintf(stderr, "SDL event %#x\n", (unsigned)e->type);
                return true;
            }, nullptr);
        // Full screen is the desktop's mode, borderless -- no mode switch; the
        // blit scales.  The window keeps its windowed size underneath, which is
        // what Tab returns to.
#if defined(__APPLE__) && TARGET_OS_TV
        // A Metal layer, from which VulkanManager makes the surface itself; no
        // SDL_Vulkan (it would dlopen a Vulkan library, which tvOS does not have).
        // Not high pixel density: on a 4K television that is a 3840x2160 swap
        // chain, and the final blit into it cost an A10X 7-10 ms per frame.  The
        // 1920x1080 layer is plenty for laserdisc material; the TV upscales.
        SDL_WindowFlags window_flags = SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE;
#elif defined(__APPLE__)
        // A Metal layer, from which VulkanManager makes the surface itself; no
        // SDL_Vulkan (it would dlopen a Vulkan library, as on tvOS there is none)
        SDL_WindowFlags window_flags = SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#else
        SDL_WindowFlags window_flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif
        if (full_screen)
            window_flags |= SDL_WINDOW_FULLSCREEN;
        if (no_keys) {
            // a run made beside other work: the window must not take the
            // keyboard away from whatever the user is typing into
            window_flags |= SDL_WINDOW_NOT_FOCUSABLE;
            SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        }
        surface.sdl.window = SDL_CreateWindow(title, window_w, window_h, window_flags);
        if (surface.sdl.window == nullptr)
            throw runtime_error(std::format("SDL_CreateWindow: {}", SDL_GetError()));
        SDL_HideCursor();
    } else {
        // A type switch: the window stays, at whatever size and mode it has
        SDL_SetWindowTitle(surface.sdl.window, title);
    }
    SDL_Window *const window = surface.sdl.window;

    if (!surface.manager) {
        surface.manager.emplace(log);
        surface.manager->initVulkan(window, no_sync);
    }
    return *surface.manager;
}


// An input that cannot be played: on the command line the message and a
// failure exit, from the browser the message on its screen and back to it
struct InputError : std::runtime_error { using std::runtime_error::runtime_error; };

// The browser before any input: a black frame with the menu's Open page over
// it, driven like the player's menu, until a location is chosen (returned) or
// the user leaves (nullopt).  tvOS starts here, having no command line; a PC
// gets here with --browse or by choosing Open... without an input to return to.
static std::optional<std::string> browseForInput(Logger &log, const string &executable_dir, PlayerSurface &surface,
                                                 SavedState &saved_state, bool full_screen, bool no_keys, bool no_sync,
                                                 bool is_tvos, const std::string &message = {}) {
    constexpr int c_w = 1920, c_h = 1080;
    musevk::VulkanManager &manager = ensureSurface(surface, log, "museld", 1280, 720, full_screen, no_keys, no_sync);
    SDL_Window *const window = surface.sdl.window;
    vk::Device &device = manager.getDevice();
    vk::UniqueSemaphore image_available_semaphore_holder = device.createSemaphoreUnique(vk::SemaphoreCreateInfo{});
    const vk::Semaphore image_available_semaphore = image_available_semaphore_holder.get();
    musevk::CommandPool command_pool(manager);
    auto command_buffer = command_pool.createCommandBuffer();
    TextRenderer text_renderer(executable_dir, manager, command_pool);
    ResultImages images;
    images.out_image = make_shared<musevk::VulkanImage>(manager, c_w, c_h,
                                                        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
                                                        musevk::eHostNone);
    FrameBlitter blitter;
    PlayerState state;
    state.picture_format = PictureFormat::muse(c_w, c_h);
    state.aspect_mode = AspectMode::eNormal;
    std::optional<std::string> chosen;
    Menu menu;
    MenuOverlay menu_overlay;
    Browser browser(menu, saved_state, !is_tvos, [&](const std::string &location) { chosen = location; });
    if (const auto sample = sample_capture::locate(executable_dir))
        browser.setSample(sample_capture::c_label, *sample);
    menu.setRoot(browser.openPage()); // the root here: Back from it leaves
    menu.open();
    static bool hooks_done = false; // the scripted checks apply to the first screen only
    if (const char *at = getenv("MUSELD_BROWSE_LOCATION"); at != nullptr && *at && !hooks_done)
        browser.browse(at); // a check of a listing in a scripted run
    if (getenv("MUSELD_BROWSE_ENTRY") != nullptr && !hooks_done)
        menu.handleKey(MenuKey::eSelect); // ... and of the address field: the Open page's first item
    if (const char *keys = getenv("MUSELD_BROWSE_KEYS"); keys != nullptr && !hooks_done) {
        // ... and of any sequence: comma-separated up/down/left/right/select/back
        std::string list(keys);
        for (size_t at = 0; at <= list.size();) {
            const size_t comma = list.find(',', at);
            const std::string key = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
            if (key == "up") menu.handleKey(MenuKey::eUp);
            else if (key == "down") menu.handleKey(MenuKey::eDown);
            else if (key == "left") menu.handleKey(MenuKey::eLeft);
            else if (key == "right") menu.handleKey(MenuKey::eRight);
            else if (key == "select") menu.handleKey(MenuKey::eSelect);
            else if (key == "back") menu.handleKey(MenuKey::eBack);
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
    }
    hooks_done = true;
    InputController input(log, no_keys);
    input.setMenu(&menu);
    input.setMenuIsScreen(true);
    ReaderControls no_reader;
    DropoutMode dropout_mode = DropoutMode::eNormal;
    AudioTrack audio_track = AudioTrack::eDefault;
    FrameExporter frame_exporter(log, manager, command_pool);
    const char *export_to = getenv("MUSELD_BROWSE_EXPORT"); // a check of the screen in a scripted run
    // The message about the last choice stays until the user does something or 15 s pass
    std::string shown_message = message;
    const unsigned revision_at_start = menu.revision();
    const auto shown_since = std::chrono::steady_clock::now();
    // One frame: the menu, and a bar along the bottom with a message (the reason
    // the last choice did not play, in red; what is being opened, in grey)
    const auto present_frame = [&](const std::string &message, bool error) {
        auto swap_chain_image = manager.acquireNextImage(image_available_semaphore);
        const vk::Extent2D swap_extent = manager.getSwapChainExtent();
        const DisplayGeometry geometry = computeDisplayGeometry({
                state.aspect_mode, state.picture_format, false, 0.0, 1, 0.5, 0.5,
                FrameBlitter::displayPixelAspect(window, log), (int)swap_extent.width, (int)swap_extent.height});
        state.visible_x0 = geometry.src_x0; state.visible_y0 = geometry.src_y0;
        state.visible_x1 = geometry.src_x1; state.visible_y1 = geometry.src_y1;
        command_buffer->begin();
        blitter.clear(*command_buffer, images);
        menu_overlay.render(*command_buffer, images, state, menu, text_renderer);
        if (!message.empty()) {
            // (wrapped over two lines, the rest cut)
            constexpr int scale = 2;
            const int glyph_w = TextRenderer::c_glyph_width * scale, glyph_h = TextRenderer::c_glyph_height * scale;
            const int line_h = glyph_h + glyph_h / 3;
            const size_t avail = (c_w - 4 * glyph_w) / glyph_w;
            const std::string first = message.substr(0, avail);
            std::string second = message.size() > avail ? message.substr(avail) : "";
            if (second.size() > avail)
                second = second.substr(0, avail - 3) + "...";
            const int lines = second.empty() ? 1 : 2;
            const int y = c_h - 2 * glyph_h - line_h * lines;
            text_renderer.fillRect(images.out_image, glyph_w, y - glyph_h / 2, c_w - 2 * glyph_w, line_h * lines + glyph_h,
                                   error ? 0.5f : 0.2f, error ? 0.0f : 0.2f, error ? 0.0f : 0.25f, 0.75f, *command_buffer);
            text_renderer.drawText(images.out_image, 2 * glyph_w, y, first, scale, *command_buffer);
            if (!second.empty())
                text_renderer.drawText(images.out_image, 2 * glyph_w, y + line_h, second, scale, *command_buffer);
        }
        blitter.present(*command_buffer, images, geometry, swap_chain_image, image_available_semaphore);
        manager.present(swap_chain_image);
    };
    while (!chosen) {
        if (!input.poll(window, state, no_reader, dropout_mode, audio_track, full_screen)) {
            log.debug(eApplication, "Browser: the input controller asked to leave");
            return std::nullopt;
        }
        if (!shown_message.empty()
            && (menu.revision() != revision_at_start || std::chrono::steady_clock::now() - shown_since > std::chrono::seconds(15)))
            shown_message.clear();
        if (!menu.isOpen()) {
            // Back from the Open page: on tvOS the app ends, on a PC too (there is nothing beneath)
            log.debug(eApplication, "Browser: the menu closed, leaving");
            return std::nullopt;
        }
        if (state.in_background) {
            SDL_Delay(50);
            continue;
        }
        browser.poll(); // a web server's listing that has arrived
        if (export_to != nullptr && browser.listingPending()) {
            SDL_Delay(16); // the scripted check wants the listing, not "Listing..."
            continue;
        }
        present_frame(shown_message, true);
        if (export_to != nullptr) {
            frame_exporter.exportFrame(*images.out_image, std::string(export_to));
            return std::nullopt;
        }
        SDL_Delay(16);
    }
    // Opening the input takes a moment (the probe, a network connection, the
    // reader's start): say so, over a cleared screen rather than the menu
    menu.close();
    if (!state.in_background)
        present_frame("Opening " + *chosen + " ...", false);
    if (export_to != nullptr) { // the scripted check of this frame
        frame_exporter.exportFrame(*images.out_image, std::string(export_to));
        return std::nullopt;
    }
    return chosen;
}

// The --write file, which outlives one process_file() call: inputs that
// follow each other with the same --write name go into one file (the sides
// of a disc, a capture split into parts).  The format the file was opened
// with is kept to refuse an input that does not fit it.
struct VideoFileOutput {
    // The writer logs through this one, not the per-input logger, which is
    // gone by the time the file is finalized (declared first: destroyed last)
    std::unique_ptr<StreamLogger> log;
    std::unique_ptr<VideoFileWriter> writer;
    std::string filename;
    int width = 0, height = 0, fps_num = 0, fps_den = 0;
    VideoColorStandard color_standard{};
    std::vector<WriterAudioStream> audio_streams;
    bool closed_captions = false;
    // --write-overscan: the part of the decoded image written, as --overscan
    // selects it for the display; the whole image by default
    bool crop_full_image = true;
    double crop_overscan = 0.0;

    void close() {
#ifdef HAVE_LIBAV
        if (writer) {
            writer->cleanup();
            writer.reset();
        }
#endif
        log.reset();
    }
};

// Plays one input.  Everything with a lifetime per input type -- the reader
// with its threads, the decoder and the player's objects -- is owned here,
// declared in the order it must be destroyed in reverse, so an exception on
// any path unwinds correctly without an explicit teardown: player objects and
// decoder, then the reader (which joins its threads and frees its blocks
// while the device exists).  The window and device are the caller's surface,
// created here on the first call and kept across a type switch.  The reader
// is made by make_reader once the device exists.
// watch_type: set for a live input whose type was detected (not given), to
// watch it for a change away from that type and end with switch_to set
template<class InputBlock>
PlayOutcome process_file(Logger &log, const string &executable_dir, PlayerSurface &surface, SavedState &saved_state,
                  const string &input_name,
                  const std::function<std::unique_ptr<FrameReader<InputBlock>>(musevk::VulkanManager &)> &make_reader,
                  std::optional<InputProbeResult::Type> watch_type,
                  const VideoStandard *video_standard,
                  bool decode_all_fields, bool full_screen, AspectMode aspect_mode, bool full_image, double overscan,
                  bool no_sync, bool no_keys,
                  bool start_paused, Decoder::FieldInterpolationMode field_interpolation_mode,
                  bool use_3d_comb, bool click_repair, bool film_mode, Decoder::TemporalNr temporal_nr, bool edge_directed, Decoder::CxMode cx_mode, Decoder::BlackLevelMode black_level_mode, bool decode_video,
                  DropoutMode dropout_mode,
                  bool decode_audio, AudioTrack audio_track, bool audio_fallback, bool benchmark_shaders,
                  MuseAdaptiveEqualizer::Mode eq_mode, float eq_alpha,
                  float tint_degrees, float saturation,
                  optional<string> const &output_filename,
                  [[maybe_unused]] VideoWriterPreset write_preset,
                  [[maybe_unused]] const std::vector<AudioTrack> &write_audio,
                  [[maybe_unused]] VideoFileOutput &video_out,
                  const SubtitleSetup &subtitle_setup,
                  optional<string> const &export_frame_filename,
                  double export_frame_after_seconds,
                  double write_duration_seconds,
                  double initial_seek_seconds,
                  std::optional<PositionSearch::Target> start_position, bool returns_to_browser,
                  const DiscSettings &given, const std::optional<DiscSettings> &carried) {
    // The decoded image size (also the size of a written video file), where
    // the picture sits in it and the shape of its pixels, and a window of the
    // picture's shape that downscales it in neither direction
    int initial_w, initial_h;
    PictureFormat picture_format;
    const char *title;
    if constexpr (std::is_same<InputBlock, MuseInputBlock>::value) {
        initial_w = MUSE_Y_BUF_WIDTH * 3;
        initial_h = MUSE_BUF_HEIGHT * 2;
        picture_format = PictureFormat::muse(initial_w, initial_h);
        title = "MUSE";
    } else {
        initial_w = video_standard->y_buf_width;
        initial_h = video_standard->field_lines * 2;
        picture_format = video_standard->ntsc_chroma
                ? PictureFormat::ntsc(initial_w, initial_h, video_standard->field_start_x)
                : PictureFormat::pal(initial_w, initial_h, video_standard->field_start_x);
        title = video_standard->name;
    }
    int window_w, window_h;
    defaultWindowSize(picture_format, full_image, window_w, window_h);
    musevk::VulkanManager &manager = ensureSurface(surface, log, title, window_w, window_h, full_screen, no_keys, no_sync);
    SDL_Window *const window = surface.sdl.window;

    // The reader's threads use the device, so the reader comes after the
    // manager: its destructor joins them and frees its blocks before the
    // device goes
    std::unique_ptr<FrameReader<InputBlock>> reader_owner = make_reader(manager);
    FrameReader<InputBlock> &reader = *reader_owner;

    {
        std::vector<std::unique_ptr<InputBlock>> input_vulkan_buffers{};
        for (int i = 0; i < INPUT_BUFFER_COUNT; i++) {
            if constexpr (std::is_same<InputBlock, SdtvInputBlock>::value)
                input_vulkan_buffers.push_back(InputBlockFactory<InputBlock>::makeBlock(manager, *video_standard));
            else
                input_vulkan_buffers.push_back(InputBlockFactory<InputBlock>::makeBlock(manager));
        }
        try {
            if (!reader.initialize(input_vulkan_buffers))
                throw runtime_error("FrameReader initialization failed");
        } catch (const InitialSeekRefused &x) {
            throw InputError(x.what());
        }
        if (watch_type)
            reader.watchForTypeChange(*watch_type);
    }
    std::optional<InputProbeResult::Type> switched;
    std::optional<DiscSettings> settings_at_end;
    std::optional<std::string> open_next;

    // The writer is the caller's, kept open from one input to the next
    // while the --write name stays the same; a new name ends the file
    unique_ptr<VideoFileWriter> &vfw = video_out.writer;
#ifdef HAVE_LIBAV
    if (output_filename && vfw && video_out.filename != *output_filename)
        video_out.close();
    if (output_filename) {
        VideoColorStandard color_standard;
        int dar_num, dar_den; // display aspect ratio
        int fps_num, fps_den;
        // The part of the decoded image written: the whole of it, blanking
        // margins included, unless --write-overscan crops it as the display
        // does.  The file's display aspect is that part's size times the pixel
        // shape: for NTSC's 764x480 image of 6/7 pixels that is 191:140, a
        // little wider than the 4:3 of the picture inside it; for MUSE's
        // 1122x1032 image 16:9
        const PictureCrop crop = pictureCrop(picture_format, video_out.crop_full_image, video_out.crop_overscan);
        int par_num, par_den; // the pixel shape, width over height
        if constexpr (std::is_same<InputBlock, MuseInputBlock>::value) {
            color_standard = VideoColorStandard::eBt709;
            par_num = 16 * initial_h; par_den = 9 * initial_w;
            fps_num = decode_all_fields ? 60 : 30; fps_den = 1;
        } else {
            color_standard = video_standard->ntsc_chroma ? VideoColorStandard::eSmpte170m
                                                         : VideoColorStandard::eBt470bg;
            par_num = video_standard->ntsc_chroma ? 6 : 944;
            par_den = video_standard->ntsc_chroma ? 7 : 1135;
            fps_num = video_standard->fps_num * (decode_all_fields ? 2 : 1); fps_den = video_standard->fps_den;
        }
        {
            const int64_t g = std::gcd((int64_t)crop.width() * par_num, (int64_t)crop.height() * par_den);
            dar_num = (int)((int64_t)crop.width() * par_num / g); dar_den = (int)((int64_t)crop.height() * par_den / g);
        }
        // The file's audio streams: the --write-audio list, or the track
        // played.  The AC3 track's stream is the original AC3 bitstream
        // (all 5.1 channels, no transcode) instead of PCM
        constexpr bool is_muse = std::is_same<InputBlock, MuseInputBlock>::value;
        if (is_muse && std::find(write_audio.begin(), write_audio.end(), AudioTrack::eAc3) != write_audio.end())
            throw InputError("--write-audio: a MUSE disc has no AC3 track (its tracks are muse and efm)");
        std::vector<WriterAudioStream> audio_streams;
        for (const AudioTrack track : write_audio.empty() ? std::vector<AudioTrack>{audio_track} : write_audio) {
            const char *title = track == AudioTrack::eAc3 ? "AC3" : track == AudioTrack::eEfm ? "EFM" : is_muse ? "MUSE" : "Analog";
            audio_streams.push_back({track, !is_muse && track == AudioTrack::eAc3 && decode_audio, title});
        }
        const auto same_streams = [](const std::vector<WriterAudioStream> &a, const std::vector<WriterAudioStream> &b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); i++)
                if (a[i].track != b[i].track || a[i].ac3_passthrough != b[i].ac3_passthrough) return false;
            return true;
        };
        const auto describe_streams = [](const std::vector<WriterAudioStream> &streams) {
            std::string text;
            for (const auto &stream : streams)
                text += (text.empty() ? " with audio " : ", ") + stream.title + (stream.ac3_passthrough ? " (bitstream)" : "");
            return text;
        };
        // An NTSC disc's closed captions go into a subtitle stream (empty on
        // a disc without them: the stream must exist before the header)
        const bool closed_captions = subtitle_setup.ntsc_cc;
        if (vfw) {
            // The file is open from the input before: this one must decode to
            // the same picture and the same audio streams to go on in it
            if (crop.width() != video_out.width || crop.height() != video_out.height
                    || fps_num != video_out.fps_num || fps_den != video_out.fps_den
                    || color_standard != video_out.color_standard || !same_streams(audio_streams, video_out.audio_streams)
                    || closed_captions != video_out.closed_captions)
                throw runtime_error(std::format(
                        "--write {}: this input decodes to {}x{} at {}/{} frames/s{}{}, but the file holds {}x{} at {}/{}{}{} "
                        "from the input before it; give it a --write file of its own",
                        *output_filename, crop.width(), crop.height(), fps_num, fps_den, describe_streams(audio_streams),
                        closed_captions ? " with closed captions" : "",
                        video_out.width, video_out.height, video_out.fps_num, video_out.fps_den,
                        describe_streams(video_out.audio_streams),
                        video_out.closed_captions ? " with closed captions" : ""));
            log.info(eApplication, std::format("--write: {} continues in {}", title, *output_filename));
            vfw->newInput();
        } else {
            if (!video_out.log)
                throw std::logic_error("the --write logger must be made before process_file()");
            if (!video_out.crop_full_image)
                log.info(eApplication, std::format("--write: the file holds columns {}..{} and rows {}..{} of the {}x{} decoded image ({})",
                                                   crop.x0, crop.x1, crop.y0, crop.y1, initial_w, initial_h,
                                                   video_out.crop_overscan < 0.001 ? std::string(picture_format.standard_name)
                                                                                   : std::format("overscan {:g}%", video_out.crop_overscan * 100)));
            vfw = make_unique<VideoFileWriter>(output_filename.value(), *video_out.log,
                                               crop.width(), crop.height(), crop.x0, crop.y0, fps_num, fps_den,
                                               write_preset, color_standard, dar_num, dar_den,
                                               audio_streams, closed_captions);
            if (!vfw->init())
                throw runtime_error("Cannot initialize output encoder");
            video_out.filename = *output_filename;
            video_out.width = crop.width(); video_out.height = crop.height();
            video_out.fps_num = fps_num; video_out.fps_den = fps_den;
            video_out.color_standard = color_standard;
            video_out.audio_streams = audio_streams;
            video_out.closed_captions = closed_captions;
        }
        // The listed tracks are demodulated besides the one played
        reader.setExtraAudioTracks(write_audio);
    }
#endif

    unique_ptr<AudioPlayback> audio_playback = nullptr;
    if (decode_audio) {
        audio_playback = make_unique<AudioPlayback>(log);
        audio_playback->setDiscardsExpected(no_sync);
    }

    {
        musevk::CommandPool command_pool(manager);

        std::unique_ptr<musevk::TimestampQueryPool> timestamp_query_pool = benchmark_shaders
                ? std::make_unique<musevk::TimestampQueryPool>(manager.getPhysicalDevice(), manager.getDevice(), 40)
                : nullptr;

        constexpr bool is_muse = std::is_same<InputBlock, MuseInputBlock>::value;
        ReaderControls reader_controls{
                [&reader](double seconds) { return reader.seek(seconds); },
                [&reader](int64_t sample) { return reader.seekToInputSample(sample); },
                reader.inputSampleRate(),
                [&reader]() { return reader.inputSampleCount(); },
                [&reader](AudioTrack track) { reader.setAudioTrack(track); },
                is_muse ? "MUSE AUDIO" : "ANALOG AUDIO",
                CompressedAudioDecoder::available() ? "AC3 AUDIO" : "AC3 AUDIO (NO FFMPEG)",
                !is_muse, // has_analog_audio
                !is_muse && video_standard->ntsc_chroma, // has_ac3_audio: AC3-RF exists on NTSC discs only
                reader.inputIsLive(),
        };
        reader_controls.frames_per_second = is_muse ? 30.0 : video_standard->framesPerSecond();
        if (!reader.inputIsLive()) {
            reader_controls.holdAtInputEnd = [&reader](bool hold) { reader.holdAtInputEnd(hold); };
            reader_controls.atInputEnd = [&reader]() { return reader.atInputEnd(); };
        }
        if (watch_type) {
            reader_controls.signalPresent = [&reader]() { return reader.signalPresent(); };
            reader_controls.otherTypeDetected = [&reader]() { return reader.otherTypeDetected(); };
        }
        reader_controls.setExtraAudioTracks = [&reader](const std::vector<AudioTrack> &tracks) { reader.setExtraAudioTracks(tracks); };
        if (reader.efmAdaptiveFilterSize() >= 0) { // RF input: the reader runs an EFM demodulator
            reader_controls.efmFilterSize = [&reader]() { return reader.efmAdaptiveFilterSize(); };
            reader_controls.setEfmFilterSize = [&reader](int size) { reader.setEfmAdaptiveFilterSize(size); };
            if (reader_controls.has_analog_audio)
                reader_controls.analogSilentSeconds = [&reader]() { return reader.analogSilentSeconds(); };
        }

        std::unique_ptr<Decoder> decoder;
        if constexpr (std::is_same<InputBlock, MuseInputBlock>::value) {
            auto mp = std::make_unique<MuseDecoder>(log, (FrameReader<MuseInputBlock> &)reader,
                                                    manager, command_pool, executable_dir,
                                                    decode_video, decode_all_fields, decode_audio,
                                                    eq_mode, eq_alpha,
                                                    timestamp_query_pool.get());
            // This isn't a great use of unique_ptr
            MuseDecoder *muse_decoder = mp.get();
            auto eq_mode_name = [](MuseAdaptiveEqualizer::Mode mode) -> std::string {
                switch (mode) {
                    case MuseAdaptiveEqualizer::Mode::eOff:    return "OFF";
                    case MuseAdaptiveEqualizer::Mode::eAdapt:  return "ADAPT";
                    case MuseAdaptiveEqualizer::Mode::eFrozen: return "FROZEN";
                }
                return "?";
            };
            reader_controls.cycleEqMode = [muse_decoder, eq_mode_name]() { return eq_mode_name(muse_decoder->cycleEqMode()); };
            reader_controls.eqMode = [muse_decoder, eq_mode_name]() { return eq_mode_name(muse_decoder->eqMode()); };
            reader_controls.resetEqTaps = [muse_decoder]() { muse_decoder->resetEqTaps(); };
            decoder = std::move(mp);
        } else {
            decoder = std::make_unique<SdtvDecoder>(log, (FrameReader<SdtvInputBlock> &)reader,
                                                    manager, command_pool, executable_dir,
                                                    decode_video, decode_all_fields, decode_audio,
                                                    saturation,
                                                    timestamp_query_pool.get(), *video_standard);
        }

        if (!decoder->initialize())
            throw runtime_error("Decoder initialization failed");

        const double fields_per_second = std::is_same<InputBlock, MuseInputBlock>::value
                ? 60.0 : 2 * video_standard->framesPerSecond();
        const double seconds_per_iteration = (decode_all_fields ? 1 : 2) / fields_per_second;
        // The display's refresh paces the loop at one field per refresh, which
        // is real time only for ~60 Hz material on a ~60 Hz display; there the
        // clock only guards against the refresh failing to pace (a covered
        // window on macOS), with a few fields of slack so the refresh keeps
        // the cadence.  Slower material (PAL) is paced by the clock itself.
        // --no-sync (-1) runs free.
        const SDL_DisplayMode *video_mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
        const double refresh_hz = video_mode != nullptr && video_mode->refresh_rate > 0 ? video_mode->refresh_rate : 60.0;
        const bool refresh_paces = fields_per_second >= 0.97 * refresh_hz;
        const int pace_slack_fields = no_sync ? -1 : refresh_paces ? 4 : 0;
        if (!no_sync)
            log.info(eApplication, refresh_paces
                     ? std::format("Pacing playback by the display's {:.0f} Hz refresh, the clock as a guard: {:.2f} fields/s",
                                   refresh_hz, fields_per_second)
                     : std::format("Pacing playback by the clock: {:.2f} fields/s on a {:.0f} Hz display",
                                   fields_per_second, refresh_hz));

        switched = runPlayer(log, manager, *decoder, reader_controls, window, full_screen, no_keys, aspect_mode, picture_format,
                  full_image, overscan,
                  start_paused,
                  field_interpolation_mode, use_3d_comb, click_repair, film_mode, temporal_nr, edge_directed, cx_mode, black_level_mode, tint_degrees, dropout_mode, audio_track, audio_fallback,
                  std::is_same<InputBlock, MuseInputBlock>::value,
                  saved_state, input_name, given, carried, settings_at_end, open_next,
                  benchmark_shaders,
                  output_filename.has_value(),
                  vfw, audio_playback.get(), executable_dir,
                  subtitle_setup,
                  export_frame_filename, export_frame_after_seconds, write_duration_seconds, seconds_per_iteration,
                  pace_slack_fields, initial_seek_seconds, start_position, returns_to_browser);
    }

    // The writer stays open for the next input (the caller closes it)
    PlayOutcome outcome;
    outcome.open_next = open_next;
    outcome.settings_at_end = settings_at_end;
    if (switched) {
        outcome.switch_to = inputTypeOf(*switched);
        outcome.input = reader.releaseInput(); // stops the reader; the stream goes on
    }
    // audio_playback and the reader follow, in reverse declaration order; the
    // surface is the caller's.
    return outcome;
}

// The directory holding shaders/ and fonts/, i.e. the one containing the running
// executable. argv[0] alone is not enough: it has no directory part when the
// binary is invoked by bare name (through PATH, or in cmd.exe from the current
// directory), so ask the OS and keep argv[0] only as a last resort.
static string get_executable_dir(const char *argv0) {
#if defined(_WIN32)
    std::vector<wchar_t> buffer(MAX_PATH);
    while (buffer.size() <= 65536) {
        DWORD length = GetModuleFileNameW(nullptr, buffer.data(), (DWORD)buffer.size());
        if (length == 0)
            break;
        if (length < buffer.size())
            return std::filesystem::path(buffer.data()).parent_path().string();
        buffer.resize(2 * buffer.size()); // truncated
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size);
    if (size > 0 && _NSGetExecutablePath(buffer.data(), &size) == 0) {
        std::error_code ec;
        auto path = std::filesystem::weakly_canonical(buffer.data(), ec);
        if (!ec)
            return path.parent_path().string();
    }
#else
    std::error_code ec;
    auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec)
        return path.parent_path().string();
#endif
    return std::filesystem::path(argv0).parent_path().string();
}

static void printProbeResult(const std::string &filename, const InputProbeResult &r) {
    cout << filename << ":" << endl;
    if (!r.format) {
        cout << "  sample format: not recognized" << endl;
        return;
    }
    cout << std::format("  sample format: {}", inputFormatName(*r.format)) << endl;
    if (r.line_period == 0) {
        cout << "  no video line structure found -- not an RF capture, or too noisy" << endl;
        return;
    }
    cout << std::format("  line period {:.1f} samples (correlation {:.2f}), "
                        "carrier {:.0f} cycles/line, audio carrier {:.0f}x background",
                        r.line_period, r.line_strength, r.cycles_per_line,
                        r.audio_carrier_ratio) << endl;
    if (r.field_lines != 0)
        cout << std::format("  vertical sync groups {:.1f} lines apart (NTSC 262.5, PAL 312.5)", r.field_lines) << endl;
    if (r.type == InputProbeResult::Type::eUnknown) {
        cout << "  RF type: ambiguous -- give --input-type explicitly" << endl;
        return;
    }
    if (r.type == InputProbeResult::Type::eMuse16Baseband) {
        cout << "  detected: phase-correct 16.2 MHz MUSE baseband" << endl;
        cout << std::format("  suggested: --input-format {} --input-type muse-16",
                            inputFormatName(*r.format)) << endl;
        return;
    }
    const char *type = r.type == InputProbeResult::Type::eNtscRf ? "ntsc-rf"
                     : r.type == InputProbeResult::Type::ePalRf ? "pal-rf" : "muse-rf";
    cout << std::format("  detected: {} at {:.4g} MHz{}", type, r.sample_frequency / 1e6,
                        r.sample_frequency_snapped ? "" : " (no common capture rate matched)") << endl;
    cout << std::format("  suggested: --input-format {} --input-type {} --sample-freq {:.4g}e6",
                        inputFormatName(*r.format), type, r.sample_frequency / 1e6) << endl;
}

// A leading "~/" stands for the home directory.  There is no shell to expand
// it on tvOS, where the app's own data container (what devicectl copies files
// into) is only reachable that way; harmless elsewhere.
static string expandHome(const string &path) {
    if (path.rfind("~/", 0) != 0)
        return path;
    const char *home = getenv("HOME");
    if (home == nullptr || *home == '\0')
        return path;
    return string(home) + path.substr(1);
}

// How main() ends.  On tvOS, SDL's entry point keeps the process in the UIKit
// run loop after main returns (an iOS app does not normally end), with the
// window showing the last frame and the output unflushed; museld's main is the
// whole program, so leave for real.
static int leave(int status) {
#if defined(__APPLE__) && TARGET_OS_TV
    std::exit(status);
#else
    return status;
#endif
}

int main(int argc, char *argv[]) {
    auto log_selection = StreamLogger::c_log_warn;
    std::string executable_dir = get_executable_dir(argv[0]);
    bool decode_all_fields = true;
    bool full_screen = false;
    AspectMode aspect_mode = AspectMode::eNormal;
    bool full_image = false;
    double overscan = 0.0;
    bool no_sync = false;
    bool browse = false;
    // What museld remembers between runs (the browser's lists, the per-disc
    // settings); declared before the options, which may turn it off
    SavedState saved_state;
    bool no_keys = false;
    std::optional<InputType> input_type_option;         // unset (the default) means auto-detect
    bool probe_only = false;      // --probe: print what probing finds and skip decoding
    std::optional<InputFormat> input_format_option = std::nullopt;
    std::optional<double> sample_frequency_option;      // unset means measure it from the file
    double initial_seek_seconds = 0;
    std::optional<PositionSearch::Target> start_position; // --chapter/--time/--frame: searched for once the disc code reads
    bool start_paused = false;
    auto field_interpolation_mode = Decoder::FieldInterpolationMode::eNormal;
    bool use_3d_comb = true;
    bool click_repair = true;
    Decoder::TemporalNr temporal_nr = Decoder::TemporalNr::eOff;
    bool edge_directed = true;
    bool film_mode = true;
    optional<string> export_frame_filename; // save one frame as PNG and quit
    double export_frame_at_seconds = 0;     // stream position of the exported frame (like --seek)
    optional<string> muse_output_filename; // always written as little endian unsigned short values
    optional<string> output_filename; // container/codec selected by --write-preset
    VideoWriterPreset write_preset = VideoWriterPreset::eStandard;
    std::vector<AudioTrack> write_audio; // --write-audio: the file's audio streams; empty: the track played
    // "Run to the end" is a finite sentinel: infinity does not exist under -ffast-math,
    // and comparing against it is undefined there (same trap as NaN sentinels).
    double write_duration_seconds = std::numeric_limits<double>::max();
    bool decode_video = true;
    DropoutMode dropout_mode = DropoutMode::eNormal;
    bool decode_audio = true;
    AudioTrack audio_track = AudioTrack::eDefault;
    bool audio_fallback = true; // no analog carrier: play the EFM track instead
    int efm_adaptive_filter_size = 31;
    Decoder::CxMode cx_mode = Decoder::CxMode::eAuto;
    bool benchmark_shaders = false;
    MuseAdaptiveEqualizer::Mode eq_mode = MuseAdaptiveEqualizer::Mode::eAdapt;
    constexpr float eq_alpha = 0.005f;
    Decoder::BlackLevelMode black_level_mode = Decoder::BlackLevelMode::eAuto;
    float tint_degrees = 0.0f;
    float saturation = 1.0f;
    // Which of the disc settings the command line gave (they beat a disc's memory)
    bool aspect_given = false, overscan_given = false, audio_given = false, black_level_given = false, cx_given = false, tint_given = false;
    string audio_channels; // --audio-channels, empty when not given
    bool repeat_given = false;
    std::string ldg_given; // --ldg: the channel list, or off
    optional<string> subtitles_file;
    optional<string> subtitle_font_path;
    double subtitle_offset_seconds = 0.0;
    optional<string> ocr_models_dir;
    optional<string> ocr_translate_url;
    string ocr_translate_model;
    string ocr_script = "cjk";
    string ocr_source_language = "Japanese";
    string ocr_target_language = "English";
    bool ocr_write = false;
    bool cc_write = false;
    bool cc_show = false;
    std::string signature_write_path;

    const vector<string> args(argv + 1, argv + argc);
    auto it = args.cbegin();

    // The --write file, kept open across the inputs that name it; declared
    // before the options, which set its crop, and outside the try so an error on a later input still finalizes what the
    // earlier ones wrote
    VideoFileOutput video_out;
    CliOptions options;

    auto usage = [&options] (ostream &out, int status) -> void {
        options.printHelp(out, "museld [options] <input_file> ...");
        out << "\nSeveral input files can be given, with options in between; each one is played with\n"
               "the options in effect where it appears.  Options therefore apply to the files that\n"
               "follow them: one placed after a filename does not affect that file, and options\n"
               "after the last filename do nothing at all.  An argument starting with ! is ignored,\n"
               "which is practical for disabling an option in a saved command line.\n"
               "\nAn input can also be a URL: http://host/path/capture.ldf plays a file from a web\n"
               "server that supports range requests (seeking works), and udp://:5000 plays the\n"
               "live ethadc capture stream sent to that port (the sample format and rate come from\n"
               "the stream; the type is detected from its first samples unless --input-type says).\n"
               "\nThe input can be piped in: \"-\" names the standard input, which is also what is\n"
               "played when no file is given and stdin is a pipe or a redirected file.  A pipe, a\n"
               "fifo and a udp:// stream are live: the type, rate and format are detected from the\n"
               "samples as they arrive (waiting through whatever comes before the disc plays),\n"
               "seeking is not possible, and the player has to keep up.\n";
        exit(status);
    };

    options.section("Input options:");
    options.option("--input-format", "FMT",
                   "Input sample type: u8, s8, u16, s16, u16be, s16be, lds, flac, ldf "
                   "(default: from the filename extension, or failing that from the content)", [&] () -> void {
        input_format_option = inputFormatFromString(*(it++));
    });
    options.option("--input-type", "TYPE",
                   "muse-rf, ntsc-rf or pal-rf for RF captures, muse-16 for phase correct 16.2 MHz "
                   "MUSE baseband, muse-os for oversampled MUSE baseband, or auto (the "
                   "default): detect RF type, sample rate and format from the file contents", [&] () -> void {
        const auto &name = *(it++);
        if      (name == "auto")     input_type_option = nullopt;
        else if (name == "muse-rf")  input_type_option = eMuseRf;
        else if (name == "ntsc-rf")  input_type_option = eNtscRf;
        else if (name == "pal-rf")   input_type_option = ePalRf;
        else if (name == "muse-16")  input_type_option = eMuse16MHz;
        else if (name == "muse-os")  input_type_option = eMuseOversampled;
        else throw std::runtime_error(std::format("Unknown input type {}", name));
    });
    options.option("--sample-freq", "HZ",
                   "Input sample rate, written as 62.5e6 rather than 62.5 (measured from "
                   "the file when omitted; NTSC RF captures are usually 40e6, MUSE RF "
                   "62.5e6)", [&] () -> void {
        sample_frequency_option = stod(*(it++));
    });
    options.flag("--probe", "Detect each input file's sample format, RF type and sample rate "
                            "from its contents, print the result, and exit without decoding", [&] () -> void {
        probe_only = true;
    });
    options.option("--chapter", "N", "Start playing at chapter N, found by searching the capture for its "
                   "chapter codes (after --seek, if given; the Up and Down keys do the same for the next and "
                   "previous chapter, and the menu's Go to chapter item (key H) takes a number)", [&] () -> void {
        start_position = PositionSearch::Target::chapter(stoi(*(it++)));
    });
    options.option("--time", "H:MM:SS", "Start playing at this time of the disc's time code (CLV discs), found "
                   "like --chapter; the menu's Go to time item (key G) does the same", [&] () -> void {
        const std::string text = *(it++);
        int h = 0, m = 0, sec = 0;
        if (sscanf(text.c_str(), "%d:%d:%d", &h, &m, &sec) == 3)
            start_position = PositionSearch::Target::time(h * 3600 + m * 60 + sec);
        else if (sscanf(text.c_str(), "%d:%d", &m, &sec) == 2)
            start_position = PositionSearch::Target::time(m * 60 + sec);
        else
            throw runtime_error("--time takes H:MM:SS or MM:SS, not " + text);
    });
    options.option("--frame", "N", "Start playing at frame N of a CAV disc or a MUSE CLV disc, found like "
                   "--chapter; the menu's Go to frame item (key G on a CAV disc) does the same", [&] () -> void {
        start_position = PositionSearch::Target::frame(stoi(*(it++)));
    });
    options.option("--seek", "SECONDS", "Seek to this position before playing", [&] () -> void {
        initial_seek_seconds = stod(*(it++));
    });

    options.section("Playback options:");
    options.flag("--full-screen", "Start full screen", [&] () -> void {
        full_screen = true;
    });
    options.option("--aspect", "MODE", "How the picture is fitted to the window (also cycled with the F key): "
                                      "normal keeps its shape (16:9 MUSE, 4:3 NTSC) with bars where the window "
                                      "is wider or taller (default); zoom fills the window and crops the rest, "
                                      "showing a letterboxed film full width; squeeze is for anamorphic 4:3 discs "
                                      "(a 16:9 picture squeezed into the frame); stretch fills the window ignoring the shape",
                   [&] () -> void {
        const string mode = *(it++);
        aspect_given = true;
        if (mode == "normal")
            aspect_mode = AspectMode::eNormal;
        else if (mode == "zoom")
            aspect_mode = AspectMode::eZoom;
        else if (mode == "squeeze")
            aspect_mode = AspectMode::eSqueeze;
        else if (mode == "stretch")
            aspect_mode = AspectMode::eStretch;
        else {
            cerr << "--aspect must be normal, zoom, squeeze or stretch" << endl;
            exit(1);
        }
    });
    options.flag("--pause", "Start paused", [&] () -> void {
        start_paused = true;
    });
    options.flag("--no-video", "Do not decode video", [&] () -> void {
        decode_video = false;
    });
    options.flag("--no-audio", "Do not decode audio", [&] () -> void {
        decode_audio = false;
    });
    options.flag("--efm", "Take the audio from the EFM (CD) track instead of the MUSE audio, "
                          "or of the analog audio for NTSC (RF input only).  A DTS bitstream "
                          "on the track is detected and decoded automatically", [&] () -> void {
        audio_track = AudioTrack::eEfm;
        audio_given = true;
    });
    options.flag("--ac3", "NTSC: take the audio from the AC3-RF surround track, downmixed to "
                          "stereo (RF input only; decoding needs an FFmpeg build)", [&] () -> void {
        audio_track = AudioTrack::eAc3;
        audio_given = true;
    });
    options.flag("--analog", "NTSC/PAL: keep the analog audio track even when no carrier is found.  "
                             "Without it a disc whose analog carriers are absent (a digital-only "
                             "PAL disc) switches to the EFM track after a second", [&] () -> void {
        audio_track = AudioTrack::eDefault;
        audio_fallback = false;
        audio_given = true;
    });
    options.option("--efm-filter-size", "N",
                   "Adaptive FIR filter size in the EFM timing recovery (default 31, 0 disables it).  "
                   "The E key cycles it during playback", [&] () -> void {
        efm_adaptive_filter_size = stoi(*(it++));
        if (efm_adaptive_filter_size < 0 || efm_adaptive_filter_size > 255)
            throw std::runtime_error("Invalid --efm-filter-size (expected 0..255)");
    });
    options.flag("--all-fields", "Update the display once per field, at 60 Hz (default)", [&] () -> void {
        decode_all_fields = true;
    });
    options.flag("--full-frames-only", "Update the display once per frame, which halves the CPU "
                                       "and GPU load", [&] () -> void {
        decode_all_fields = false;
    });
    options.option("--field-interpolation", "MODE",
                   "Initial de-interlacing, as keys 1/2/3: normal (motion adaptive, default), "
                   "intra-field, inter-frame", [&] () -> void {
        const auto &name = *(it++);
        if      (name == "normal")      field_interpolation_mode = Decoder::FieldInterpolationMode::eNormal;
        else if (name == "intra-field") field_interpolation_mode = Decoder::FieldInterpolationMode::eForceIntraField;
        else if (name == "inter-frame") field_interpolation_mode = Decoder::FieldInterpolationMode::eForceInterFrame;
        else throw std::runtime_error(std::format("Unknown --field-interpolation {} (expected normal|intra-field|inter-frame)", name));
    });
    options.flag("--no-click-repair", "MUSE: leave the demodulator's cycle slips (clicks) unrepaired", [&] () -> void {
        click_repair = false;
    });
    options.flag("--no-3d-comb", "NTSC: start with the temporal Y/C separation off, as key 4", [&] () -> void {
        use_3d_comb = false;
    });
    options.flag("--no-edge-directed", "NTSC/PAL: interpolate the moving parts of the picture from the vertical neighbours only, "
                                       "not along the edge direction", [&] () -> void {
        edge_directed = false;
    });
    options.option("--nr", "LEVEL", "NTSC/PAL: temporal noise reduction on the still parts of the picture, "
                                     "off (default), low or high; also cycled with the 6 key", [&] () -> void {
        const string level = *(it++);
        if (level == "off")       temporal_nr = Decoder::TemporalNr::eOff;
        else if (level == "low")  temporal_nr = Decoder::TemporalNr::eLow;
        else if (level == "high") temporal_nr = Decoder::TemporalNr::eHigh;
        else throw std::runtime_error(std::format("Unknown --nr {} (expected off|low|high)", level));
    });
    options.flag("--no-film-mode", "NTSC: start with the film mode off instead of auto, as key 5 "
                                   "(auto weaves fields by the film frame they came from while "
                                   "a 3:2 pulldown cadence is locked)", [&] () -> void {
        film_mode = false;
    });
    options.flag("--no-dropout", "Leave detected dropouts untouched instead of concealing them", [&] () -> void {
        dropout_mode = DropoutMode::eDisabled;
    });
    options.flag("--highlight-dropout", "Paint dropouts red (luminance) or green (color) instead "
                                        "of concealing them", [&] () -> void {
        dropout_mode = DropoutMode::eHighlight;
    });
    options.option("--eq", "MODE",
                   "MUSE adaptive equalizer: on (default, taps adapt continuously), frozen "
                   "(keep the current taps), off (bypass)", [&] () -> void {
        const auto &name = *(it++);
        if      (name == "off")    eq_mode = MuseAdaptiveEqualizer::Mode::eOff;
        else if (name == "on")     eq_mode = MuseAdaptiveEqualizer::Mode::eAdapt;
        else if (name == "frozen") eq_mode = MuseAdaptiveEqualizer::Mode::eFrozen;
        else throw std::runtime_error(std::format("Unknown --eq mode {} (expected off|on|frozen)", name));
    });
    options.option("--overscan", "PERCENT", "How much of the edges to hide, as a TV does (also cycled with the O key): "
                                            "0 shows the standard picture (default; for NTSC and PAL the 4:3 part of the decoded "
                                            "image, without the blanking margins at the sides; for MUSE the line without "
                                            "the few columns at its ends), a percentage hides that "
                                            "much more in each dimension, and full shows the whole decoded image",
                   [&] () -> void {
        const string value = *(it++);
        overscan_given = true;
        if (value == "full") {
            full_image = true;
        } else {
            full_image = false;
            overscan = stod(value) / 100.0;
            if (overscan < 0.0 || overscan > 0.25) {
                cerr << "--overscan must be full or a percentage from 0 to 25" << endl;
                exit(1);
            }
        }
    });
    options.option("--black-level", "MODE", "NTSC: where the disc puts black: auto reads it off the picture "
                                            "(default), m forces NTSC-M (US discs, 7.5 IRE above blanking), j forces "
                                            "NTSC-J (Japanese discs, black at blanking); also cycled with the J key",
                   [&] () -> void {
        const string mode = *(it++);
        black_level_given = true;
        if (mode == "auto")
            black_level_mode = Decoder::BlackLevelMode::eAuto;
        else if (mode == "m" || mode == "M")
            black_level_mode = Decoder::BlackLevelMode::eM;
        else if (mode == "j" || mode == "J")
            black_level_mode = Decoder::BlackLevelMode::eJ;
        else {
            cerr << "--black-level must be auto, m or j" << endl;
            exit(1);
        }
    });
    options.flag("--repeat", "Play the file again from its start when it ends (the R key toggles "
                             "it; remembered per disc)", [&] () -> void {
        repeat_given = true;
    });
    options.option("--audio-channels", "MODE", "The channels heard of two-channel audio: stereo (default), "
                                                "left or right, for a bilingual disc (the B key cycles them; "
                                                "remembered per disc; --write keeps both channels)", [&] () -> void {
        audio_channels = *(it++);
        if (audio_channels != "stereo" && audio_channels != "left" && audio_channels != "right") {
            cerr << "--audio-channels must be stereo, left or right" << endl;
            exit(1);
        }
    });
    options.option("--tint", "DEGREES", "NTSC/PAL: rotate the chroma hue, like a TV's tint control "
                                        "(default 0; the K and L keys adjust it while playing)", [&] () -> void {
        tint_degrees = (float)stod(*(it++));
        tint_given = true;
    });
    options.option("--saturation", "FACTOR", "NTSC/PAL: scale the chroma gain (default 1.0)", [&] () -> void {
        saturation = (float)stod(*(it++));
    });
    options.option("--cx", "MODE", "NTSC analog audio CX expansion: auto follows the disc's VBI "
                                   "flag (default), on/off force it (also toggled with the X key)",
                   [&] () -> void {
        const string mode = *(it++);
        cx_given = true;
        if (mode == "auto")
            cx_mode = Decoder::CxMode::eAuto;
        else if (mode == "on")
            cx_mode = Decoder::CxMode::eOn;
        else if (mode == "off")
            cx_mode = Decoder::CxMode::eOff;
        else {
            cerr << "--cx must be auto, on or off" << endl;
            exit(1);
        }
    });
    options.option("--subtitles-file", "FILE", "Start with the SRT subtitles in FILE (a path or an "
                                               "http:// address) as the primary track.  The subtitle tracks are otherwise the "
                                               ".srt files next to the input whose names start with "
                                               "the input's name minus its extension (capture.ja.srt "
                                               "for capture.raw), found without an option; the first "
                                               "one alphabetically starts as the primary track, and "
                                               "the [ and ] keys cycle the primary and secondary track", [&] () -> void {
        subtitles_file = expandHome(*(it++));
        if (!inputIsUrl(*subtitles_file) && !filesystem::exists(*subtitles_file)) {
            cerr << "Subtitle file not found: " << *subtitles_file << endl;
            exit(EXIT_FAILURE);
        }
    });
    options.option("--subtitle-offset", "SECONDS", "Delay the subtitles by this much; negative "
                                                   "shows them earlier.  Useful for tracks timed "
                                                   "against a --write render rather than the "
                                                   "disc's own time code", [&] () -> void {
        subtitle_offset_seconds = stod(*(it++));
    });
    options.option("--ocr", "DIR", "OCR burned-in Japanese subtitles during playback into a "
                                   "live \"OCR\" subtitle track, selectable like any other with "
                                   "the [ and ] keys.  DIR holds the PP-OCR text detection and "
                                   "recognition models (the .onnx files with \"det\" and \"rec\" "
                                   "in their names)", [&] () -> void {
        ocr_models_dir = *(it++);
#ifndef HAVE_OCR
        cerr << "--ocr requires a build with -DUSE_OCR=ON" << endl;
        exit(EXIT_FAILURE);
#endif
        if (!filesystem::is_directory(*ocr_models_dir)) {
            cerr << "OCR model directory not found: " << *ocr_models_dir << endl;
            exit(EXIT_FAILURE);
        }
    });
    options.option("--ocr-translate", "URL", "Translate the OCR track into a live \"OCR-EN\" "
                                             "track via the OpenAI-compatible server at URL "
                                             "(llama.cpp, Ollama, vLLM, ...; e.g. "
                                             "http://localhost:11434).  $OPENAI_API_KEY is sent "
                                             "as a bearer token if set.  Requires --ocr",
                   [&] () -> void {
        ocr_translate_url = *(it++);
    });
    options.option("--ocr-translate-model", "NAME", "Model for --ocr-translate (default: the "
                                                    "first one the server reports)", [&] () -> void {
        ocr_translate_model = *(it++);
    });
    options.option("--ocr-script", "SCRIPT", "Script a text row must contain to count as a "
                                             "subtitle: cjk (default; Japanese and Chinese), "
                                             "latin, or any (keep everything, e.g. credits)",
                   [&] () -> void {
        ocr_script = *(it++);
        if (ocr_script != "cjk" && ocr_script != "latin" && ocr_script != "any") {
            cerr << "--ocr-script must be cjk, latin or any" << endl;
            exit(EXIT_FAILURE);
        }
    });
    options.option("--ocr-language", "NAME", "Language of the burned-in subtitles, for the "
                                             "translation prompt (default Japanese).  Pick a "
                                             "matching recognition model for --ocr and "
                                             "--ocr-script accordingly", [&] () -> void {
        ocr_source_language = *(it++);
    });
    options.option("--ocr-translate-to", "NAME", "Language to translate the subtitles into "
                                                 "(default English).  The live track and saved "
                                                 "file are named after its first two letters",
                   [&] () -> void {
        ocr_target_language = *(it++);
    });
    options.flag("--ocr-write", "Save the cues collected by --ocr at exit, with their original "
                                "imprint timing, as <input>.OCR.srt (and <input>.OCR-EN.srt with "
                                "--ocr-translate) next to the input file, where --subtitles "
                                "finds them on the next playback", [&] () -> void {
        ocr_write = true;
    });
    options.flag("--cc-write", "Save the line-21 closed captions decoded during NTSC playback "
                               "at exit as <input>.CC.srt next to the input file, where "
                               "--subtitles finds them on the next playback", [&] () -> void {
        cc_write = true;
    });
    options.option("--signature-write", "FILE", "Record the picture signature of the disc as it plays "
                                                "(block means of every frame with its disc code) "
                                                "into FILE, for recognizing the disc on a later play", [&] () -> void {
        signature_write_path = *(it++);
    });
    options.option("--ldg", "LIST", "The CD+G channels of the digital sound track's graphics (the LD-G subtitles "
                                    "of some laserdiscs, karaoke lyrics) drawn over the picture: channel numbers "
                                    "0-15 comma separated, or off; channel 0 alone by default, as a player "
                                    "shows it.  The menu's Subtitles page toggles the channels a disc uses; "
                                    "remembered per disc", [&] () -> void {
        ldg_given = *(it++);
        if (ldg_given != "off")
            ldgChannelsFromList(ldg_given); // refuses a bad list
    });
    options.flag("--cc", "Show the line-21 closed captions of an NTSC disc from the start "
                         "(the CC track is otherwise selected with the [ key)", [&] () -> void {
        cc_show = true;
    });
    options.option("--subtitle-font", "FILE", "TrueType font for the subtitles (default: the "
                                              "bundled Noto Sans JP)", [&] () -> void {
        subtitle_font_path = *(it++);
        if (!filesystem::exists(*subtitle_font_path)) {
            cerr << "Subtitle font not found: " << *subtitle_font_path << endl;
            exit(EXIT_FAILURE);
        }
    });
    options.flag("--browse", "Start in the file browser (the on-screen menu's Open page) instead of "
                             "with an input file; the Apple TV app always does", [&] () -> void {
        browse = true;
    });
    options.flag("--no-state", "Neither read nor write what museld remembers between runs (the recent "
                               "addresses, and per disc the aspect, overscan, audio and subtitle choices): "
                               "the run starts from the options alone and leaves no record, for tests and "
                               "measurements", [&] () -> void {
        saved_state.disable();
    });
    options.flag("--no-sync", "Decode as fast as the machine allows instead of at playback speed",
                 [&] () -> void {
        no_sync = true;
    });
    options.flag("--no-keys", "Ignore the keyboard and open the window without taking input focus, "
                              "for runs made beside other work (measurements, scripts): nothing typed "
                              "elsewhere can pause or change the decode; the close button still quits.  "
                              "Picture stops are ignored, since no key could release them",
                 [&] () -> void {
        no_keys = true;
    });

    options.section("Output options:");
    options.option("--export-frame", "FILE", "Save one decoded frame as PNG to FILE and quit", [&] () -> void {
        export_frame_filename = *(it++);
    });
    options.option("--export-frame-at", "SECONDS",
                   "Stream position of the frame saved by --export-frame (absolute, like --seek, "
                   "not a delay after it), which also gives the decoder a warm-up run "
                   "(default: the first decoded frame)", [&] () -> void {
        export_frame_at_seconds = stod(*(it++));
    });
    options.option("--write", "FILE", "Write the decoded video and audio to a media file "
                                      "(requires FFmpeg)", [&] () -> void {
#ifdef HAVE_LIBAV
        output_filename = *(it++);
#else
        throw std::runtime_error("FFMPEG is not available");
#endif
    });
    options.option("--write-audio", "TRACKS",
                   "The audio streams of the --write file, a comma-separated list of analog, efm "
                   "and ac3 (NTSC/PAL) or of muse and efm (MUSE) in the order the streams are to "
                   "have (default: the track played, as one stream).  Every listed track is "
                   "demodulated and decoded besides the one played, the AC3 track as its original "
                   "bitstream; a listed track the disc does not have gives a silent stream", [&] () -> void {
        const std::string list = *(it++);
        write_audio.clear();
        for (size_t at = 0; at <= list.size();) {
            const size_t comma = std::min(list.find(',', at), list.size());
            const std::string name = list.substr(at, comma - at);
            AudioTrack track;
            if (name == "analog" || name == "muse") track = AudioTrack::eDefault;
            else if (name == "efm") track = AudioTrack::eEfm;
            else if (name == "ac3") track = AudioTrack::eAc3;
            else throw std::runtime_error(std::format("--write-audio: unknown track '{}' (expected analog, efm or ac3; muse or efm on MUSE)", name));
            if (std::find(write_audio.begin(), write_audio.end(), track) != write_audio.end())
                throw std::runtime_error(std::format("--write-audio: {} listed twice", name));
            write_audio.push_back(track);
            at = comma + 1;
        }
    });
    options.option("--write-overscan", "PERCENT", "Crop the --write file as --overscan crops the display: 0 writes the "
                   "standard picture (for NTSC and PAL the 4:3 picture without the blanking margins, for MUSE the line "
                   "without the few columns at its ends), a percentage that much less in each dimension, and full "
                   "(default) the whole decoded image", [&] () -> void {
        const string value = *(it++);
        if (value == "full") {
            video_out.crop_full_image = true;
        } else {
            video_out.crop_overscan = stod(value) / 100.0;
            if (video_out.crop_overscan < 0.0 || video_out.crop_overscan > 0.25) {
                cerr << "--write-overscan must be full or a percentage from 0 to 25" << endl;
                exit(1);
            }
            video_out.crop_full_image = false;
        }
    });
    options.option("--write-preset", "PRESET",
                   "Media file preset: standard (H.264 + AAC in MP4, default) or archival "
                   "(lossless FFV1 16-bit + PCM in Matroska)", [&] () -> void {
        const auto &name = *(it++);
        if      (name == "standard") write_preset = VideoWriterPreset::eStandard;
        else if (name == "archival") write_preset = VideoWriterPreset::eArchival;
        else throw std::runtime_error(std::format("Unknown --write-preset {} (expected standard|archival)", name));
    });
    options.option("--write-duration", "SECONDS",
                   "Finalize the media file after this much video (default: run to the end of "
                   "the input)", [&] () -> void {
        write_duration_seconds = stod(*(it++));
    });
    options.option("--write-muse16", "FILE",
                   "Re-encode the input to the 16.2 MHz MUSE format that --input-type muse-16 "
                   "reads", [&] () -> void {
        muse_output_filename = *(it++);
    });

    options.section("Diagnostics:");
    // The log specification: a letter per category (MPAVDIO for Main(Application),
    // Performance, Audio, Video, Decoder, Input, and Output) followed by a level
    // 0-4 (Off, Error, Warn, Info, Debug).  Default is Warn for all categories.
    // Applied from MUSELD_LOG at start (the tvOS app has no command line) and
    // from --log, in that order
    const auto apply_log_spec = [&log_selection](const string &spec) {
        if (spec.length() % 2)
            throw runtime_error("Log specification should have even length");
        auto parseLevel = [](char c) -> LogPriority {
            switch (c) {
                case '0': return eOff;
                case '1': return eError;
                case '2': return eWarn;
                case '3': return eInfo;
                case '4': return eDebug;
                default: throw runtime_error("Invalid log level");
            }
        };
        for (size_t i = 0; i < spec.length(); i += 2) {
            switch (spec[i]) {
                case 'M': log_selection[eApplication] = parseLevel(spec[i + 1]); break;
                case 'P': log_selection[ePerformance] = parseLevel(spec[i + 1]); break;
                case 'A': log_selection[eAudio] = parseLevel(spec[i + 1]); break;
                case 'V': log_selection[eVideo] = parseLevel(spec[i + 1]); break;
                case 'D': log_selection[eDecoder] = parseLevel(spec[i + 1]); break;
                case 'I': log_selection[eInput] = parseLevel(spec[i + 1]); break;
                case 'O': log_selection[eOutput] = parseLevel(spec[i + 1]); break;
                default: throw runtime_error("Unknown log category");
            }
        }
    };
    if (const char *spec = getenv("MUSELD_LOG"); spec != nullptr && *spec)
        apply_log_spec(spec);
    options.option("--log", "SPEC",
                   "Log level per category, e.g. A3V4.  Categories are MPAVDIO (Main, "
                   "Performance, Audio, Video, Decoder, Input, Output) and levels 0-4 "
                   "(off, error, warn, info, debug; default 2); MUSELD_LOG in the environment "
                   "is the same", [&] () -> void {
        apply_log_spec(*(it++));
    });
    options.flag("--benchmark-shaders", "Print GPU shader timing statistics when playback ends",
                 [&] () -> void {
        benchmark_shaders = true;
    });
    options.flag("--help", "This text", [&] () -> void {
        usage(cout, EXIT_SUCCESS);
    });

    try {
        bool input_file_given = false;
        // Options apply to the input files that follow them, so any left over when
        // the arguments run out did nothing.  Remember them to say so afterwards.
        vector<string> trailing_options;
        // The window and the device outlive the inputs (as does saved_state, above)
        PlayerSurface surface;
#if defined(__APPLE__) && TARGET_OS_TV
        constexpr bool is_tvos = true;
#else
        constexpr bool is_tvos = false;
#endif
        // What the previous input of this run ended with, carried to the next
        // one of the same standard (NTSC, PAL or MUSE): the keys' changes to the
        // disc settings then hold across the sides of a disc, as the options do
        std::optional<DiscSettings> carried_settings;
        std::optional<InputType> carried_type;
        // The disc settings given as options, which beat a disc's memory
        const auto given_settings = [&] {
            DiscSettings g;
            if (aspect_given) g.aspect = aspect_mode == AspectMode::eZoom ? "zoom" : aspect_mode == AspectMode::eSqueeze ? "squeeze"
                                       : aspect_mode == AspectMode::eStretch ? "stretch" : "normal";
            if (overscan_given) g.overscan = full_image ? "full" : std::format("{:g}", overscan);
            if (audio_given) g.audio = audio_track == AudioTrack::eEfm ? "efm" : audio_track == AudioTrack::eAc3 ? "ac3" : "default";
            if (black_level_given) g.black_level = black_level_mode == Decoder::BlackLevelMode::eM ? "m"
                                                 : black_level_mode == Decoder::BlackLevelMode::eJ ? "j" : "auto";
            if (cx_given) g.cx = cx_mode == Decoder::CxMode::eOff ? "off" : cx_mode == Decoder::CxMode::eOn ? "on" : "auto";
            if (tint_given) g.tint = std::format("{:g}", tint_degrees);
            g.channels = audio_channels;
            if (repeat_given) g.repeat = "on";
            if (!ldg_given.empty()) g.ldg = ldg_given;
            return g;
        };
        const auto decodes_alike = [](InputType a, InputType b) {
            const auto family = [](InputType t) { return t == eNtscRf ? 0 : t == ePalRf ? 1 : 2; };
            return family(a) == family(b);
        };
        // Plays (or probes) one input, with the options in effect now; returns the
        // location the browser chose to play next, if any
        auto play_input = [&](const string &name) -> std::optional<string> {
            input_file_given = true;
            trailing_options.clear(); // these applied to this file
            if (initial_seek_seconds != 0 && inputIsLive(name)) {
                throw InputError("Initial seek is not compatible with a live input (a fifo, a pipe or a udp:// stream)");
            }
            if (!inputExists(name)) {
                throw InputError(std::string("File not found: ") + name);
            }

            StreamLogger log(log_selection, std::cerr, true);
            // The --write file's own logger, with the selection in effect
            // where the file is opened (it outlives this input's logger)
            if (output_filename && !video_out.log)
                video_out.log = make_unique<StreamLogger>(log_selection, std::cerr, true);

            // What the options say about this input, each on its own: the
            // type, the sample rate and the sample format.  Whatever they
            // leave open is detected from the content, or taken from the
            // packets of an ethadc stream; what they give is used as given
            // and never measured.
            const bool type_given = input_type_option.has_value();
            std::optional<InputFormat> resolved_format = input_format_option;
            if (!resolved_format)
                resolved_format = inputFormatFromFilename(name);
            InputType file_input_type = input_type_option.value_or(eMuseRf);
            std::optional<double> known_sample_frequency = sample_frequency_option;

            // The input is opened once, here: a live input (a fifo, a pipe,
            // the network stream) cannot be opened again at the point the
            // detection leaves it, so the player continues from the same one
            PreparedInput input(name, openByteSource(name, &log), resolved_format);

            // An ethadc stream says in every packet what it carries, so the
            // format and the rate come from there; an option that says
            // otherwise is a mistake, not an override.  Only the type is
            // left for the content probe (or --input-type)
            if (inputIsNetworkStream(name)) {
                constexpr double c_stream_wait_seconds = 30;
                cout << std::format("Waiting for the ethadc stream on {} ...", name) << endl;
                const auto stream = networkStreamInfo(input.source(), c_stream_wait_seconds);
                if (!stream) {
                    throw InputError(std::format("No stream arrived on {} within {:.0f} s", name, c_stream_wait_seconds));
                }
                if (resolved_format && *resolved_format != stream->format) {
                    throw InputError(std::format("{}: the stream carries {} samples, not {} as --input-format says",
                                        name, inputFormatName(stream->format), inputFormatName(*resolved_format)));
                }
                if (known_sample_frequency &&
                        abs(*known_sample_frequency - stream->sample_frequency) > 1e-6 * stream->sample_frequency) {
                    throw InputError(std::format("{}: the stream is sampled at {:.4g}e6 Hz, not {:.4g}e6 as --sample-freq says",
                                        name, stream->sample_frequency / 1e6, *known_sample_frequency / 1e6));
                }
                resolved_format = stream->format;
                input.setFormat(stream->format);
                known_sample_frequency = stream->sample_frequency;
                cout << std::format("{}: the stream carries {} samples at {:.4g}e6 Hz", name,
                                    inputFormatName(stream->format), stream->sample_frequency / 1e6) << endl;
            }
            double file_sample_frequency = known_sample_frequency.value_or(0);

            // The rate follows from the line period under whichever type is
            // in effect, so with the type given only the line structure has
            // to be found, not the type; and a format the extension did not
            // give is detected whatever else is known
            const bool needs_probe = probe_only || !type_given || !resolved_format ||
                    (!known_sample_frequency && file_input_type != eMuse16MHz);
            if (needs_probe) {
                if (input.isLive())
                    cout << std::format("Detecting the input type from the first samples {} ...",
                                        inputIsStdin(name) ? "on stdin" : "of " + name) << endl;
                const InputProbeResult probe = probeInput(log, input, resolved_format, !type_given || probe_only);
                if (probe_only) {
                    printProbeResult(name, probe);
                    return std::nullopt;
                }
                if (!resolved_format)
                    resolved_format = probe.format;

                InputType detected_type = eMuseRf;
                bool type_detected = true;
                switch (probe.type) {
                    case InputProbeResult::Type::eNtscRf:         detected_type = eNtscRf; break;
                    case InputProbeResult::Type::ePalRf:          detected_type = ePalRf; break;
                    case InputProbeResult::Type::eMuseRf:         detected_type = eMuseRf; break;
                    case InputProbeResult::Type::eMuse16Baseband: detected_type = eMuse16MHz; break;
                    case InputProbeResult::Type::eUnknown:        type_detected = false; break;
                }
                if (!input_type_option) {
                    if (!type_detected) {
                        throw InputError(std::format(
                                "Could not determine the input type of {} -- give --input-type "
                                "explicitly (--probe prints what the detection measured)", name));
                    }
                    file_input_type = detected_type;
                } else if (type_detected && detected_type != file_input_type) {
                    cerr << std::format("Warning: {} looks like --input-type {}",
                                        name, detected_type == eNtscRf ? "ntsc-rf" :
                                             detected_type == ePalRf ? "pal-rf" :
                                             detected_type == eMuseRf ? "muse-rf" : "muse-16") << endl;
                }

                if (!known_sample_frequency) {
                    // The rate follows from the line period under whichever
                    // type is in effect, so an explicit --input-type gets a
                    // rate even when the classification was ambiguous
                    auto hypothesis =
                            file_input_type == eNtscRf    ? InputProbeResult::Type::eNtscRf :
                            file_input_type == ePalRf     ? InputProbeResult::Type::ePalRf :
                            file_input_type == eMuse16MHz ? InputProbeResult::Type::eMuse16Baseband :
                                                            InputProbeResult::Type::eMuseRf;
                    file_sample_frequency = estimateSampleFrequency(probe, hypothesis);
                    if (file_sample_frequency == 0) {
                        throw InputError(std::format("Could not measure the sample rate of {} -- "
                                                     "give --sample-freq explicitly", name));
                    }
                }
                cout << std::format("{}: {} {} at {:.4g}e6 Hz",
                                    name, inputFormatName(resolved_format.value_or(eSint16)),
                                    file_input_type == eNtscRf ? "NTSC RF" :
                                    file_input_type == ePalRf ? "PAL RF" :
                                    file_input_type == eMuseRf ? "MUSE RF" :
                                    file_input_type == eMuse16MHz ? "MUSE baseband" : "oversampled MUSE baseband",
                                    file_sample_frequency / 1e6) << endl;
            }

            if (!resolved_format) {
                throw InputError("No input format specified and unknown input file extension");
            }
            input.setFormat(*resolved_format);

            SubtitleSetup subtitle_setup;
            subtitle_setup.font_path = subtitle_font_path;
            subtitle_setup.offset_seconds = subtitle_offset_seconds;
            subtitle_setup.ocr_models_dir = ocr_models_dir;
            if (ocr_translate_url && !ocr_models_dir) {
                throw InputError("--ocr-translate requires --ocr");
            }
            subtitle_setup.ocr_translate_url = ocr_translate_url;
            subtitle_setup.ocr_translate_model = ocr_translate_model;
            if (const char *key = getenv("OPENAI_API_KEY"))
                subtitle_setup.ocr_translate_key = key;
            subtitle_setup.ocr_script = ocr_script;
            subtitle_setup.ocr_source_language = ocr_source_language;
            subtitle_setup.ocr_target_language = ocr_target_language;
            if (ocr_write) {
                if (!ocr_models_dir) {
                    throw InputError("--ocr-write requires --ocr");
                }
                const filesystem::path input_path(name);
                subtitle_setup.ocr_write_stem =
                        (input_path.parent_path() / input_path.stem()).string();
            }
            subtitle_setup.cc_show = cc_show;
            subtitle_setup.signature_write_path = signature_write_path;
            if ((cc_write || cc_show) && file_input_type != eNtscRf)
                cerr << std::format("Warning: {} does nothing here: closed captions exist only on NTSC discs",
                                    cc_write ? "--cc-write" : "--cc") << endl;
            if (cc_write) {
                const filesystem::path input_path(name);
                subtitle_setup.cc_write_stem =
                        (input_path.parent_path() / input_path.stem()).string();
            }
            // The .srt files next to the input are its subtitle tracks, no
            // option needed (none for stdin, whose neighbours are unknown).  A
            // file whose label is a live track's (the "CC" track of an NTSC
            // disc, which --cc-write saved the file from) is left out: the
            // live track is the same captions
            if (!inputIsStdin(name)) {
                std::vector<std::string> live_labels;
                if (file_input_type == eNtscRf && VideoStandard::ntsc().has_closed_captions)
                    live_labels.emplace_back("CC");
                for (auto &file : discoverSubtitleFiles(name))
                    if (std::find(live_labels.begin(), live_labels.end(), file.label) == live_labels.end())
                        subtitle_setup.files.emplace_back(std::move(file.label), std::move(file.location));
            }
            if (subtitles_file) {
                // If the discovery also found the file, keep the discovered entry
                // (with its short label); otherwise add it, labeled by filename.
                const bool is_url = inputIsUrl(*subtitles_file);
                std::error_code ec;
                const auto canon = filesystem::weakly_canonical(*subtitles_file, ec);
                subtitle_setup.primary_explicit = true;
                for (size_t i = 0; i < subtitle_setup.files.size(); i++)
                    if (is_url ? subtitle_setup.files[i].second == *subtitles_file
                               : filesystem::weakly_canonical(subtitle_setup.files[i].second, ec) == canon)
                        subtitle_setup.primary_index = (int)i;
                if (subtitle_setup.primary_index < 0) {
                    subtitle_setup.files.emplace_back(
                            filesystem::path(*subtitles_file).stem().string(), *subtitles_file);
                    subtitle_setup.primary_index = (int)subtitle_setup.files.size() - 1;
                }
            } else if (!subtitle_setup.files.empty()) {
                subtitle_setup.primary_index = 0;
            }

            const double export_frame_after_seconds = max(0.0, export_frame_at_seconds - initial_seek_seconds);
            if (export_frame_filename && initial_seek_seconds > 0 && export_frame_at_seconds <= initial_seek_seconds)
                cerr << std::format(
                        "Warning: --export-frame will save the first decoded frame, which comes out black "
                        "(the decoder has not locked yet). --export-frame-at takes the absolute stream "
                        "position of the frame to save -- not a delay after --seek -- and must lie beyond "
                        "the seek position ({} s) to give the decoder a warm-up run.",
                        initial_seek_seconds) << endl;

            // One process_file() call per input type; a live input that turns
            // out to carry another type comes back with the stream to go on
            // from.  Only a live input whose type was detected is watched.
            PlayOutcome outcome;
            do {
            const std::optional<InputProbeResult::Type> watch_type =
                    input.isLive() && !input_type_option ? probeTypeOf(file_input_type) : std::nullopt;
            switch (file_input_type) {
                case eNtscRf:
                case ePalRf: {
                    const VideoStandard &standard = file_input_type == eNtscRf ? VideoStandard::ntsc()
                                                                                : VideoStandard::pal();
                    subtitle_setup.ntsc_cc = standard.has_closed_captions;
                    auto make_reader = [&](musevk::VulkanManager &manager) -> std::unique_ptr<FrameReader<SdtvInputBlock>> {
                        return make_unique<SdtvFrameReader>(
                                    log, executable_dir, manager, std::move(input),
                                    file_sample_frequency, initial_seek_seconds, benchmark_shaders, audio_track,
                                    efm_adaptive_filter_size, muse_output_filename, standard);
                    };
                    outcome = process_file<SdtvInputBlock>(log, executable_dir, surface, saved_state, name, make_reader, watch_type, &standard, decode_all_fields,
                                                 full_screen, aspect_mode, full_image, overscan, no_sync, no_keys, start_paused, field_interpolation_mode, use_3d_comb, click_repair, film_mode, temporal_nr, edge_directed, cx_mode, black_level_mode, decode_video, dropout_mode, decode_audio,
                                                 audio_track, audio_fallback,
                                                 benchmark_shaders, eq_mode, eq_alpha, tint_degrees, saturation, output_filename, write_preset, write_audio, video_out,
                                 subtitle_setup,
                                 export_frame_filename, export_frame_after_seconds, write_duration_seconds,
                                 initial_seek_seconds, start_position, is_tvos || browse, given_settings(),
                                 carried_type && decodes_alike(*carried_type, file_input_type) && !carried_settings->empty() ? carried_settings : std::nullopt);
                    break;
                }
                case eMuse16MHz: {
                    auto make_reader = [&](musevk::VulkanManager &) -> std::unique_ptr<FrameReader<MuseInputBlock>> {
                        return make_unique<PhaseCorrect16MHzFrameReader>(
                                log, std::move(input), initial_seek_seconds, muse_output_filename);
                    };
                    outcome = process_file<MuseInputBlock>(log, executable_dir, surface, saved_state, name, make_reader, std::nullopt, nullptr, decode_all_fields,
                                 full_screen, aspect_mode, full_image, overscan, no_sync, no_keys, start_paused, field_interpolation_mode, use_3d_comb, click_repair, film_mode, temporal_nr, edge_directed, cx_mode, black_level_mode, decode_video, dropout_mode, decode_audio,
                                 audio_track, audio_fallback, benchmark_shaders, eq_mode, eq_alpha, tint_degrees, saturation, output_filename, write_preset, write_audio, video_out,
                                 subtitle_setup,
                                 export_frame_filename, export_frame_after_seconds, write_duration_seconds,
                                 initial_seek_seconds, start_position, is_tvos || browse, given_settings(),
                                 carried_type && decodes_alike(*carried_type, file_input_type) && !carried_settings->empty() ? carried_settings : std::nullopt);
                    break;
                }
                case eMuseOversampled:
                case eMuseRf: {
                    auto make_reader = [&](musevk::VulkanManager &manager) -> std::unique_ptr<FrameReader<MuseInputBlock>> {
                        return make_unique<MuseFrameReader>(
                                log, executable_dir, manager, std::move(input),
                                file_sample_frequency, initial_seek_seconds, file_input_type == eMuseRf, benchmark_shaders,
                                audio_track == AudioTrack::eEfm, efm_adaptive_filter_size, muse_output_filename);
                    };
                    outcome = process_file<MuseInputBlock>(log, executable_dir, surface, saved_state, name, make_reader, watch_type, nullptr, decode_all_fields,
                                 full_screen, aspect_mode, full_image, overscan, no_sync, no_keys, start_paused, field_interpolation_mode, use_3d_comb, click_repair, film_mode, temporal_nr, edge_directed, cx_mode, black_level_mode, decode_video, dropout_mode, decode_audio,
                                 audio_track, audio_fallback, benchmark_shaders, eq_mode, eq_alpha, tint_degrees, saturation, output_filename, write_preset, write_audio, video_out,
                                 subtitle_setup,
                                 export_frame_filename, export_frame_after_seconds, write_duration_seconds,
                                 initial_seek_seconds, start_position, is_tvos || browse, given_settings(),
                                 carried_type && decodes_alike(*carried_type, file_input_type) && !carried_settings->empty() ? carried_settings : std::nullopt);
                    break;
                }
                default:
                    throw std::runtime_error("Unknown input type: {}");
            }
            if (outcome.settings_at_end) {
                // What the keys changed on this input, over what they changed on
                // the ones before it in this run (a third side still gets what
                // the first set), as long as the standard stays the same
                if (!carried_settings || !carried_type || !decodes_alike(*carried_type, file_input_type))
                    carried_settings = DiscSettings{};
                const DiscSettings &d = *outcome.settings_at_end;
                for (const auto &[from, to] : {std::pair{&d.aspect, &carried_settings->aspect}, std::pair{&d.overscan, &carried_settings->overscan},
                                               std::pair{&d.audio, &carried_settings->audio}, std::pair{&d.subtitle, &carried_settings->subtitle},
                                               std::pair{&d.subtitle2, &carried_settings->subtitle2}, std::pair{&d.black_level, &carried_settings->black_level},
                                               std::pair{&d.cx, &carried_settings->cx}, std::pair{&d.tint, &carried_settings->tint},
                                               std::pair{&d.channels, &carried_settings->channels},
                                               std::pair{&d.repeat, &carried_settings->repeat}})
                    if (!from->empty())
                        *to = *from;
                carried_type = file_input_type;
            }
            if (outcome.switch_to && output_filename) {
                // A written file has one picture size and standard: the
                // recording ends here rather than being overwritten
                log.warn(eApplication, std::format("The live input changed to {}; --write records one type, so playback stops here",
                                                   *outcome.switch_to == eNtscRf ? "NTSC" : *outcome.switch_to == ePalRf ? "PAL" : "MUSE"));
                outcome.switch_to.reset();
            }
            if (outcome.switch_to) {
                // The stream continues under the new type from where the old
                // reader stopped; nothing is seeked or probed again
                log.info(eApplication, std::format("Playing on as {}", *outcome.switch_to == eNtscRf ? "NTSC" : *outcome.switch_to == ePalRf ? "PAL" : "MUSE"));
                file_input_type = *outcome.switch_to;
                input = PreparedInput(name, std::move(outcome.input), *resolved_format);
                initial_seek_seconds = 0;
                start_position = std::nullopt;
            }
            } while (outcome.switch_to);
            return outcome.open_next;
        };
        // Plays an input and whatever the browser chooses after it
        auto play_from = [&](std::optional<string> next) {
            while (next)
                next = play_input(*next);
        };
        while (it != args.cend()) {
            if (const CliOptions::Option *option = options.find(*it)) {
                it++;
                if (option->takesArgument() && it == args.cend())
                    throw runtime_error(std::format("{} needs an argument ({})", option->name, option->argument));
                option->action();
                trailing_options.push_back(option->name);
            } else if (it->find("!", 0) == 0) {
                it++; // used to ignore options (to easily enable/disable options in CLion debug settings)
            } else if (*it != "-" && it->find("-", 0) == 0) {
                cerr << "Unknown option: " << *it << endl;
                usage(cerr, EXIT_FAILURE);
            } else {
                play_from(expandHome(*it));
                it++;
            }
        }
        // No file named, but something piped or redirected in: that is the input,
        // as for the other command line tools, and the options that came last
        // are meant for it.  A terminal (or nothing at all) on stdin is not.
        if (!input_file_given && !browse && stdinCarriesInput())
            play_from(std::string("-"));
        // Options are applied to the files that follow them, so trailing ones were
        // parsed and then never used.  That is legal syntax -- it is how a second
        // file is given different settings -- so it cannot be an error, but it is
        // almost always a mistake worth pointing out.
        if (input_file_given && !trailing_options.empty()) {
            string names;
            for (const auto &name : trailing_options)
                names += (names.empty() ? "" : " ") + name;
            cerr << std::format("Warning: {} came after the last input file and had no effect: {}\n"
                                "Options apply to the input files that follow them, so they belong "
                                "before the file they are meant for.",
                                trailing_options.size() == 1 ? "this option" : "these options", names)
                 << endl;
        }
        // Nothing to play is not an error, but say so: an empty command line
        // otherwise looks just like the player failing to start
        if (!input_file_given && (is_tvos || browse)) {
            // No input and no command line to speak of: the browser chooses, and
            // the player returns to it when the input ends
            StreamLogger log(log_selection, std::cerr, true);
            std::string message; // what went wrong with the last choice, shown in the browser
            for (;;) {
                const auto chosen = browseForInput(log, executable_dir, surface, saved_state, full_screen, no_keys, no_sync, is_tvos, message);
                if (!chosen)
                    break;
                message.clear();
                try {
                    play_from(*chosen);
                } catch (const exception &x) {
                    // An input that cannot be played (not found, unknown type, a reader's
                    // error): back to the browser with the reason, not out of the app
                    log.error(eApplication, x.what());
                    message = x.what();
                    saved_state.removeRecent(*chosen); // not worth offering again
                }
            }
        } else if (!input_file_given) {
            cerr << "No input file given -- museld plays a capture file, so it needs one to play." << endl;
            cerr << "Run \"museld --help\" for the options, or give a filename:  museld capture.lds" << endl;
            cerr << "(A capture piped in is played too:  capture-program | museld -; --browse opens the file browser)" << endl;
        }
        video_out.close(); // finalizes the --write file, if one is open
    } catch (const InputError &x) {
        cerr << x.what() << endl;
        video_out.close();
        return leave(EXIT_FAILURE);
    } catch (const exception &x) {
        StreamLogger log(StreamLogger::c_log_all, std::cerr, true);
        log.error(eApplication, x.what());
        video_out.close();
        return leave(EXIT_FAILURE);
    }

    return leave(EXIT_SUCCESS);
}
