// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cmath>
#include <format>
#include "PlayerMenu.h"
#include "PlayerActions.h"
#include "PlayerState.h"
#include "PositionEntry.h"

namespace {

using namespace PlayerActions;

MenuItem setting(std::string label, std::string hint, std::function<std::string()> value, std::function<void(int)> step,
                 std::function<bool()> enabled = {}) {
    MenuItem item;
    item.label = std::move(label);
    item.hint = std::move(hint);
    item.value = std::move(value);
    item.step = std::move(step);
    item.enabled = std::move(enabled);
    return item;
}

MenuItem action(std::string label, std::string hint, std::function<void()> activate, std::function<bool()> enabled = {}) {
    MenuItem item;
    item.label = std::move(label);
    item.hint = std::move(hint);
    item.activate = std::move(activate);
    item.enabled = std::move(enabled);
    return item;
}

std::string onOff(bool on) { return on ? "ON" : "OFF"; }

// Whether the disc playing is CAV (frame numbers) rather than CLV (a time
// code); CLV until the code has said
bool discIsCav(const PlayerState &s) {
    const auto &info = s.last_decoded.disc_info;
    return info && info->isClv().has_value() && !*info->isClv();
}

void startGoToEntry(Menu &menu, PlayerState &s, ReaderControls &r, Logger &log, PositionSearch::Target::Kind kind) {
    using Kind = PositionSearch::Target::Kind;
    const auto &info = s.last_decoded.disc_info;
    double initial = 0;
    std::string title;
    PositionEntry::Format format = PositionEntry::Format::eNumber;
    int digits = 2;
    switch (kind) {
        case Kind::eChapter:
            title = "GO TO CHAPTER";
            if (info && info->chapter()) initial = *info->chapter();
            digits = initial >= 100 ? 3 : 2;
            break;
        case Kind::eTime:
            title = "GO TO TIME";
            format = PositionEntry::Format::eTime;
            if (info && info->discTimeSeconds()) initial = std::floor(*info->discTimeSeconds());
            break;
        case Kind::eFrame:
            title = "GO TO FRAME";
            if (info && info->frameNumber()) initial = *info->frameNumber();
            digits = initial >= 100000 ? 6 : 5; // a side holds 54 000 frames (NTSC), MUSE counts to 131 071
            break;
        default:
            return;
    }
    menu.startEntry(std::make_unique<PositionEntry>(
            title, format, digits, initial,
            [&menu, &s, &r, &log, kind](double value) {
                menu.close(); // the search shows on the picture
                startPositionSearch(s, r, log, PositionSearch::Target{kind, value});
            },
            [&menu] { menu.endEntry(); }));
}

} // namespace

void setContentsPage(Menu &menu, MenuPage *contents, PlayerState &s, ReaderControls &r, Logger &log) {
    std::vector<MenuItem> items;
    const auto &toc = s.disc_toc;
    if (toc) {
        // The programme's frames count from 0 at 30 a second; a time as the
        // disc code display shows it
        auto time_string = [](int frame) {
            const int sec = std::max(0, frame - 1) / 30;
            return std::format("{}:{:02}:{:02}", sec / 3600, sec % 3600 / 60, sec % 60);
        };
        for (int side = 1; side <= 2; side++) {
            const DiscToc::Side &sd = toc->side(side);
            if (!sd.exists())
                continue;
            MenuItem header;
            header.label = std::format("Side {}, chapters {}-{}", side,
                                       sd.first_chapter ? std::to_string(*sd.first_chapter) : "?",
                                       sd.last_chapter ? std::to_string(*sd.last_chapter) : "?");
            header.value = [sd, time_string] { return std::format("{}  frame {}", time_string(*sd.last_frame), *sd.last_frame); };
            items.push_back(std::move(header));
            for (const DiscToc::Chapter &c : toc->chapters()) {
                if (c.side != side)
                    continue;
                const int frame = c.start_frame;
                items.push_back(action(std::format("  Chapter {}", c.number), "",
                                       [&menu, &s, &r, &log, frame] {
                                           menu.close(); // the search shows on the picture
                                           startPositionSearch(s, r, log, PositionSearch::Target::frame(frame));
                                       }));
                items.back().value = [frame, time_string] { return std::format("{}  frame {}", time_string(frame), frame); };
            }
        }
        if (!toc->complete())
            items.push_back(action(std::format("({} of 128 lines read, incomplete)", toc->linesRead()), "", {}));
    } else {
        // The lead-in's last frames carry it: a capture started from
        // standstill begins with them
        items.push_back(action("No table of contents read yet", "", {}));
        items.push_back(action("(it is in the lead-in, before chapter 1)", "", {}));
    }
    menu.setItems(contents, std::move(items));
}

