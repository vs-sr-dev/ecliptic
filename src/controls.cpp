// Control bindings: defaults, ecliptic.ini, and the keyBit mask from the keyboard and the pad.
// The defaults follow KillBill158's desktop port: two keys per control, WASD as the second
// set of directions, and the gamepad buttons by position.
#include "controls.h"
#include <SDL2/SDL.h>
#include <cstring>

namespace controls {

const Action actions[ACTIONS] = {
    {"up", "Stick up", 0x00010000},          {"down", "Stick down", 0x00020000},
    {"left", "Stick left", 0x00040000},      {"right", "Stick right", 0x00080000},
    {"select", "Stick press", 0x00100000},   {"A", "Action A (top)", 0x10000000},
    {"B", "Action B (right)", 0x20000000},   {"C", "Action C (bottom)", 0x40000000},
    {"D", "Action D (left)", 0x80000000},    {"L", "Left trigger", 0x04000000},
    {"R", "Right trigger", 0x08000000},      {"F", "Function", 0x00008000},
    {"home", "Home", 0x00800000},
};

Bindings current;
static bool loaded = false;

void defaults(Bindings& b) {
    static const Binding d[ACTIONS] = {
        {{SDL_SCANCODE_UP, SDL_SCANCODE_W}, {SDL_CONTROLLER_BUTTON_DPAD_UP, PAD_NONE}},
        {{SDL_SCANCODE_DOWN, SDL_SCANCODE_S}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, PAD_NONE}},
        {{SDL_SCANCODE_LEFT, SDL_SCANCODE_A}, {SDL_CONTROLLER_BUTTON_DPAD_LEFT, PAD_NONE}},
        {{SDL_SCANCODE_RIGHT, SDL_SCANCODE_D}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, PAD_NONE}},
        {{SDL_SCANCODE_RETURN, 0}, {SDL_CONTROLLER_BUTTON_LEFTSTICK, PAD_NONE}},
        {{SDL_SCANCODE_I, 0}, {SDL_CONTROLLER_BUTTON_Y, PAD_NONE}},
        {{SDL_SCANCODE_L, SDL_SCANCODE_X}, {SDL_CONTROLLER_BUTTON_B, PAD_NONE}},
        {{SDL_SCANCODE_K, SDL_SCANCODE_Z}, {SDL_CONTROLLER_BUTTON_A, PAD_NONE}},
        {{SDL_SCANCODE_J, 0}, {SDL_CONTROLLER_BUTTON_X, PAD_NONE}},
        {{SDL_SCANCODE_Q, 0}, {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, PAD_LEFT_TRIGGER}},
        {{SDL_SCANCODE_E, 0}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, PAD_RIGHT_TRIGGER}},
        {{SDL_SCANCODE_TAB, 0}, {SDL_CONTROLLER_BUTTON_START, PAD_NONE}},
        {{SDL_SCANCODE_ESCAPE, 0}, {SDL_CONTROLLER_BUTTON_BACK, PAD_NONE}},
    };
    memcpy(b, d, sizeof d);
}

static void ensure_loaded() {
    if (!loaded) {
        defaults(current);
        loaded = true;
    }
}

// ---- names --------------------------------------------------------------------------------

std::string key_name(int sc) {
    if (sc <= 0 || sc >= SDL_NUM_SCANCODES) return "";
    const char* n = SDL_GetScancodeName((SDL_Scancode)sc);
    return n && *n ? n : "#" + std::to_string(sc);
}
static int key_from_name(const std::string& n) {
    if (n.empty()) return 0;
    if (n[0] == '#') return atoi(n.c_str() + 1);
    return SDL_GetScancodeFromName(n.c_str());   // 0 if unknown
}

// ecliptic.ini uses SDL's own names ("dpup", "leftshoulder", "lefttrigger").
static std::string pad_ini_name(int src) {
    if (src == PAD_LEFT_TRIGGER) return "lefttrigger";
    if (src == PAD_RIGHT_TRIGGER) return "righttrigger";
    if (src < 0) return "";
    const char* n = SDL_GameControllerGetStringForButton((SDL_GameControllerButton)src);
    return n ? n : "";
}
static int pad_from_ini_name(const std::string& n, bool* ok) {
    *ok = true;
    if (n.empty()) return PAD_NONE;
    if (n == "lefttrigger") return PAD_LEFT_TRIGGER;
    if (n == "righttrigger") return PAD_RIGHT_TRIGGER;
    int b = SDL_GameControllerGetButtonFromString(n.c_str());
    *ok = b != SDL_CONTROLLER_BUTTON_INVALID;
    return *ok ? b : PAD_NONE;
}

bool is_playstation(SDL_GameController* pad) {
    if (!pad) return false;
    SDL_GameControllerType t = SDL_GameControllerGetType(pad);
    return t == SDL_CONTROLLER_TYPE_PS3 || t == SDL_CONTROLLER_TYPE_PS4 || t == SDL_CONTROLLER_TYPE_PS5;
}

