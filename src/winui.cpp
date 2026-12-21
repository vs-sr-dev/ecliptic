// Windows front end: menu bar, file pickers and ecliptic.ini settings.
//
// Changing the game, the card or the ROM restarts Ecliptic with the new command line: the
// emulator keeps its state in globals (CPU, heap, databases), and a fresh process is simpler and
// safer than resetting all of it. The dialogs are the classic Win32 ones, which also exist on XP.
#include "winui.h"
#include "palmos.h"
#include "host.h"
#include "controls.h"

#ifndef _WIN32
void winui_load_settings(bool, bool, bool) {}
std::string winui_pick_game() { return ""; }
void winui_attach(SDL_Window*) {}
void winui_pump() {}
#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

namespace fs = std::filesystem;

enum {
    ID_OPEN = 1001, ID_RESTART, ID_EXIT,
    ID_CARD = 1101, ID_ROM, ID_ROM_CLEAR,
    ID_SCALE1 = 1201, ID_SCALE2, ID_SCALE3, ID_SCALE4,
    ID_CONTROLS = 1301, ID_ABOUT, ID_REMAP,
};

static HWND g_hwnd = nullptr;
static HMENU g_scale_menu = nullptr;
static int g_pending = 0;   // menu command waiting for winui_pump()

// ---- ecliptic.ini (next to the executable): key=value lines -------------------------------

static std::string exe_path() {
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    return std::string(buf, n);
}
static std::string ini_path() { return (fs::path(exe_path()).parent_path() / "ecliptic.ini").string(); }

static std::map<std::string, std::string> ini_read() {
    std::map<std::string, std::string> kv;
    std::ifstream f(ini_path());
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq != std::string::npos && line[0] != ';' && line[0] != '#') kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return kv;
}
static void ini_write(const std::map<std::string, std::string>& kv) {
    std::ofstream f(ini_path(), std::ios::trunc);
    f << "; Ecliptic settings, written by the menus\n";
    for (auto& [k, v] : kv) f << k << "=" << v << "\n";
}
static void ini_set(const std::string& key, const std::string& value) {
    auto kv = ini_read();
    if (value.empty()) kv.erase(key); else kv[key] = value;
    ini_write(kv);
}

static std::string absolute(const std::string& p) {
    std::error_code ec;
    fs::path a = fs::absolute(p, ec);
    return ec ? p : a.lexically_normal().string();
}

void winui_load_settings(bool card_given, bool rom_given, bool scale_given) {
    auto kv = ini_read();
    if (!card_given) {
        // Default card: a "card" folder next to the executable, so it does not depend on the
        // directory Ecliptic happens to start in.
        g.opt.card_dir = kv.count("card") ? kv["card"] : (fs::path(exe_path()).parent_path() / "card").string();
    }
    if (!rom_given && kv.count("rom")) g.opt.rom_path = kv["rom"];
    if (!scale_given && kv.count("scale")) {
        int s = atoi(kv["scale"].c_str());
        if (s >= 1 && s <= 4) g.opt.scale = s;
    }
    controls::load(kv);
}

// ---- dialogs ------------------------------------------------------------------------------

static std::string pick_file(const char* title, const char* filter, const std::string& start_dir) {
    char buf[MAX_PATH] = "";
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.lpstrInitialDir = start_dir.empty() ? nullptr : start_dir.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) ? std::string(buf) : std::string();
}

static int CALLBACK folder_start(HWND hwnd, UINT msg, LPARAM, LPARAM data) {
    if (msg == BFFM_INITIALIZED && data) SendMessageA(hwnd, BFFM_SETSELECTIONA, TRUE, data);
    return 0;
}
static std::string pick_folder(const char* title, const std::string& start) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the "new style" dialog needs COM
    char buf[MAX_PATH] = "";
    BROWSEINFOA bi{};
    bi.hwndOwner = g_hwnd;
    bi.pszDisplayName = buf;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn = folder_start;
    bi.lParam = (LPARAM)start.c_str();
    PIDLIST_ABSOLUTE id = SHBrowseForFolderA(&bi);
    std::string out;
    if (id) {
        if (SHGetPathFromIDListA(id, buf)) out = buf;
        CoTaskMemFree(id);
    }
    return out;
}

static const char* kGameFilter = "Palm applications (*.prc)\0*.prc;*.PRC\0All files (*.*)\0*.*\0";

