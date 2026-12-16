// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSECPP_INPUTCONTROLLER_H
#define MUSECPP_INPUTCONTROLLER_H

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>

#include "AudioDefs.h"
#include "PositionSearch.h"
#include "DropoutMode.h"
#include "InputProbe.h"

struct SDL_Window;
struct PlayerState;
class Logger;

struct ReaderControls {
    std::function<bool(double)> seek; // false: the input refused, nothing moved
    // Absolute positioning for the chapter search: returns the reader's new
    // seek generation, or nullopt when the input cannot be positioned
    std::function<std::optional<uint32_t>(int64_t)> seekToInputSample;
    double samples_per_second = 0;   // the input's sample rate
    // Its length in samples, -1 when unknown; a function because some
    // containers only give it up after a look at the file's tail
    std::function<int64_t()> input_sample_count;
    std::function<void(AudioTrack)> setAudioTrack;
    // OSD label for the disc's default audio: the MUSE audio on MUSE discs,
    // the analog FM audio on NTSC discs
    std::string default_audio_label;
    // OSD label for the AC3-RF track; annotated in builds that cannot decode it
    std::string ac3_audio_label;
    // True when the default audio is the NTSC analog track, so the CX toggle
    // has an audible effect (unless another track is selected)
    bool has_analog_audio = false;
    // True when the disc format can carry an AC3-RF track (NTSC), which adds
    // it to the A key's cycle
    bool has_ac3_audio = false;
    // True for a pipe, fifo or udp:// stream (FrameReader::inputIsLive)
    bool input_is_live = false;
    // Live input whose type was detected: whether the reader has a signal,
    // and the other type the content watch found (the player then ends to
    // be restarted for that type).  Empty when the type is not watched.
    // The chapter search's probes near the end of the input: keeps the
    // reader waiting there for a seek instead of finishing, and tells when
    // it waits (FrameReader::holdAtInputEnd).  Empty: the reader cannot.
    std::function<void(bool)> holdAtInputEnd;
    std::function<bool()> atInputEnd;
    std::function<bool()> signalPresent;
    std::function<std::optional<InputProbeResult::Type>()> otherTypeDetected;
    // Adaptive equalizer controls (MUSE only).  cycleEqMode returns a short label
    // for the new mode ("OFF"/"ADAPT"/"FROZEN") for OSD display.  Empty when the
    // decoder doesn't support adaptive equalization (NTSC).
    std::function<std::string()> cycleEqMode;
    std::function<std::string()> eqMode; // the current mode's label, for the menu
    std::function<void()> resetEqTaps;
    // EFM timing recovery adaptive filter size (RF input only): the current
    // number of taps and a setter, empty when the reader has no EFM demodulator.
    std::function<int()> efmFilterSize;
    std::function<void(int)> setEfmFilterSize;
    // Seconds the analog track has had no carrier (RF input with an analog
    // track only): the automatic fallback to the EFM track reads it
    std::function<double()> analogSilentSeconds;
    // The tracks demodulated besides the one played (a --write file's
    // streams, the EFM track for its graphics); empty for a reader without
    // the choice.  After the fields the player initialises positionally
    std::function<void(const std::vector<AudioTrack> &)> setExtraAudioTracks;
    // The disc's frame rate, what its frame numbers count (the position search)
    double frames_per_second = 0;
};

// Begins a position search from the displayed frame: the next or previous
// chapter, a given chapter, a time or a frame.  Sets the OSD text and
// returns false when no search can start here (the frame has no such code,
// an input that cannot seek).
bool startPositionSearch(PlayerState &state, const ReaderControls &reader, Logger &log,
                         const PositionSearch::Target &target);
// What the displayed frame's disc code says, as the search reads it
PositionSearch::Reading positionReading(const PlayerState &state);

class InputController {
public:
    // ignore_keys: poll only pumps the window events (--no-keys)
    explicit InputController(Logger &log, bool ignore_keys = false) : m_log(log), m_ignore_keys(ignore_keys) {}
    // The menu the keys drive while it is open (and open with M, or the Menu
    // button on tvOS); none without one
    void setMenu(class Menu *menu) { m_menu = menu; }
    // The menu is the whole screen (the browser before any input): M neither
    // opens nor closes it, and Back on its root page quits
    // Drops the key and button presses queued so far (those made while an
    // input was opening are not meant for the player that then starts)
    void discardPending();
    void setMenuIsScreen(bool is_screen) { m_menu_is_screen = is_screen; }

    // Pumps the window system's events and acts on the keys pressed.  Must
    // run on the main thread.  Returns false if the user requested quit (a
    // key, or the window being closed).
    bool poll(SDL_Window *window,
              PlayerState &state,
              ReaderControls &reader,
              DropoutMode &dropout_mode,
              AudioTrack &audio_track,
              bool &full_screen);

private:
    // Whether the key (an SDL_Scancode: the physical key, whatever the
    // layout) was pressed since the last poll; key repeat does not count
    bool checkKey(int scancode) const;
    // The key a gamepad button (an SDL_GamepadButton) stands for, or 0
    static int gamepadButtonScancode(int button);

    Logger &m_log;

    class Menu *m_menu = nullptr;
    bool m_text_input_on = false; // SDL text input started for the menu's entry
    bool m_menu_is_screen = false;
    const bool m_ignore_keys;
    std::set<int> m_pressed; // scancodes pressed since the last poll
};

#endif //MUSECPP_INPUTCONTROLLER_H
