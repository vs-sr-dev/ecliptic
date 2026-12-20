// SDL2 host layer.
#include "host.h"
#include "palmos.h"
#include "audio.h"
#include "winui.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <vector>

namespace fs = std::filesystem;

HostInput g_input;
void midi_pump();
static SDL_Window* win = nullptr;
static SDL_Renderer* ren = nullptr;
static SDL_Texture* tex = nullptr;
static SDL_GameController* g_pad = nullptr;   // first connected gamepad, see pad_read()
static uint32_t screen_addr = layout::VRAM_BASE;
static uint32_t last_present = 0;
static bool portrait = false;
static int scr_w() { return portrait ? SCREEN_H : SCREEN_W; }
static int scr_h() { return portrait ? SCREEN_W : SCREEN_H; }

void host_set_scale(int s) {
    g.opt.scale = s;
    if (win) SDL_SetWindowSize(win, scr_w() * s, scr_h() * s);
}

void host_set_portrait(bool p) {
    if (p == portrait) return;
    portrait = p;
    if (!ren) return;
    if (tex) SDL_DestroyTexture(tex);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, scr_w(), scr_h());
    SDL_RenderSetLogicalSize(ren, scr_w(), scr_h());
    SDL_SetWindowSize(win, scr_w() * g.opt.scale, scr_h() * g.opt.scale);
}

uint32_t host_screen_addr() { return screen_addr; }
void host_set_screen_addr(uint32_t a) { screen_addr = a; }

void host_load_ram_dir(const std::string& dir) {
    if (!fs::exists(dir)) return;
    for (auto& e : fs::directory_iterator(dir)) {
        auto ext = e.path().extension().string();
        if (ext != ".pdb" && ext != ".prc" && ext != ".PDB" && ext != ".PRC") continue;
        Db* d = dm::load_file(e.path().string(), true);
        if (d) LOG("loaded saved database '%s' from %s", d->name.c_str(), e.path().string().c_str());
    }
}

void host_init() {
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    if (SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS | (g.opt.headless ? 0 : SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) != 0) {
        LOG("SDL_Init: %s", SDL_GetError());
        return;
    }
    if (g.opt.headless) return;
    win = SDL_CreateWindow("Ecliptic", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SCREEN_W * g.opt.scale,
                           SCREEN_H * g.opt.scale, SDL_WINDOW_RESIZABLE);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, SCREEN_W, SCREEN_H);
    winui_attach(win);
}

void host_shutdown() {
    if (!g.opt.screenshot.empty()) host_save_screenshot(g.opt.screenshot);
    if (g_pad) SDL_GameControllerClose(g_pad);
    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
}

void host_fatal_error(const std::string& message) {
    if (g.opt.headless) return;
    std::string text = "The application stopped with this error:\n\n" + message;
    std::string missing = vfs_last_missing_file();
    if (!missing.empty())
        text += "\n\nThe last file it could not find:\n" + missing +
                "\n\nCheck that the game's data folder is inside PALM\\Programs in the card folder "
                "given with --card.";
    if (win) SDL_HideWindow(win);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Ecliptic", text.c_str(), nullptr);
}

void host_save_screenshot(const std::string& path) {
    uint8_t* p = host_ptr(screen_addr, SCREEN_W * SCREEN_H * 2);
    if (!p) return;
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(p, scr_w(), scr_h(), 16, scr_w() * 2, SDL_PIXELFORMAT_RGB565);
    if (SDL_SaveBMP(s, path.c_str()) == 0) LOG("screenshot saved to %s", path.c_str());
    SDL_FreeSurface(s);
}

static void check_exit() {
    if (g.opt.exit_after_ms >= 0 && now_ms() >= (uint32_t)g.opt.exit_after_ms) request_stop("exit-after reached");
}