std::string winui_pick_game() {
    auto kv = ini_read();
    std::string prc = pick_file("Ecliptic - open a Zodiac game", kGameFilter, kv["game_dir"]);
    if (!prc.empty()) ini_set("game_dir", fs::path(prc).parent_path().string());
    return prc;
}

// ---- restart with a new command line --------------------------------------------------------

static std::string quote(const std::string& s) { return "\"" + s + "\""; }

static void restart(const std::string& prc) {
    std::string cmd = quote(exe_path()) + " " + quote(absolute(prc)) + " --card " + quote(absolute(g.opt.card_dir));
    if (!g.opt.rom_path.empty()) cmd += " --rom " + quote(absolute(g.opt.rom_path));
    if (!g.opt.left_card_dir.empty()) cmd += " --left-card " + quote(absolute(g.opt.left_card_dir));
    cmd += " --internal " + quote(absolute(g.opt.internal_dir));
    cmd += " --scale " + std::to_string(g.opt.scale);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        MessageBoxA(g_hwnd, ("Could not restart Ecliptic:\n" + cmd).c_str(), "Ecliptic", MB_ICONERROR);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    LOG("restarting: %s", cmd.c_str());
    if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
    request_stop("restart from the menu");
}

// ---- menu -----------------------------------------------------------------------------------

static void check_scale() {
    if (g_scale_menu) CheckMenuRadioItem(g_scale_menu, ID_SCALE1, ID_SCALE4, ID_SCALE1 + g.opt.scale - 1, MF_BYCOMMAND);
}

// Help > Controls: the bindings in use.
static std::string controls_text() {
    std::string t;
    for (int a = 0; a < controls::ACTIONS; a++) {
        const controls::Binding& b = controls::current[a];
        std::string keys, pads;
        for (int s = 0; s < controls::SLOTS; s++) {
            std::string k = controls::key_name(b.key[s]),
                        p = controls::pad_name(b.pad[s], controls::is_playstation(host_gamepad()));
            if (!k.empty()) keys += (keys.empty() ? "" : ", ") + k;
            if (!p.empty()) pads += (pads.empty() ? "" : ", ") + p;
        }
        t += std::string(controls::actions[a].label) + ":   " + (keys.empty() ? "-" : keys) + "   /   " +
             (pads.empty() ? "-" : pads) + "\n";
    }
    t += "\nGamepad left stick:   analog stick\nMouse:   pen (touch screen)\n"
         "Home quits the game.\n\nTo change them: Options > Controls...";
    return t;
}

// ---- Options > Controls: the bindings editor ------------------------------------------------
//
// A table with a row per Zodiac control and four boxes: two keys and two gamepad buttons.
// Clicking a box waits for a key (or a button); right-clicking it clears it. While a box waits,
// a keyboard hook takes every key, Esc and Enter included, so that they can be bound too.
// Keys are recorded by position (the scan code), as SDL reads them in the game window.

