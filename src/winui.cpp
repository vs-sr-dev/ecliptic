// Windows front end: menu bar, file pickers and ecliptic.ini settings.
//
// Changing the game, the card or the ROM restarts Ecliptic with the new command line: the
// emulator keeps its state in globals (CPU, heap, databases), and a fresh process is simpler and
// safer than resetting all of it. The dialogs are the classic Win32 ones, which also exist on XP.
#include "winui.h"
#include "palmos.h"
#include "host.h"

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
#include <fstream>
#include <map>

namespace fs = std::filesystem;

enum {
    ID_OPEN = 1001, ID_RESTART, ID_EXIT,
    ID_CARD = 1101, ID_ROM, ID_ROM_CLEAR,
    ID_SCALE1 = 1201, ID_SCALE2, ID_SCALE3, ID_SCALE4,
    ID_CONTROLS = 1301, ID_ABOUT,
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
static void ini_set(const std::string& key, const std::string& value) {
    auto kv = ini_read();
    if (value.empty()) kv.erase(key); else kv[key] = value;
    std::ofstream f(ini_path(), std::ios::trunc);
    f << "; Ecliptic settings, written by the menus\n";
    for (auto& [k, v] : kv) f << k << "=" << v << "\n";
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

static const char* kControls =
    "Keyboard\n"
    "  Arrow keys\tanalog stick / 5-way\n"
    "  Enter\t\tstick press (select)\n"
    "  I  L  K  J\taction buttons A  B  C  D\n"
    "  Q  /  E\t\tleft / right trigger\n"
    "  Tab\t\tFunction\n"
    "  Esc\t\tHome (quit the game)\n"
    "  Mouse\t\tpen (touch screen)\n"
    "\n"
    "Gamepad\n"
    "  Left stick\tanalog stick\n"
    "  D-pad\t\t5-way\n"
    "  L3\t\tstick press\n"
    "  Y  B  A  X\taction buttons A  B  C  D (by position)\n"
    "  LB/LT  RB/RT\tleft / right trigger\n"
    "  Start\t\tFunction\n"
    "  Back\t\tHome";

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
        case ID_CONTROLS: MessageBoxA(g_hwnd, kControls, "Ecliptic - controls", MB_OK); break;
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