// Keyboard -> Zodiac controls
//   arrows = analog stick + 5-way, Enter = stick press (select)
//   I/L/K/J = action A (up) / B (right) / C (down) / D (left); also Z = C, X = B
//   Q / E = left / right trigger, Tab = Function, Esc = Home
static uint32_t key_bit(SDL_Scancode sc) {
    switch (sc) {
        case SDL_SCANCODE_UP: return 0x00010000;
        case SDL_SCANCODE_DOWN: return 0x00020000;
        case SDL_SCANCODE_LEFT: return 0x00040000;
        case SDL_SCANCODE_RIGHT: return 0x00080000;
        case SDL_SCANCODE_RETURN: return 0x00100000;
        case SDL_SCANCODE_TAB: return 0x00008000;
        case SDL_SCANCODE_ESCAPE: return 0x00800000;
        case SDL_SCANCODE_Q: return 0x04000000;
        case SDL_SCANCODE_E: return 0x08000000;
        case SDL_SCANCODE_I: return 0x10000000;
        case SDL_SCANCODE_L: case SDL_SCANCODE_X: return 0x20000000;
        case SDL_SCANCODE_K: case SDL_SCANCODE_Z: return 0x40000000;
        case SDL_SCANCODE_J: return 0x80000000;
        default: return 0;
    }
}
static uint32_t name_bit(const std::string& n) {
    static const struct { const char* n; uint32_t b; } t[] = {
        {"up", 0x00010000}, {"down", 0x00020000}, {"left", 0x00040000}, {"right", 0x00080000},
        {"select", 0x00100000}, {"F", 0x00008000}, {"home", 0x00800000}, {"L", 0x04000000}, {"R", 0x08000000},
        {"A", 0x10000000}, {"B", 0x20000000}, {"C", 0x40000000}, {"D", 0x80000000}};
    for (auto& e : t) if (n == e.n) return e.b;
    return 0;
}
static uint32_t g_kbd_keys = 0;
static int g_mouse_down = 0;

// Gamepad -> Zodiac controls (SDL GameController names, by button position)
//   left stick = analog stick, d-pad = 5-way, L3 = stick press
//   Y / B / A / X (top / right / bottom / left) = action A / B / C / D
//   LB or LT = left trigger, RB or RT = right trigger, Start = Function, Back = Home
// The button mapping follows KillBill158's desktop port.
//
// Stick: the analog value and the direction bit of an axis always come from the same state,
// as with the keyboard. Terminator 3 reads the directions with KeyCurrentState and the analog
// with TwInputPoll, and kept turning when the two disagreed while the stick sprang back:
// - each axis switches on beyond 12000 and off within 7849 (the XInput dead zone), so the
//   spring's overshoot past the centre does not register as the opposite direction;
// - the pad is sampled at most every 8 ms, so all the reads of one game frame see one state.

static void pad_open_first() {
    for (int i = 0; !g_pad && i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i) && (g_pad = SDL_GameControllerOpen(i)))
            LOG("gamepad: %s", SDL_GameControllerName(g_pad));
}

// --input-log: one line per change, "ms api keys=... joy=x,y" or "ms pad raw=x,y".
static FILE* input_log_file() {
    static FILE* f = nullptr;
    static bool opened = false;
    if (!opened) {
        opened = true;
        if (!g.opt.input_log.empty() && !(f = fopen(g.opt.input_log.c_str(), "w")))
            LOG("--input-log: cannot create %s", g.opt.input_log.c_str());
    }
    return f;
}
void host_log_input(const char* api, uint32_t keys, int joy_x, int joy_y) {
    FILE* f = input_log_file();
    if (!f) return;
    struct Last { uint32_t keys; int x, y; };
    static std::map<std::string, Last> last;
    auto it = last.find(api);
    if (it != last.end() && it->second.keys == keys && it->second.x == joy_x && it->second.y == joy_y) return;
    last[api] = {keys, joy_x, joy_y};
    fprintf(f, "%8u %-16s keys=%08x joy=%d,%d\n", now_ms(), api, keys, joy_x, joy_y);
    fflush(f);
}
static void log_pad_raw(int x, int y) {
    FILE* f = input_log_file();
    static int lx = 1 << 20, ly = 1 << 20;
    if (!f || (std::abs(x - lx) < 1000 && std::abs(y - ly) < 1000)) return;
    lx = x;
    ly = y;
    fprintf(f, "%8u pad raw=%d,%d\n", now_ms(), x, y);
    fflush(f);
}

// Returns v while the axis is active, else 0; *on keeps the axis state between samples.
static int stick_axis(int v, bool* on) {
    int mag = v < 0 ? -v : v;
    *on = *on ? mag > 7849 : mag > 12000;
    return *on ? v : 0;
}