namespace remap {

enum { ID_CELL = 3000, ID_DEFAULTS = 2990, ID_HINT, TIMER_PAD = 1 };
constexpr int COLS = 4;   // key 1, key 2, pad 1, pad 2

controls::Bindings edit;
HWND dlg = nullptr;
HHOOK hook = nullptr;
int capture = -1;          // the cell waiting for input, or -1
WPARAM swallow_vk = 0;     // the bound key, swallowed until it is released
bool pad_base[controls::PAD_RIGHT_TRIGGER + 1];

// Windows set-1 scan code (with the extended-key flag) -> SDL scan code, as SDL maps them.
int sdl_scancode(int sc, bool ext) {
    if (ext) {
        switch (sc) {
            case 0x1C: return SDL_SCANCODE_KP_ENTER;  case 0x1D: return SDL_SCANCODE_RCTRL;
            case 0x35: return SDL_SCANCODE_KP_DIVIDE; case 0x37: return SDL_SCANCODE_PRINTSCREEN;
            case 0x38: return SDL_SCANCODE_RALT;      case 0x45: return SDL_SCANCODE_NUMLOCKCLEAR;
            case 0x47: return SDL_SCANCODE_HOME;      case 0x48: return SDL_SCANCODE_UP;
            case 0x49: return SDL_SCANCODE_PAGEUP;    case 0x4B: return SDL_SCANCODE_LEFT;
            case 0x4D: return SDL_SCANCODE_RIGHT;     case 0x4F: return SDL_SCANCODE_END;
            case 0x50: return SDL_SCANCODE_DOWN;      case 0x51: return SDL_SCANCODE_PAGEDOWN;
            case 0x52: return SDL_SCANCODE_INSERT;    case 0x53: return SDL_SCANCODE_DELETE;
            case 0x5B: return SDL_SCANCODE_LGUI;      case 0x5C: return SDL_SCANCODE_RGUI;
            case 0x5D: return SDL_SCANCODE_APPLICATION;
            default: return 0;
        }
    }
    auto letter = [](char c) { return SDL_SCANCODE_A + (c - 'a'); };
    if (sc >= 0x02 && sc <= 0x0A) return SDL_SCANCODE_1 + (sc - 0x02);
    if (sc >= 0x10 && sc <= 0x19) return letter("qwertyuiop"[sc - 0x10]);
    if (sc >= 0x1E && sc <= 0x26) return letter("asdfghjkl"[sc - 0x1E]);
    if (sc >= 0x2C && sc <= 0x32) return letter("zxcvbnm"[sc - 0x2C]);
    if (sc >= 0x3B && sc <= 0x44) return SDL_SCANCODE_F1 + (sc - 0x3B);
    static const struct { int sc, sdl; } t[] = {
        {0x01, SDL_SCANCODE_ESCAPE}, {0x0B, SDL_SCANCODE_0}, {0x0C, SDL_SCANCODE_MINUS},
        {0x0D, SDL_SCANCODE_EQUALS}, {0x0E, SDL_SCANCODE_BACKSPACE}, {0x0F, SDL_SCANCODE_TAB},
        {0x1A, SDL_SCANCODE_LEFTBRACKET}, {0x1B, SDL_SCANCODE_RIGHTBRACKET}, {0x1C, SDL_SCANCODE_RETURN},
        {0x1D, SDL_SCANCODE_LCTRL}, {0x27, SDL_SCANCODE_SEMICOLON}, {0x28, SDL_SCANCODE_APOSTROPHE},
        {0x29, SDL_SCANCODE_GRAVE}, {0x2A, SDL_SCANCODE_LSHIFT}, {0x2B, SDL_SCANCODE_BACKSLASH},
        {0x33, SDL_SCANCODE_COMMA}, {0x34, SDL_SCANCODE_PERIOD}, {0x35, SDL_SCANCODE_SLASH},
        {0x36, SDL_SCANCODE_RSHIFT}, {0x37, SDL_SCANCODE_KP_MULTIPLY}, {0x38, SDL_SCANCODE_LALT},
        {0x39, SDL_SCANCODE_SPACE}, {0x3A, SDL_SCANCODE_CAPSLOCK}, {0x45, SDL_SCANCODE_PAUSE},
        {0x46, SDL_SCANCODE_SCROLLLOCK}, {0x47, SDL_SCANCODE_KP_7}, {0x48, SDL_SCANCODE_KP_8},
        {0x49, SDL_SCANCODE_KP_9}, {0x4A, SDL_SCANCODE_KP_MINUS}, {0x4B, SDL_SCANCODE_KP_4},
        {0x4C, SDL_SCANCODE_KP_5}, {0x4D, SDL_SCANCODE_KP_6}, {0x4E, SDL_SCANCODE_KP_PLUS},
        {0x4F, SDL_SCANCODE_KP_1}, {0x50, SDL_SCANCODE_KP_2}, {0x51, SDL_SCANCODE_KP_3},
        {0x52, SDL_SCANCODE_KP_0}, {0x53, SDL_SCANCODE_KP_PERIOD}, {0x56, SDL_SCANCODE_NONUSBACKSLASH},
        {0x57, SDL_SCANCODE_F11}, {0x58, SDL_SCANCODE_F12},
    };
    for (auto& e : t)
        if (e.sc == sc) return e.sdl;
    return 0;
}

std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // ASCII names

std::wstring cell_text(int id) {
    int a = (id - ID_CELL) / COLS, c = (id - ID_CELL) % COLS;
    if (id == capture) return c < 2 ? L"Press a key..." : L"Press a button...";
    std::string n = c < 2 ? controls::key_name(edit[a].key[c])
                          : controls::pad_name(edit[a].pad[c - 2], controls::is_playstation(host_gamepad()));
    return n.empty() ? L"-" : widen(n);
}
void refresh(int id) { SetDlgItemTextW(dlg, id, cell_text(id).c_str()); }
void refresh_all() {
    for (int i = 0; i < controls::ACTIONS * COLS; i++) refresh(ID_CELL + i);
}

void set_hint() {
    SDL_GameController* pad = host_gamepad();
    std::wstring t = L"Click a box, then press a key or a gamepad button. Right-click a box to clear it.\n";
    t += pad ? L"Gamepad: " + widen(SDL_GameControllerName(pad) ? SDL_GameControllerName(pad) : "connected") +
                   L". The left stick is always the analog stick."
             : L"No gamepad connected: connect one before opening this window to bind its buttons.";
    SetDlgItemTextW(dlg, ID_HINT, t.c_str());
}

void stop_capture() {
    int id = capture;
    capture = -1;
    if (id >= 0) refresh(id);
}

void start_capture(int id) {
    stop_capture();
    capture = id;
    if ((id - ID_CELL) % COLS >= 2) {   // a gamepad box: only buttons pressed from now on count
        SDL_GameController* pad = host_gamepad();
        SDL_GameControllerUpdate();
        for (int s = 0; s <= controls::PAD_RIGHT_TRIGGER; s++)
            pad_base[s] = (s < SDL_CONTROLLER_BUTTON_MAX || s >= controls::PAD_LEFT_TRIGGER) && controls::pad_pressed(pad, s);
    }
    refresh(id);
}

LRESULT CALLBACK key_hook(int code, WPARAM vk, LPARAM lp) {
    if (code < 0) return CallNextHookEx(hook, code, vk, lp);
    bool up = (lp & 0x80000000) != 0;
    if (swallow_vk && vk == swallow_vk) {
        if (up && code == HC_ACTION) swallow_vk = 0;
        return 1;
    }
    if (capture < 0) return CallNextHookEx(hook, code, vk, lp);
    if (code == HC_ACTION && !up) {
        int a = (capture - ID_CELL) / COLS, c = (capture - ID_CELL) % COLS;
        if (c < 2) {
            int sc = sdl_scancode((lp >> 16) & 0xFF, (lp >> 24) & 1);
            if (sc) {
                edit[a].key[c] = sc;
                swallow_vk = vk;
                stop_capture();
            }
        } else if (vk == VK_ESCAPE) {   // a gamepad box: Esc gives up
            swallow_vk = vk;
            stop_capture();
        }
    }
    return 1;
}

void poll_pad() {
    if (capture < 0 || (capture - ID_CELL) % COLS < 2) return;
    SDL_GameController* pad = host_gamepad();
    if (!pad) return;
    SDL_GameControllerUpdate();
    for (int s = 0; s <= controls::PAD_RIGHT_TRIGGER; s++) {
        if (s >= SDL_CONTROLLER_BUTTON_MAX && s < controls::PAD_LEFT_TRIGGER) continue;
        bool now = controls::pad_pressed(pad, s);
        if (now && !pad_base[s]) {
            int a = (capture - ID_CELL) / COLS, c = (capture - ID_CELL) % COLS;
            edit[a].pad[c - 2] = s;
            stop_capture();
            return;
        }
        pad_base[s] = now;   // released buttons can be pressed again
    }
}

HWND add(const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h) {
    RECT r{x, y, x + w, y + h};
    MapDialogRect(dlg, &r);
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, r.left, r.top, r.right - r.left,
                             r.bottom - r.top, dlg, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), TRUE);
    return c;
}

