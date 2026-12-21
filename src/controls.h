// Control bindings: which keys and gamepad buttons press each Zodiac control.
// Every control has two keyboard slots and two gamepad slots; ecliptic.ini keeps the ones that
// differ from the defaults.
#pragma once
#include <cstdint>
#include <map>
#include <string>

struct _SDL_GameController;

namespace controls {

constexpr int ACTIONS = 13, SLOTS = 2;
constexpr int PAD_NONE = -1, PAD_LEFT_TRIGGER = 100, PAD_RIGHT_TRIGGER = 101;

struct Action {
    const char* id;      // name in ecliptic.ini and --keys
    const char* label;   // name in the dialogs
    uint32_t bit;        // keyBit mask
};
extern const Action actions[ACTIONS];

struct Binding {
    int key[SLOTS];      // SDL_Scancode, 0 = none
    int pad[SLOTS];      // SDL_GameControllerButton, PAD_LEFT/RIGHT_TRIGGER, or PAD_NONE
};
using Bindings = Binding[ACTIONS];
extern Bindings current;

void defaults(Bindings& b);
// Reads "key.<id>", "key.<id>.alt", "pad.<id>", "pad.<id>.alt" (an empty value = no binding).
void load(const std::map<std::string, std::string>& ini);
// Writes the slots that differ from the defaults and removes the others.
void save(const Bindings& b, std::map<std::string, std::string>& ini);

std::string key_name(int scancode);   // "" for none
std::string pad_name(int source, bool playstation = false);   // for the dialogs: "D-pad up", "LB", ...
bool is_playstation(_SDL_GameController* pad);

uint32_t action_bit(const std::string& id);
// The keyBit mask from SDL's keyboard state.
uint32_t from_keyboard(const uint8_t* state, int count);
// The keyBit mask from the pad's buttons and triggers (not the stick).
uint32_t from_pad(_SDL_GameController* pad);
// True if the pad source is pressed now (triggers: past a third of their travel).
bool pad_pressed(_SDL_GameController* pad, int source);

}  // namespace controls