static uint32_t pad_read(int16_t* ax, int16_t* ay) {
    static uint32_t last_ms = 0, last_keys = 0;
    static int16_t last_x = 0, last_y = 0;
    static bool on_x = false, on_y = false;
    *ax = *ay = 0;
    if (!g_pad) return 0;
    uint32_t t = now_ms();
    if (last_ms && t - last_ms < 8) { *ax = last_x; *ay = last_y; return last_keys; }
    last_ms = t;
    auto b = [](SDL_GameControllerButton x) { return SDL_GameControllerGetButton(g_pad, x) != 0; };
    auto axis = [](SDL_GameControllerAxis x) { return std::max(-32767, (int)SDL_GameControllerGetAxis(g_pad, x)); };
    SDL_GameControllerType type = SDL_GameControllerGetType(g_pad);
    bool ps = type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS5;
    int raw_x = axis(SDL_CONTROLLER_AXIS_LEFTX), raw_y = axis(SDL_CONTROLLER_AXIS_LEFTY);
    log_pad_raw(raw_x, raw_y);
    int x = stick_axis(raw_x, &on_x), y = stick_axis(raw_y, &on_y);
    bool up = b(SDL_CONTROLLER_BUTTON_DPAD_UP), down = b(SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    bool left = b(SDL_CONTROLLER_BUTTON_DPAD_LEFT), right = b(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    uint32_t k = 0;
    if (up || y < 0) k |= 0x00010000;
    if (down || y > 0) k |= 0x00020000;
    if (left || x < 0) k |= 0x00040000;
    if (right || x > 0) k |= 0x00080000;
    if (b(SDL_CONTROLLER_BUTTON_LEFTSTICK)) k |= 0x00100000;
    if (b(SDL_CONTROLLER_BUTTON_START)) k |= 0x00008000;
    if (b(SDL_CONTROLLER_BUTTON_BACK) || (ps && b(SDL_CONTROLLER_BUTTON_GUIDE))) k |= 0x00800000;
    if (b(SDL_CONTROLLER_BUTTON_LEFTSHOULDER) || axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 7700) k |= 0x04000000;
    if (b(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) || axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 7700) k |= 0x08000000;
    if (b(SDL_CONTROLLER_BUTTON_Y)) k |= 0x10000000;
    if (b(SDL_CONTROLLER_BUTTON_B)) k |= 0x20000000;
    if (b(SDL_CONTROLLER_BUTTON_A)) k |= 0x40000000;
    if (b(SDL_CONTROLLER_BUTTON_X)) k |= 0x80000000;
    if (!(up || down || left || right)) { *ax = (int16_t)x; *ay = (int16_t)y; }   // d-pad: full deflection
    last_x = *ax;
    last_y = *ay;
    last_keys = k;
    return k;
}

static uint32_t scripted_keys() {
    if (g.opt.keys.empty()) return 0;
    static std::vector<uint32_t> seq;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        size_t p = 0;
        std::string k = g.opt.keys;
        while (p <= k.size()) {
            size_t q = k.find(',', p);
            if (q == std::string::npos) q = k.size();
            std::string tok = k.substr(p, q - p);
            uint32_t bits = 0;
            size_t r = 0;   // "A+B" chords
            while (r <= tok.size()) {
                size_t s2 = tok.find('+', r);
                if (s2 == std::string::npos) s2 = tok.size();
                bits |= name_bit(tok.substr(r, s2 - r));
                r = s2 + 1;
            }
            seq.push_back(bits);
            p = q + 1;
        }
    }
    int t = (int)now_ms() - g.opt.key_start;
    if (t < 0) return 0;
    size_t i = (size_t)(t / g.opt.key_interval);
    if (i >= seq.size()) return 0;
    return (t % g.opt.key_interval) < 150 ? seq[i] : 0;
}

// --pen: the pen is down at (x, y) from START to END ms. Returns false outside every press.
static bool scripted_pen(int16_t* x, int16_t* y) {
    struct Press { uint32_t start, end; int16_t x, y; };
    static std::vector<Press> seq;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        const char* at = g.opt.pen.c_str();
        while (*at) {
            unsigned s, e; int px, py, used = 0;
            if (sscanf(at, "%u:%u:%d:%d%n", &s, &e, &px, &py, &used) != 4 || used < 1) {
                LOG("--pen: cannot parse \"%s\"", at);
                break;
            }
            if (e > s && px >= 0 && py >= 0) seq.push_back({s, e, (int16_t)px, (int16_t)py});
            at += used;
            if (*at != ',') break;
            at++;
        }
    }
    uint32_t t = now_ms();
    for (auto& p : seq)
        if (t >= p.start && t < p.end) { *x = p.x; *y = p.y; return true; }
    return false;
}