// Layout in dialog units.
constexpr int LABEL_X = 7, LABEL_W = 78, CELL_X = 90, CELL_W = 62, CELL_GAP = 4, ROW_Y = 20, ROW_H = 14,
              ROW_STEP = 16, WIDTH = CELL_X + 4 * (CELL_W + CELL_GAP) + 3,
              HINT_Y = ROW_Y + controls::ACTIONS * ROW_STEP + 4, BUTTON_Y = HINT_Y + 24, HEIGHT = BUTTON_Y + 21;

void build() {
    static const wchar_t* heads[] = {L"Key", L"Second key", L"Gamepad", L"Second button"};
    add(L"STATIC", L"Zodiac control", SS_LEFT, -1, LABEL_X, 7, LABEL_W, 10);
    for (int c = 0; c < COLS; c++)
        add(L"STATIC", heads[c], SS_LEFT, -1, CELL_X + c * (CELL_W + CELL_GAP) + 2, 7, CELL_W, 10);
    for (int a = 0; a < controls::ACTIONS; a++) {
        int y = ROW_Y + a * ROW_STEP;
        add(L"STATIC", widen(controls::actions[a].label).c_str(), SS_LEFT, -1, LABEL_X, y + 3, LABEL_W, 10);
        for (int c = 0; c < COLS; c++)
            add(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, ID_CELL + a * COLS + c,
                CELL_X + c * (CELL_W + CELL_GAP), y, CELL_W, ROW_H);
    }
    add(L"STATIC", L"", SS_LEFT, ID_HINT, LABEL_X, HINT_Y, WIDTH - 2 * LABEL_X, 20);
    add(L"BUTTON", L"&Defaults", BS_PUSHBUTTON | WS_TABSTOP, ID_DEFAULTS, LABEL_X, BUTTON_Y, 56, 14);
    add(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, WIDTH - 7 - 56 - 4 - 56, BUTTON_Y, 56, 14);
    add(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, WIDTH - 7 - 56, BUTTON_Y, 56, 14);
}