void openGoToChapterEntry(Menu &menu, PlayerState &state, ReaderControls &reader, Logger &log) {
    startGoToEntry(menu, state, reader, log, PositionSearch::Target::Kind::eChapter);
}

void openGoToEntry(Menu &menu, PlayerState &state, ReaderControls &reader, Logger &log) {
    startGoToEntry(menu, state, reader, log, discIsCav(state) ? PositionSearch::Target::Kind::eFrame
                                                              : PositionSearch::Target::Kind::eTime);
}

MenuPage *buildPlayerMenu(Menu &menu, const PlayerMenuBindings &b, MenuPage *open_page) {
    PlayerState &s = b.state;
    ReaderControls &r = b.reader;
    Logger &log = b.log;
    const bool muse = b.is_muse, sd = !b.is_muse;

    MenuPage *root = menu.addPage("MUSELD");
    MenuPage *picture = menu.addPage("PICTURE");
    MenuPage *audio = menu.addPage("AUDIO");
    MenuPage *subtitles = menu.addPage("SUBTITLES");
    MenuPage *playback = menu.addPage("PLAYBACK");
    MenuPage *info = menu.addPage("INFORMATION");
    MenuPage *contents = menu.addPage("CONTENTS");
    if (b.contents_page)
        *b.contents_page = contents;

    menu.addPageItem(root, "Picture", picture);
    menu.addPageItem(root, "Audio", audio);
    menu.addPageItem(root, "Subtitles", subtitles);
    menu.addPageItem(root, "Playback", playback);
    menu.addPageItem(root, "Information", info);
    // The table of contents of a MUSE disc, which its lead-in gives
    menu.addPageItem(root, "Contents", contents);
    root->items.back().enabled = [b] { return b.is_muse; };
    setContentsPage(menu, contents, s, r, log);
    if (open_page != nullptr)
        menu.addPageItem(root, "Open...", open_page);
    // Where the player returns to the browser (tvOS, a PC with --browse) this
    // ends the playback; started with a file on the command line it quits museld
    root->items.push_back(action(b.returns_to_browser ? "Stop" : "Quit museld", b.is_tvos ? "" : "Q",
                                 [b] { if (b.quit_request) *b.quit_request = true; }));

    // Picture
    picture->items.push_back(setting("Aspect", "F", [&s] { return std::string(aspectModeName(s.aspect_mode)); },
                                     [&s](int d) { cycleAspect(s, d); }));
    picture->items.push_back(setting("Overscan", "O", [&s] { return overscanValueName(s); },
                                     [&s](int d) { cycleOverscan(s, d); }));
    picture->items.push_back(setting("Zoom", "Z", [&s] { return std::format("{}x", s.zoom_factor); },
                                     [&s](int d) { cycleZoom(s, d); }));
    picture->items.push_back(setting("Field interpolation", "1 2 3", [&s] {
                                         switch (s.field_interpolation_mode) {
                                             case Decoder::FieldInterpolationMode::eNormal: return "BY MOTION";
                                             case Decoder::FieldInterpolationMode::eForceIntraField: return "INTRA-FIELD";
                                             case Decoder::FieldInterpolationMode::eForceInterFrame: return "INTER-FRAME";
                                         }
                                         return "";
                                     },
                                     [&s, &log](int d) { cycleFieldInterpolation(s, log, d); }));
    picture->items.push_back(setting("3D comb", "4", [&s] { return onOff(s.use_3d_comb); },
                                     [&s, &log](int) { toggle3dComb(s, log); }, [sd] { return sd; }));
    picture->items.push_back(setting("Film mode", "5", [&s] { return s.film_mode ? "AUTO" : "OFF"; },
                                     [&s, &log](int) { toggleFilmMode(s, log); }, [sd] { return sd; }));
    picture->items.push_back(setting("Noise reduction", "6", [&s] { return std::string(temporalNrName(s.temporal_nr)); },
                                     [&s, &log](int d) { cycleTemporalNr(s, log, d); }, [sd] { return sd; }));
    picture->items.push_back(setting("Black level", "J", [&s] {
                                         return s.black_level_mode == Decoder::BlackLevelMode::eAuto ? "AUTO"
                                              : s.black_level_mode == Decoder::BlackLevelMode::eM ? "7.5 IRE (NTSC-M)" : "0 IRE (NTSC-J)";
                                     },
                                     [&s](int d) { cycleBlackLevel(s, d); }, [sd] { return sd; }));
    picture->items.push_back(setting("Tint", "K L", [&s] { return tintName(s.tint_degrees); },
                                     [&s](int d) { adjustTint(s, d); }, [sd] { return sd; }));
    picture->items.push_back(setting("Dropouts", "D", [b] {
                                         return b.dropout_mode == DropoutMode::eNormal ? "CONCEALED"
                                              : b.dropout_mode == DropoutMode::eDisabled ? "SHOWN" : "HIGHLIGHTED";
                                     },
                                     [b](int d) { cycleDropoutMode(b.state, b.dropout_mode, d); }));
    picture->items.push_back(setting("Equaliser", "7", [&r] { return r.eqMode ? r.eqMode() : std::string(); },
                                     [&s, &r, &log](int) { cycleEqMode(s, r, log); }, [&r] { return (bool)r.cycleEqMode; }));
    picture->items.push_back(action("Reset equaliser", "8", [&s, &r, &log] { resetEq(s, r, log); },
                                    [&r] { return (bool)r.resetEqTaps; }));
    picture->items.push_back(setting("Full screen", "TAB", [b] { return onOff(b.full_screen); },
                                     [b](int) { toggleFullScreen(b.window, b.full_screen, b.log); },
                                     [b] { return !b.is_tvos; }));

    // Audio
    audio->items.push_back(setting("Track", "A", [b] { return audioTrackName(b.reader, b.audio_track); },
                                   [b](int d) { cycleAudioTrack(b.state, b.reader, b.audio_track, d); }));
    // Hidden while multichannel audio plays (5.1 AC3/DTS, 4-channel MUSE): the
    // choice applies to two-channel audio only
    audio->items.push_back(setting("Channels", "B", [&s] {
                                       return s.audio_channel_mode == AudioChannelMode::eStereo ? "STEREO"
                                            : s.audio_channel_mode == AudioChannelMode::eLeft ? "LEFT" : "RIGHT";
                                   },
                                   [&s](int d) { cycleAudioChannels(s, d); },
                                   [&s] { return audioChannelChoiceHeard(s); }));
    audio->items.push_back(setting("CX expansion", "X", [b] {
                                       const char *name = b.state.analog_cx_mode == Decoder::CxMode::eAuto ? "AUTO"
                                                        : b.state.analog_cx_mode == Decoder::CxMode::eOff ? "OFF" : "ON";
                                       return b.audio_track == AudioTrack::eDefault ? std::string(name) : std::format("{} (NOT HEARD)", name);
                                   },
                                   [b](int d) { cycleCx(b.state, b.reader, b.audio_track, d); },
                                   [&r] { return r.has_analog_audio; }));
    audio->items.push_back(setting("EFM filter", "E", [&r] {
                                       const int size = r.efmFilterSize ? r.efmFilterSize() : 0;
                                       return size == 0 ? std::string("OFF") : std::format("{} TAPS", size);
                                   },
                                   [&s, &r, &log](int d) { cycleEfmFilterSize(s, r, log, d); },
                                   [&r] { return (bool)r.efmFilterSize && (bool)r.setEfmFilterSize; }));

    // Subtitles
    subtitles->items.push_back(setting("Subtitles", "[", [&s] { return subtitleSlotName(s, s.subtitle_primary); },
                                       [&s](int d) { cycleSubtitleSlot(s, s.subtitle_primary, "SUBTITLES", d); },
                                       [&s] { return !s.subtitle_track_names.empty(); }));
    subtitles->items.push_back(setting("Second subtitles", "]", [&s] { return subtitleSlotName(s, s.subtitle_secondary); },
                                       [&s](int d) { cycleSubtitleSlot(s, s.subtitle_secondary, "SUBTITLES 2", d); },
                                       [&s] { return !s.subtitle_track_names.empty(); }));
    subtitles->items.push_back(action("No subtitle tracks", "", [] {}, [&s] { return s.subtitle_track_names.empty(); }));
    // The digital sound track's graphics (LD-G subtitles, karaoke lyrics):
    // a toggle per CD+G channel the disc has used, as they appear
    for (int c = 0; c < 16; c++)
        subtitles->items.push_back(setting(std::format("LD-G channel {}", c), "",
                                           [&s, c] { return onOff(s.ldg_channels & (1 << c)); },
                                           [&s, c](int) {
                                               s.ldg_channels ^= (uint16_t)(1 << c);
                                               s.ldg_probe_done = false; // look for graphics again
                                               s.ldg_probe_seconds = 0;
                                           },
                                           [&s, c] { return (s.ldg_channels_seen & (1 << c)) != 0; }));

    // Playback
    playback->items.push_back(setting("Playing", "SPACE", [&s] { return s.paused ? "PAUSED" : "PLAYING"; },
                                      [&s](int) { togglePause(s); }));
    playback->items.push_back(action("Step one field", "N", [&s] { stepOneField(s); }));
    // The position, as a player's display shows it: the time (CLV) or frame
    // (CAV) and the chapter, each a line whose value is where playback is,
    // Left and Right the seek and chapter skips the keys do, and select the
    // number entry
    MenuItem position = setting("Time", "LEFT RIGHT", [&s] {
                                    const auto &info = s.last_decoded.disc_info;
                                    if (discIsCav(s))
                                        return info && info->frameNumber() ? std::format("{}", *info->frameNumber()) : std::string();
                                    return info && info->discTimeSeconds()
                                           ? PositionSearch::describe(PositionSearch::Target::Kind::eTime, std::floor(*info->discTimeSeconds()))
                                           : std::string();
                                },
                                [&s, &r](int d) { seekOrPan(s, r, 10 * d); });
    position.activate = [&menu, &s, &r, &log] { openGoToEntry(menu, s, r, log); };
    playback->items.push_back(std::move(position));
    MenuItem frame_label = playback->items.back(); // the same line named Frame on a CAV disc
    playback->items.back().enabled = [&s] { return !discIsCav(s); };
    frame_label.label = "Frame";
    frame_label.enabled = [&s] { return discIsCav(s); };
    playback->items.push_back(std::move(frame_label));
    MenuItem chapter = setting("Chapter", "DOWN UP", [&s] {
                                   const auto &info = s.last_decoded.disc_info;
                                   return info && info->chapter() ? std::format("{}", *info->chapter()) : std::string();
                               },
                               [&s, &r, &log](int d) { chapterOrPan(s, r, log, d > 0); });
    chapter.activate = [&menu, &s, &r, &log] { openGoToChapterEntry(menu, s, r, log); };
    playback->items.push_back(std::move(chapter));
    playback->items.push_back(setting("Repeat", "R", [&s] { return onOff(s.repeat); },
                                      [&s](int) { toggleRepeat(s); }, [&r] { return !r.input_is_live; }));
    playback->items.push_back(setting("Picture stops", "P", [&s] { return onOff(s.honor_picture_stops); },
                                      [&s](int) { togglePictureStops(s); }));

    // Information
    info->items.push_back(setting("Disc code", "V", [&s] { return onOff(s.show_disc_code); },
                                  [&s](int) { toggleDiscCode(s); }));
    info->items.push_back(setting("Pointer readout", "C", [&s] { return onOff(s.enable_cursor); },
                                  [&s](int) { toggleCursor(s); }, [b] { return !b.is_tvos; }));
    // Not on tvOS: the export writes a PNG into the working directory, which is
    // read-only there (a tester tried it, 2026-11-28)
    info->items.push_back(action("Export frame", "S", [&s] { exportFrame(s); }, [b] { return !b.is_tvos; }));
    menu.setRoot(root);
    return root;
}