bool host_pump() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
            case SDL_QUIT:
                // Close at once for the user; the application gets up to 3 s to quit by itself.
                if (win) SDL_HideWindow(win);
                audio::silence();
                request_stop("window closed");
                break;
            case SDL_KEYDOWN: if (!e.key.repeat) g_kbd_keys |= key_bit(e.key.keysym.scancode); break;
            case SDL_KEYUP: g_kbd_keys &= ~key_bit(e.key.keysym.scancode); break;
            case SDL_MOUSEBUTTONDOWN: if (e.button.button == SDL_BUTTON_LEFT) g_mouse_down = 1; break;
            case SDL_MOUSEBUTTONUP: if (e.button.button == SDL_BUTTON_LEFT) g_mouse_down = 0; break;
            case SDL_CONTROLLERDEVICEADDED: pad_open_first(); break;
            case SDL_CONTROLLERDEVICEREMOVED:
                if (g_pad && !SDL_GameControllerGetAttached(g_pad)) {
                    SDL_GameControllerClose(g_pad);
                    g_pad = nullptr;
                    pad_open_first();
                }
                break;
        }
    }
    if (ren) {
        int mx, my;
        SDL_GetMouseState(&mx, &my);
        float lx, ly;
        SDL_RenderWindowToLogical(ren, mx, my, &lx, &ly);
        g_input.pen_x = (int16_t)lx;
        g_input.pen_y = (int16_t)ly;
    }
    g_input.pen_down = g_mouse_down;
    if (!g.opt.pen.empty()) {
        int16_t sx, sy;
        if (scripted_pen(&sx, &sy)) { g_input.pen_x = sx; g_input.pen_y = sy; g_input.pen_down = true; }
    }
    int16_t pad_x, pad_y;
    g_input.keys = g_kbd_keys | scripted_keys() | pad_read(&pad_x, &pad_y);
    uint32_t k = g_input.keys;
    if (pad_x || pad_y) {   // the analog stick is held: pass its position through
        g_input.joy_x = pad_x;
        g_input.joy_y = pad_y;
    } else {                // keys and d-pad deflect the stick fully
        g_input.joy_x = (k & 0x00040000) ? -0x7fff : (k & 0x00080000) ? 0x7fff : 0;
        g_input.joy_y = (k & 0x00010000) ? -0x7fff : (k & 0x00020000) ? 0x7fff : 0;
    }
    winui_pump();
    check_exit();
    audio::pump();
    midi_pump();
    return !g.quit;
}

// Window title counter: "frames" are presents whose screen differs from the previous one (what
// the player sees move), "presents" are all host refreshes. A game at full speed shows the
// frame rate it runs at on the device; a host that cannot keep up shows both numbers dropping.
static void count_frame(const uint8_t* p) {
    static std::vector<uint8_t> prev;
    static uint32_t window_start = 0, frames = 0, presents = 0;
    size_t n = size_t(SCREEN_W) * SCREEN_H * 2;
    presents++;
    if (p && (prev.size() != n || memcmp(prev.data(), p, n) != 0)) {
        prev.assign(p, p + n);
        frames++;
    }
    uint32_t t = now_ms();
    if (window_start == 0) window_start = t;
    if (t - window_start < 1000) return;
    char title[96];
    double secs = (t - window_start) / 1000.0;
    snprintf(title, sizeof title, "Ecliptic - %.0f fps (%.0f presents/s)", frames / secs, presents / secs);
    SDL_SetWindowTitle(win, title);
    window_start = t;
    frames = presents = 0;
}

void host_present() {
    host_pump();
    if (!tex) return;
    uint8_t* p = host_ptr(screen_addr, SCREEN_W * SCREEN_H * 2);
    if (p) SDL_UpdateTexture(tex, nullptr, p, scr_w() * 2);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex, nullptr, nullptr);
    SDL_RenderPresent(ren);
    last_present = now_ms();
    count_frame(p);
}

void host_sleep(uint32_t ms) {
    uint32_t end = now_ms() + ms;
    while (now_ms() < end && host_pump()) SDL_Delay(1);
}