INT_PTR CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG:
            dlg = h;
            build();
            refresh_all();
            set_hint();
            hook = SetWindowsHookExW(WH_KEYBOARD, key_hook, nullptr, GetCurrentThreadId());
            SetTimer(h, TIMER_PAD, 25, nullptr);
            SetFocus(GetDlgItem(h, IDOK));
            return FALSE;
        case WM_TIMER:
            if (wp == TIMER_PAD) {
                int was = capture;
                poll_pad();
                if (was >= 0 && capture < 0) refresh(was);
            }
            return TRUE;
        case WM_CONTEXTMENU: {   // right click on a box: clear it
            int id = GetDlgCtrlID((HWND)wp);
            if (id >= ID_CELL && id < ID_CELL + controls::ACTIONS * COLS) {
                int a = (id - ID_CELL) / COLS, c = (id - ID_CELL) % COLS;
                if (capture == id) stop_capture();
                if (c < 2) edit[a].key[c] = 0; else edit[a].pad[c - 2] = controls::PAD_NONE;
                refresh(id);
                return TRUE;
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id >= ID_CELL && id < ID_CELL + controls::ACTIONS * COLS) {
                if (capture == id) stop_capture(); else start_capture(id);
                return TRUE;
            }
            if (id == ID_DEFAULTS) {
                stop_capture();
                controls::defaults(edit);
                refresh_all();
                return TRUE;
            }
            if (id == IDOK || id == IDCANCEL) {
                stop_capture();
                EndDialog(h, id);
                return TRUE;
            }
            return FALSE;
        }
        case WM_DESTROY:
            KillTimer(h, TIMER_PAD);
            if (hook) UnhookWindowsHookEx(hook);
            hook = nullptr;
            swallow_vk = 0;
            dlg = nullptr;
            return FALSE;
    }
    return FALSE;
}

// An empty dialog template; the controls are created in WM_INITDIALOG.
std::vector<WORD> dialog_template(const wchar_t* title, short cx, short cy) {
    std::vector<WORD> t(sizeof(DLGTEMPLATE) / sizeof(WORD), 0);
    DLGTEMPLATE* d = (DLGTEMPLATE*)t.data();
    d->style = DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    d->cx = cx;
    d->cy = cy;
    t.push_back(0);   // no menu
    t.push_back(0);   // the standard dialog class
    for (const wchar_t* p = title;; p++) { t.push_back(*p); if (!*p) break; }
    t.push_back(8);   // font size
    for (const wchar_t* p = L"MS Shell Dlg";; p++) { t.push_back(*p); if (!*p) break; }
    return t;
}

void run() {
    memcpy(edit, controls::current, sizeof edit);
    capture = -1;
    auto t = dialog_template(L"Ecliptic - controls", WIDTH, HEIGHT);
    // SDL drops gamepad input while none of its windows has the focus, and the dialog has it:
    // let the pad through while the dialog is open, so that its buttons can be bound.
    const char* bg = SDL_GetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
    std::string bg_old = bg ? bg : "";
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), (DLGTEMPLATE*)t.data(), g_hwnd, proc, 0);
    if (bg) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, bg_old.c_str());
    else SDL_ResetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
    if (r == -1) LOG("controls dialog: error %lu", GetLastError());
    if (r != IDOK) return;
    memcpy(controls::current, edit, sizeof edit);
    auto kv = ini_read();
    controls::save(edit, kv);
    ini_write(kv);
}

}  // namespace remap

