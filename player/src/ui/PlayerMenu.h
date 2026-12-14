// Copyright 2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#ifndef MUSELD_PLAYERMENU_H
#define MUSELD_PLAYERMENU_H

#include "Menu.h"
#include "AudioDefs.h"
#include "DropoutMode.h"

struct PlayerState;
struct ReaderControls;
class Logger;
struct SDL_Window;

// What the player's menu offers: the settings the keys set, as pages, bound
// to the player's state through PlayerActions so that a key and a menu item
// do the same thing.  The items follow the input: an item whose setting has
// no effect on the disc being played (the 3D comb on MUSE, the equaliser on
// NTSC) is not shown.
struct PlayerMenuBindings {
    PlayerState &state;
    ReaderControls &reader;
    DropoutMode &dropout_mode;
    AudioTrack &audio_track;
    bool &full_screen;
    SDL_Window *window;
    Logger &log;
    bool is_muse;       // the input is a MUSE disc (else NTSC or PAL)
    bool is_tvos;       // no full screen toggle
    bool returns_to_browser; // ending playback shows the file browser (tvOS, --browse): the item says Stop
    bool *quit_request; // set by the menu's Quit item
    // Filled by buildPlayerMenu with the Contents page, which lists the MUSE
    // disc's table of contents once one has been read (setContentsPage)
    MenuPage **contents_page = nullptr;
};

// open_page: the browser's page, linked before Quit; null for none
MenuPage *buildPlayerMenu(Menu &menu, const PlayerMenuBindings &b, MenuPage *open_page = nullptr);

// The go-to entries (the Playback page's items, the G key): a chapter
// number, or the position in the disc's own coordinate -- a time on a CLV
// disc, a frame number on a CAV disc -- prefilled with where playback is.
// Accepting starts a position search and closes the menu; the entry opened
// over the picture closes it again when cancelled too.
void openGoToChapterEntry(Menu &menu, PlayerState &state, ReaderControls &reader, Logger &log);
void openGoToEntry(Menu &menu, PlayerState &state, ReaderControls &reader, Logger &log);
// Fills the Contents page from state.disc_toc: a line per side and one per
// chapter with its start time and frame, select on a chapter searching for
// that frame.  Called when the table of contents arrives or improves.
void setContentsPage(Menu &menu, MenuPage *contents, PlayerState &state, ReaderControls &reader, Logger &log);

#endif //MUSELD_PLAYERMENU_H
