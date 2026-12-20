// Windows front end: menu bar, file pickers and ecliptic.ini settings. No-ops on other systems.
#pragma once
#include <string>

struct SDL_Window;

// Fills the options the command line left out (card, ROM, scale) from ecliptic.ini.
void winui_load_settings(bool card_given, bool rom_given, bool scale_given);
// Asks for an application to run (when Ecliptic starts without one); "" if cancelled.
std::string winui_pick_game();
// Adds the menu bar to the emulator window.
void winui_attach(SDL_Window* win);
// Runs the menu command chosen since the last call, if any (called from the event pump).
void winui_pump();