static void run_command(int id) {
    switch (id) {
        case ID_OPEN: {
            std::string prc = winui_pick_game();
            if (!prc.empty()) restart(prc);
            break;
        }
        case ID_RESTART: restart(g.opt.prc_path); break;
        case ID_EXIT: request_stop("Exit from the menu"); break;
        case ID_CARD: {
            std::string dir = pick_folder("Choose the folder that acts as the SD card. Game data goes in "
                                          "PALM\\Programs inside it.", absolute(g.opt.card_dir));
            if (dir.empty()) break;
            g.opt.card_dir = dir;
            ini_set("card", dir);
            restart(g.opt.prc_path);
            break;
        }
        case ID_ROM: {
            std::string start = g.opt.rom_path.empty() ? "" : fs::path(absolute(g.opt.rom_path)).parent_path().string();
            std::string rom = pick_file("Choose a Zodiac ROM image", "ROM images (*.rom;*.bin)\0*.rom;*.bin\0All files (*.*)\0*.*\0", start);
            if (rom.empty()) break;
            g.opt.rom_path = rom;
            ini_set("rom", rom);
            restart(g.opt.prc_path);
            break;
        }
        case ID_ROM_CLEAR:
            g.opt.rom_path.clear();
            ini_set("rom", "");
            restart(g.opt.prc_path);
            break;
        case ID_SCALE1: case ID_SCALE2: case ID_SCALE3: case ID_SCALE4:
            host_set_scale(id - ID_SCALE1 + 1);
            ini_set("scale", std::to_string(g.opt.scale));
            check_scale();
            break;
        case ID_CONTROLS: MessageBoxA(g_hwnd, controls_text().c_str(), "Ecliptic - controls", MB_OK); break;
        case ID_REMAP: remap::run(); break;
        case ID_ABOUT:
            MessageBoxA(g_hwnd,
                        "Ecliptic - Tapwave Zodiac emulator\n"
                        "https://github.com/vs-sr-dev/ecliptic\n\n"
                        "MIT license. Bundled libraries keep their own licenses.\n"
                        "Tapwave, Zodiac and Palm OS are trademarks of their respective owners.",
                        "About Ecliptic", MB_OK | MB_ICONINFORMATION);
            break;
    }
}

// SDL forwards every window message here before handling it. Menu commands are only recorded:
// the dialogs run later from winui_pump(), outside SDL's own message processing.
static void SDLCALL message_hook(void*, void* hwnd, unsigned int msg, Uint64 wparam, Sint64) {
    if (hwnd == g_hwnd && msg == WM_COMMAND && HIWORD(wparam) == 0) g_pending = LOWORD(wparam);
}

void winui_attach(SDL_Window* win) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!win || !SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return;
    g_hwnd = info.info.win.window;

    HMENU file = CreatePopupMenu();
    AppendMenuA(file, MF_STRING, ID_OPEN, "&Open game...");
    AppendMenuA(file, MF_STRING, ID_RESTART, "&Restart");
    AppendMenuA(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuA(file, MF_STRING, ID_EXIT, "E&xit");

    g_scale_menu = CreatePopupMenu();
    AppendMenuA(g_scale_menu, MF_STRING, ID_SCALE1, "&1x (480x320)");
    AppendMenuA(g_scale_menu, MF_STRING, ID_SCALE2, "&2x (960x640)");
    AppendMenuA(g_scale_menu, MF_STRING, ID_SCALE3, "&3x (1440x960)");
    AppendMenuA(g_scale_menu, MF_STRING, ID_SCALE4, "&4x (1920x1280)");

    HMENU options = CreatePopupMenu();
    AppendMenuA(options, MF_STRING, ID_CARD, "SD &card folder...");
    AppendMenuA(options, MF_STRING, ID_ROM, "Zodiac &ROM...");
    AppendMenuA(options, MF_STRING | (g.opt.rom_path.empty() ? MF_GRAYED : 0), ID_ROM_CLEAR, "Run &without ROM");
    AppendMenuA(options, MF_SEPARATOR, 0, nullptr);
    AppendMenuA(options, MF_POPUP, (UINT_PTR)g_scale_menu, "&Window size");
    AppendMenuA(options, MF_STRING, ID_REMAP, "C&ontrols...");

    HMENU help = CreatePopupMenu();
    AppendMenuA(help, MF_STRING, ID_CONTROLS, "&Controls");
    AppendMenuA(help, MF_STRING, ID_ABOUT, "&About Ecliptic");

    HMENU bar = CreateMenu();
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)file, "&File");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)options, "&Options");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)help, "&Help");
    SetMenu(g_hwnd, bar);
    check_scale();
    host_set_scale(g.opt.scale);   // keep the client area at the chosen scale under the menu bar
    SDL_SetWindowsMessageHook(message_hook, nullptr);
}

void winui_pump() {
    if (!g_pending) return;
    int id = g_pending;
    g_pending = 0;
    run_command(id);
}
#endif