// Xbox names, as SDL's GameController uses them (A is the bottom face button on every pad),
// or the PlayStation ones.
std::string pad_name(int src, bool ps) {
    if (ps) {
        switch (src) {
            case PAD_LEFT_TRIGGER: return "L2";
            case PAD_RIGHT_TRIGGER: return "R2";
            case SDL_CONTROLLER_BUTTON_A: return "Cross (bottom)";
            case SDL_CONTROLLER_BUTTON_B: return "Circle (right)";
            case SDL_CONTROLLER_BUTTON_X: return "Square (left)";
            case SDL_CONTROLLER_BUTTON_Y: return "Triangle (top)";
            case SDL_CONTROLLER_BUTTON_BACK: return "Share";
            case SDL_CONTROLLER_BUTTON_GUIDE: return "PS";
            case SDL_CONTROLLER_BUTTON_START: return "Options";
            case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "L3";
            case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "R3";
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "L1";
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "R1";
            case SDL_CONTROLLER_BUTTON_MISC1: return "Mute";
            default: break;
        }
    }
    switch (src) {
        case PAD_NONE: return "";
        case PAD_LEFT_TRIGGER: return "LT";
        case PAD_RIGHT_TRIGGER: return "RT";
        case SDL_CONTROLLER_BUTTON_A: return "A (bottom)";
        case SDL_CONTROLLER_BUTTON_B: return "B (right)";
        case SDL_CONTROLLER_BUTTON_X: return "X (left)";
        case SDL_CONTROLLER_BUTTON_Y: return "Y (top)";
        case SDL_CONTROLLER_BUTTON_BACK: return "Back";
        case SDL_CONTROLLER_BUTTON_GUIDE: return "Guide";
        case SDL_CONTROLLER_BUTTON_START: return "Start";
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "Left stick press";
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "Right stick press";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "LB";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB";
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-pad up";
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-pad down";
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-pad left";
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-pad right";
        case SDL_CONTROLLER_BUTTON_MISC1: return "Share";
        case SDL_CONTROLLER_BUTTON_PADDLE1: return "Paddle 1";
        case SDL_CONTROLLER_BUTTON_PADDLE2: return "Paddle 2";
        case SDL_CONTROLLER_BUTTON_PADDLE3: return "Paddle 3";
        case SDL_CONTROLLER_BUTTON_PADDLE4: return "Paddle 4";
        case SDL_CONTROLLER_BUTTON_TOUCHPAD: return "Touchpad";
        default: return pad_ini_name(src);
    }
}

// ---- ecliptic.ini -------------------------------------------------------------------------

static std::string ini_key(const char* kind, int a, int slot) {
    return std::string(kind) + "." + actions[a].id + (slot ? ".alt" : "");
}

void load(const std::map<std::string, std::string>& ini) {
    defaults(current);
    loaded = true;
    for (int a = 0; a < ACTIONS; a++)
        for (int s = 0; s < SLOTS; s++) {
            auto k = ini.find(ini_key("key", a, s));
            if (k != ini.end()) {
                int sc = key_from_name(k->second);
                if (sc || k->second.empty()) current[a].key[s] = sc;
                else SDL_Log("ecliptic.ini: unknown key \"%s\" for %s", k->second.c_str(), k->first.c_str());
            }
            auto p = ini.find(ini_key("pad", a, s));
            if (p != ini.end()) {
                bool ok;
                int src = pad_from_ini_name(p->second, &ok);
                if (ok) current[a].pad[s] = src;
                else SDL_Log("ecliptic.ini: unknown gamepad button \"%s\" for %s", p->second.c_str(), p->first.c_str());
            }
        }
}

void save(const Bindings& b, std::map<std::string, std::string>& ini) {
    Bindings d;
    defaults(d);
    for (int a = 0; a < ACTIONS; a++)
        for (int s = 0; s < SLOTS; s++) {
            std::string kk = ini_key("key", a, s), pk = ini_key("pad", a, s);
            if (b[a].key[s] == d[a].key[s]) ini.erase(kk);
            else ini[kk] = key_name(b[a].key[s]);
            if (b[a].pad[s] == d[a].pad[s]) ini.erase(pk);
            else ini[pk] = pad_ini_name(b[a].pad[s]);
        }
}

// ---- input --------------------------------------------------------------------------------

uint32_t action_bit(const std::string& id) {
    for (auto& a : actions)
        if (id == a.id) return a.bit;
    return 0;
}

uint32_t from_keyboard(const uint8_t* state, int count) {
    ensure_loaded();
    uint32_t k = 0;
    for (int a = 0; a < ACTIONS; a++)
        for (int s = 0; s < SLOTS; s++) {
            int sc = current[a].key[s];
            if (sc > 0 && sc < count && state[sc]) k |= actions[a].bit;
        }
    return k;
}

bool pad_pressed(SDL_GameController* pad, int src) {
    if (!pad || src == PAD_NONE) return false;
    if (src == PAD_LEFT_TRIGGER || src == PAD_RIGHT_TRIGGER) {
        auto axis = src == PAD_LEFT_TRIGGER ? SDL_CONTROLLER_AXIS_TRIGGERLEFT : SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
        return SDL_GameControllerGetAxis(pad, axis) > 7700;
    }
    return SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)src) != 0;
}

uint32_t from_pad(SDL_GameController* pad) {
    ensure_loaded();
    if (!pad) return 0;
    uint32_t k = 0;
    for (int a = 0; a < ACTIONS; a++)
        for (int s = 0; s < SLOTS; s++)
            if (pad_pressed(pad, current[a].pad[s])) k |= actions[a].bit;
    // On PlayStation pads the PS button is Home too, as in 0.2, while Home keeps its default
    // gamepad binding. (On Xbox pads Guide opens the Windows Game Bar, so it is left alone.)
    bool ps = is_playstation(pad);
    const Binding& home = current[ACTIONS - 1];
    if (ps && home.pad[0] == SDL_CONTROLLER_BUTTON_BACK && home.pad[1] == PAD_NONE &&
        SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_GUIDE))
        k |= actions[ACTIONS - 1].bit;
    return k;
}

}  // namespace controls
