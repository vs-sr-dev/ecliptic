// PACE-lite: runs 68k Palm OS code on a second Unicorn engine (m68k, big endian) that shares
// the emulated address space with the ARM engine. System traps ("trap #15; dc.w sysTrapXxx")
// are implemented on the host. This is enough for the 68k launch stubs of Tapwave Native
// Applications (SysAppStartup, features, TwLoadModule) and for Call68KFunc callbacks.
#include "m68k.h"
#include "host.h"
#include "tna.h"
#include <map>
#include <set>

using namespace layout;

bool ftr_get(uint32_t creator, uint16_t num, uint32_t* v);   // sys.cpp
void ftr_set(uint32_t creator, uint16_t num, uint32_t v);
void palm_queue_form(uint16_t form);
namespace gfx { uint32_t palm_index_rgb(int index); }
uint32_t ui_display_window();                              // evt.cpp

uint32_t classic_form_callback(uint32_t event);

namespace {

constexpr uint32_t RETURN_68K = TRAP_BASE + 0x8000;   // host->68k calls stop here
constexpr uint32_t STACK_68K_SIZE = 0x10000;
constexpr uint32_t INTR_TRAP15 = 32 + 15;             // exception vector number of trap #15
constexpr uint16_t kLaunchFlags = 0x0E;               // sysAppLaunchFlagNewStack | NewGlobals | UIApp

uc_engine* m = nullptr;
bool fault = false;                  // the 68k code hit an exception or bad memory
int depth = 0;                       // nested host->68k calls in progress
uint32_t stack_top = 0;
Db* app_db = nullptr;
uint32_t app_ref = 0, code1_h = 0, code0_h = 0;
uint32_t app_info = 0, screen_bmp = 0;

uint32_t mreg(int r) { uint32_t v = 0; uc_reg_read(m, r, &v); return v; }
void set_mreg(int r, uint32_t v) { uc_reg_write(m, r, &v); }

// ---- trap table -------------------------------------------------------------
// CodeWarrior/GCC push arguments right to left, so the first one is at SP. Bytes are pushed as
// a word with the value in the even (high) byte.
struct P68 {
    uint32_t sp, off = 0;
    uint16_t sel = 0;   // d2 selector of dispatch traps
    uint16_t w() { uint16_t v = rb16(sp + off); off += 2; return v; }
    uint32_t l() { uint32_t v = rb32(sp + off); off += 4; return v; }
    uint8_t b() { uint8_t v = r8(sp + off); off += 2; return v; }
};
using Trap68Fn = uint32_t (*)(P68&);
struct Trap68 { const char* name; Trap68Fn fn; };
std::map<uint16_t, Trap68>& traps() { static std::map<uint16_t, Trap68> t; return t; }
struct Trap68Reg { Trap68Reg(uint16_t n, const char* name, Trap68Fn fn) { traps()[n] = {name, fn}; } };

const char* trap_name(uint16_t n) {
    static std::map<uint16_t, const char*> names = {
#define TRAPNAME(n, s) {n, s},
#define TWSELNAME(n, s)
#include "traps68_table.inc"
#undef TRAPNAME
#undef TWSELNAME
    };
    auto it = names.find(n);
    return it == names.end() ? "?" : it->second;
}
const char* tw_selector_name(uint16_t n) {
    static std::map<uint16_t, const char*> names = {
#define TRAPNAME(n, s)
#define TWSELNAME(n, s) {n, s},
#include "traps68_table.inc"
#undef TRAPNAME
#undef TWSELNAME
    };
    auto it = names.find(n);
    return it == names.end() ? "?" : it->second;
}

// Calls the ARM-side HLE implementation of a TwGlue function with plain values.
uint32_t arm(const char* name, std::initializer_list<uint32_t> vals) {
    HleFn fn = glue_hle(name);
    if (!fn) { LOG("!! PACE-lite: no ARM HLE for %s", name); return 0; }
    uint32_t v[12] = {};
    size_t i = 0;
    for (uint32_t x : vals) if (i < 12) v[i++] = x;
    Args a{};
    a.ext = v;
    return fn(a);
}

std::set<uint32_t> warned;
void unimplemented(const char* what, uint32_t id) {
    if (warned.insert(id).second || g.opt.trace) LOG("UNIMPL 68k %s", what);
}

uint32_t dispatch(uint16_t num, uint32_t sp, uint16_t sel) {
    auto it = traps().find(num);
    if (it == traps().end()) {
        char buf[96];
        snprintf(buf, sizeof buf, "trap %04X %s (d2=%u)", num, trap_name(num), sel);
        unimplemented(buf, num);
        return 0;
    }
    if (g.opt.trace) LOG("[%7u] 68k %s (sel %u)", now_ms(), it->second.name, sel);
    P68 p{sp, 0, sel};
    return it->second.fn(p);
}

void hook_intr(uc_engine* uc, uint32_t intno, void*) {
    uint32_t pc = mreg(UC_M68K_REG_PC);
    if (intno != INTR_TRAP15) {
        LOG("!! 68k exception %u at %08x: %04x %04x %04x; return %08x", intno, pc, rb16(pc), rb16(pc+2), rb16(pc+4), rb32(mreg(UC_M68K_REG_A7)));
        uint32_t sp = mreg(UC_M68K_REG_A7);
        uint32_t ret = rb32(sp);
        if (g.opt.trace && pc >= 16 && ret >= 16) {
            for (int i = -16; i < 16; i += 2)
                LOG("exception bytes %+d: pc %04x ret %04x", i, rb16(pc+i), rb16(ret+i));
            LOG("A5=%08x SP=%08x A0=%08x A1=%08x", mreg(UC_M68K_REG_A5), sp, mreg(UC_M68K_REG_A0), mreg(UC_M68K_REG_A1));
            if (rb16(ret-4)==0x4ead) {
                uint32_t target = mreg(UC_M68K_REG_A5)+(int16_t)rb16(ret-2);
                for (int i = -4; i < 12; i += 2) LOG("A5 jump target %08x: %+d %04x", target, i, rb16(target+i));
            }
        }
        fault = true;
        g.quit = true;
        uc_emu_stop(uc);
        return;
    }
    // PC is at the trap instruction; the trap number follows it.
    uint16_t num = rb16(pc + 2);
    if (num == 0xA1A0 && app_db && !tna::has_native_code(app_db, 1)) {
        uint32_t sp=mreg(UC_M68K_REG_A7);
        uint32_t handler=classic_form_callback(rb32(sp));
        if(handler) {
            // Call as guest 68k code on the existing execution frame. A nested
            // uc_emu_start on this engine may violate Apple Silicon JIT state.
            wb32(sp-4,pc+4);
            set_mreg(UC_M68K_REG_A7,sp-4);
            set_mreg(UC_M68K_REG_PC,handler);
            return;
        }
    }

    uint32_t r = dispatch(num, mreg(UC_M68K_REG_A7), (uint16_t)mreg(UC_M68K_REG_D2));
    // Pointer results go in A0, others in D0; both are scratch registers across traps, and
    // dispatch traps (TwDispatch) return either kind, so set both.
    set_mreg(UC_M68K_REG_D0, r);
    set_mreg(UC_M68K_REG_A0, r);
    set_mreg(UC_M68K_REG_PC, pc + 4);
    if (g.quit) uc_emu_stop(uc);
}

bool hook_bad_mem(uc_engine* uc, uc_mem_type type, uint64_t addr, int size, int64_t, void*) {
    LOG("!! 68k invalid %s at %08llx (size %d), pc=%08x", type == UC_MEM_WRITE_UNMAPPED ? "write" : "read",
        (unsigned long long)addr, size, mreg(UC_M68K_REG_PC));
    fault = true;
    g.quit = true;
    return false;
}

void map_shared(uint32_t base, uint32_t size, uint8_t* host) {
    uc_err e = uc_mem_map_ptr(m, base, size, UC_PROT_ALL, host);
    if (e) LOG("!! m68k map %08x: %s", base, uc_strerror(e));
}

// Runs a 68k function with raw stack arguments; registers are preserved for the caller.
uint32_t call_function(uint32_t fn, const uint8_t* args, uint32_t nargs, bool wantA0) {
    uint32_t saved[18];
    for (int i = 0; i < 8; i++) { saved[i] = mreg(UC_M68K_REG_D0 + i); saved[8 + i] = mreg(UC_M68K_REG_A0 + i); }
    saved[16] = mreg(UC_M68K_REG_PC);
    saved[17] = mreg(UC_M68K_REG_SR);

    uint32_t sp = depth ? saved[15] - 64 : stack_top;
    sp = (sp - nargs) & ~3u;
    if (nargs) mem_write(sp, args, nargs);
    sp -= 4;
    wb32(sp, RETURN_68K);
    set_mreg(UC_M68K_REG_A7, sp);

    depth++;
    uc_err e = uc_emu_start(m, fn, RETURN_68K, 0, 0);
    depth--;
    if (e) { LOG("!! 68k emulation error: %s (calling %08x)", uc_strerror(e), fn); g.quit = true; }
    uint32_t r = mreg(wantA0 ? UC_M68K_REG_A0 : UC_M68K_REG_D0);

    set_mreg(UC_M68K_REG_SR, saved[17]);
    for (int i = 0; i < 8; i++) { set_mreg(UC_M68K_REG_D0 + i, saved[i]); set_mreg(UC_M68K_REG_A0 + i, saved[8 + i]); }
    set_mreg(UC_M68K_REG_PC, saved[16]);
    return r;
}

// Out-parameters: ARM handlers write little endian into a scratch buffer, copied back BE.
struct Scratch {
    uint32_t p;
    Scratch() : p(heap::alloc(64, true)) {}
    ~Scratch() { heap::free(p); }
    uint32_t at(int i) const { return p + i * 8; }
    void out32(int i, uint32_t dst) const { if (dst) wb32(dst, r32(at(i))); }
    void out16(int i, uint32_t dst) const { if (dst) wb16(dst, r16(at(i))); }
    void out8(int i, uint32_t dst) const { if (dst) w8(dst, r8(at(i))); }
};

uint32_t find_res(Db* db, const char* type, uint16_t id) {
    for (auto& r : db->recs) if (r.type == fourcc(type) && r.id == id) return r.h;
    return 0;
}

}  // namespace

// The handler's result goes to both D0 and A0 (see hook_intr).
#define TRAP68(num, name)                                             \
    static uint32_t t68_##name(P68& p);                               \
    static Trap68Reg t68reg_##name(num, #name, t68_##name);           \
    static uint32_t t68_##name(P68& p)

// Initial data runs used by classic Palm OS PRCs. Parse the three RLE
// streams completely before updating the application's globals.
bool init_data0(uint32_t a5, uint32_t below, uint32_t above) {
    uint32_t h = find_res(app_db, "data", 0);
    if (!h) return true;
    const uint32_t start = heap::deref(h), size = heap::size(start);
    if (!start || size < 4 || below > 16u*1024*1024 || above > 16u*1024*1024) return false;
    const auto* src = host_ptr(start, size);
    if (!src) return false;
    std::vector<uint8_t> globals(below + above);
    uint32_t i = 4;
    for (unsigned stream=0; stream<3; ++stream) {
        if (size-i < 4) return false;
        int64_t dest = (int32_t)rb32(start+i) + (int64_t)below;
        i+=4;
        for (;;) {
            if (i>=size) return false;
            uint8_t c=src[i++];
            if (!c) break;
            uint32_t n=0, read=0; uint8_t fill=0; uint8_t special[8]={};
            if (c>=0x80) n=read=c-0x7f;
            else if (c>=0x40) n=c-0x3f;
            else if (c>=0x20) { n=c-0x1e; read=1; }
            else if (c>=0x10) { n=c-0xf; fill=0xff; }
            else if (c<=4) { n=8; read=(c==1?2:c==4?4:3); }
            else return false;
            if (read>size-i || dest<0 || (uint64_t)dest+n>globals.size()) return false;
            auto* out=globals.data()+dest;
            if (c>=0x80) std::copy(src+i,src+i+n,out);
            else if (c>=0x20 && c<0x40) std::fill_n(out,n,src[i]);
            else if (c>=0x10) std::fill_n(out,n,fill);
            else {
                if (c<=2) {
                    special[4]=0xff;
                    if(c==1) special[5]=0xff;
                    std::copy(src+i,src+i+read,special+8-read);
                } else {
                    special[0]=0xa9; special[1]=0xf0;
                    std::copy(src+i,src+i+read-1,special+7-read);
                    special[7]=src[i+read-1];
                }
                std::copy(special,special+8,out);
            }
            i+=read; dest+=n;
        }
    }
    mem_write(a5-below,globals.data(),(uint32_t)globals.size());
    return true;
}

// ---- application startup ------------------------------------------------------------------
// SysAppInfoType (68k layout): cmd 0, cmdPBP 2, launchFlags 6, taskID 8, codeH 0xC, dbP 0x10,
// stackP 0x14, globalsChunkP 0x18, memOwnerID 0x1C, ... a5Ptr 0x28.
TRAP68(0xA08F, SysAppStartup) {
    uint32_t infoPP = p.l(), prevGlobalsPP = p.l(), globalsPtrPP = p.l();
    uint32_t ai = heap::alloc(0x40, true);
    wb16(ai + 0, 0);                  // sysAppLaunchCmdNormalLaunch
    wb32(ai + 2, 0);
    wb16(ai + 6, kLaunchFlags);
    wb32(ai + 0xC, code1_h);
    wb32(ai + 0x10, app_ref);
    wb16(ai + 0x1C, 2);
    // Globals: code #0 = aboveA5 size, belowA5 size, jump table size and offset, jump table.
    uint32_t above = 0, below = 0, jt_size = 0, jt_off = 0, c0 = heap::deref(code0_h);
    if (c0 && heap::size(c0) >= 16) { above = rb32(c0); below = rb32(c0 + 4); jt_size = rb32(c0 + 8); jt_off = rb32(c0 + 12); }
    uint32_t glob = heap::alloc(below + above + 16, true), a5 = glob + below;
    if (!tna::has_native_code(app_db, 1) && !init_data0(a5,below,above)) {
        LOG("68k: invalid classic Palm global data"); g.quit = true; fault = true; return sysErrParamErr;
    }
    if (!tna::has_native_code(app_db, 1) && above>=4) wb32(a5, ai);
    if (c0 && jt_size && 16 + jt_size <= heap::size(c0) && jt_off + jt_size <= above)
        mem_write(a5 + jt_off, host_ptr(c0 + 16, jt_size), jt_size);
    wb32(ai + 0x18, glob);
    wb32(ai + 0x28, a5);
    uint32_t prev = mreg(UC_M68K_REG_A5);
    set_mreg(UC_M68K_REG_A5, a5);
    app_info = ai;
    if (infoPP) wb32(infoPP, ai);
    if (prevGlobalsPP) wb32(prevGlobalsPP, prev);
    if (globalsPtrPP) wb32(globalsPtrPP, a5);
    LOG("68k: SysAppStartup, A5=%08x (%u above, %u below)", a5, above, below);
    return 0;
}
TRAP68(0xA090, SysAppExit) {
    p.l();
    uint32_t prevGlobals = p.l();
    set_mreg(UC_M68K_REG_A5, prevGlobals);
    return 0;
}
TRAP68(0xA33C, SysGetAppInfo) {
    uint32_t uiAppPP = p.l(), actionPP = p.l();
    if (uiAppPP) wb32(uiAppPP, app_info);
    if (actionPP) wb32(actionPP, app_info);
    return app_info;
}
TRAP68(0xA0AC, SysCurAppDatabase) {
    uint32_t cardNoP = p.l(), dbIDP = p.l();
    if (cardNoP) wb16(cardNoP, 0);
    if (dbIDP) wb32(dbIDP, app_db ? app_db->dbH : 0);
    return 0;
}
TRAP68(0xA0A7, SysUIAppSwitch) {
    LOG("68k: SysUIAppSwitch requested (application refused to start?)");
    return sysErrNotAllowed;
}
TRAP68(0xA084, ErrDisplayFileLineMsg) {
    uint32_t file = p.l(); uint16_t line = p.w(); uint32_t msg = p.l();
    LOG("!! 68k ErrDisplayFileLineMsg: %s:%u: %s", rstr(file).c_str(), line, rstr(msg).c_str());
    host_fatal_error(rstr(msg));
    g.quit = true;
    return 0;
}
TRAP68(0xA0AD, SysFatalAlert) { LOG("!! 68k SysFatalAlert: %s", rstr(p.l()).c_str()); return 0; }
TRAP68(0xA192, FrmAlert) {
    uint16_t id = p.w();
    uint32_t h = dm::find_resource_any(fourcc("Talt"), id);
    uint32_t t = h ? heap::deref(h) : 0;
    if (t) {
        std::string title = rstr(t + 8), msg = rstr(t + 8 + (uint32_t)title.size() + 1);
        LOG("68k: FrmAlert(%u) \"%s\": %s", id, title.c_str(), msg.c_str());
    } else {
        LOG("68k: FrmAlert(%u)", id);
    }
    return 0;
}

// ---- features ---------------------------------------------------------------------------
TRAP68(0xA27B, FtrGet) {
    uint32_t creator = p.l(); uint16_t num = p.w(); uint32_t valueP = p.l();
    uint32_t v = 0;
    if (!tna::has_native_code(app_db,1) && creator==fourcc("psys") && num==2) v=0x00120000; // Zodiac's ARM920T
    else if (!ftr_get(creator, num, &v)) return ftrErrNoSuchFeature;
    if (valueP) wb32(valueP, v);
    return 0;
}
TRAP68(0xA27C, FtrSet) {
    uint32_t creator = p.l(); uint16_t num = p.w(); uint32_t v = p.l();
    ftr_set(creator, num, v);
    return 0;
}
TRAP68(0xA27A, FtrUnregister) { uint32_t c = p.l(); uint16_t n = p.w(); return arm("FtrUnregister", {c, n}); }
TRAP68(0xA35A, FtrPtrNew) {
    uint32_t creator = p.l(); uint16_t num = p.w(); uint32_t size = p.l(), newPtrP = p.l();
    uint32_t q = heap::alloc(size, true);
    if (!q) return memErrNotEnoughSpace;
    ftr_set(creator, num, q);
    if (newPtrP) wb32(newPtrP, q);
    return 0;
}
TRAP68(0xA35B, FtrPtrFree) { uint32_t c = p.l(); uint16_t n = p.w(); return arm("FtrPtrFree", {c, n}); }

// Marshal the classic 68k EventType to/from the existing host event queue.
static uint32_t active_form = 0;
static std::map<uint32_t,uint32_t> classic_handlers;
static std::map<uint16_t,uint32_t> classic_forms;
// A classic 68k application (no TNA code #1) sees the pen in standard coordinates, as on Palm OS 5
// with a high-density screen: EvtGetPen scales the native point (the 1.1 ROM keeps EvtGetPenNative,
// Boot 802, for native points), so on the Zodiac's 144 dpi screen 480x320 becomes 240x160.
static bool classic_app() {
    static Db* cached = nullptr;
    static bool classic = false;
    if (app_db != cached) { cached = app_db; classic = app_db && !tna::has_native_code(app_db, 1); }
    return classic;
}
static int16_t classic_pen_coord(int16_t v) { return classic_app() ? (int16_t)(v * 72 / 144) : v; }
TRAP68(0xA11E, EvtGetPen) {
    uint32_t x=p.l(),y=p.l(),down=p.l();
    host_pump();
    if(x) wb16(x,classic_pen_coord(g_input.pen_x));
    if(y) wb16(y,classic_pen_coord(g_input.pen_y));
    if(down) w8(down,g_input.pen_down);
    return 0;
}
TRAP68(0xA11D, EvtGetEvent) {
    uint32_t ep=p.l(); int32_t ticks=(int32_t)p.l();
    Scratch t;
    uint32_t ms=ticks<0 ? (uint32_t)-1 : (uint32_t)std::min<int64_t>((int64_t)ticks*10, INT32_MAX);
    arm("EvtGetEvent",{t.at(0),ms});
    const auto src=t.at(0); uint16_t kind=r16(src);
    if (g.opt.trace && (kind==1 || kind==2 || kind==4)) LOG("classic input event %u xy=%u,%u chr=%04x",kind,r16(src+4),r16(src+6),r16(src+8));
    mem_fill(ep,0,24);
    wb16(ep,kind); w8(ep+2,r8(src+2)); w8(ep+3,r8(src+3));
    const bool pen = kind==1 || kind==2 || kind==3;
    auto coord=[&](int i){auto v=r16(src+i);return pen?uint16_t(classic_pen_coord(v)):v;};
    for (int i=4; i<8; i+=2) wb16(ep+i,coord(i));
    if (kind==5 || kind==6) { wb32(ep+8,r32(src+8)); wb32(ep+12,r32(src+12)); }
    else for (int i=8; i<16; i+=2) wb16(ep+i,kind==2?coord(i):r16(src+i));
    return 0;
}
TRAP68(0xA0A9, SysHandleEvent) {
    uint32_t ep=p.l(); Scratch t;
    w16(t.at(0),rb16(ep)); w16(t.at(1),0);
    w16(t.at(0)+8, rb16(ep+8));
    return arm("SysHandleEvent",{t.at(0)});
}
TRAP68(0xA1BF, MenuHandleEvent) {
    uint32_t menu=p.l(), ev=p.l(), err=p.l(); Scratch t;
    w16(t.at(0),rb16(ev)); uint32_t r=arm("MenuHandleEvent",{menu,t.at(0),err?t.at(4):0});
    t.out16(4,err); return r;
}
TRAP68(0xA2A2, KeyCurrentState) { return arm("KeyCurrentState",{}); }
TRAP68(0xA19B, FrmGotoForm) { uint16_t id=p.w(); LOG("68k: queue form %u", id); palm_queue_form(id); return 0; }
TRAP68(0xA16F, FrmInitForm) {
    uint16_t id=p.w(); auto& f=classic_forms[id];
    if (!f && find_res(app_db, "tFRM", id)) f=heap::alloc(128,true);
    return f;
}
TRAP68(0xA173, FrmGetActiveForm) { return active_form; }
TRAP68(0xA174, FrmSetActiveForm) { active_form=p.l(); return 0; }
TRAP68(0xA17E, FrmGetFormPtr) { auto i=classic_forms.find(p.w()); return i==classic_forms.end()?0:i->second; }
// Classic forms are full-screen stand-ins: their window is the display window.
TRAP68(0xA17C, FrmGetWindowHandle) {
    uint32_t f = p.l();
    for (auto& kv : classic_forms) if (kv.second == f && f) return ui_display_window();
    return 0;
}
TRAP68(0xA19F, FrmSetEventHandler) { uint32_t f=p.l(); classic_handlers[f]=p.l(); return 0; }
TRAP68(0xA1A1, FrmCloseAllForms) {
    for (auto kv:classic_forms) if(kv.second && heap::valid(kv.second)) heap::free(kv.second);
    classic_forms.clear(); classic_handlers.clear(); active_form=0;
    return 0;
}
uint32_t classic_form_callback(uint32_t ev) {
    auto it=classic_handlers.find(active_form);
    if (g.opt.trace && rb16(ev)) LOG("classic form event: %u form %08x handler %08x",rb16(ev),active_form,it==classic_handlers.end()?0:it->second);
    return it==classic_handlers.end()?0:it->second;
}
TRAP68(0xA1A0, FrmDispatchEvent) { p.l(); return 0; }
TRAP68(0xA2D1, PrefGetPreference) { return arm("PrefGetPreference",{p.w()}); }
TRAP68(0xA2D3, PrefGetAppPreferences) {
    uint32_t creator=p.l(); uint16_t id=p.w(); uint32_t out=p.l(), size=p.l(); uint8_t saved=p.b();
    Scratch t; if(size) w16(t.at(0),rb16(size));
    uint32_t r=arm("PrefGetAppPreferences",{creator,id,out,size?t.at(0):0,saved});
    t.out16(0,size); return r;
}

// ---- memory -----------------------------------------------------------------------------
TRAP68(0xA011, MemChunkNew) { p.w(); uint32_t size = p.l(); return heap::alloc(size); }
TRAP68(0xA012, MemChunkFree) { uint32_t q = p.l(); if (q) heap::free(q); return 0; }
TRAP68(0xA013, MemPtrNew) { return heap::alloc(p.l()); }
TRAP68(0xA01E, MemHandleNew) { return heap::new_handle(p.l()); }
TRAP68(0xA02B, MemHandleFree) { uint32_t h = p.l(); if (h) heap::free_handle(h); return 0; }
TRAP68(0xA021, MemHandleLock) { return arm("MemHandleLock", {p.l()}); }
TRAP68(0xA022, MemHandleUnlock) { return arm("MemHandleUnlock", {p.l()}); }
TRAP68(0xA035, MemPtrUnlock) { uint32_t q = p.l(); uint32_t h = heap::recover_handle(q); if (h) heap::unlock(h); return 0; }
TRAP68(0xA014, MemPtrRecoverHandle) { return heap::recover_handle(p.l()); }
TRAP68(0xA027, MemSet) { uint32_t d = p.l(), n = p.l(); uint8_t v = p.b(); mem_fill(d, v, n); return 0; }
TRAP68(0xA026, MemMove) { uint32_t d = p.l(), s = p.l(), n = p.l(); return arm("MemMove", {d, s, n}); }
TRAP68(0xA02D, MemHandleSize) { return arm("MemHandleSize",{p.l()}); }
TRAP68(0xA02F, MemHandleHeapID) { p.l(); return 0; } // the emulated system uses one dynamic heap
TRAP68(0xA00B, MemHeapFreeBytes) {
    uint16_t id = p.w(); uint32_t freeP = p.l(), maxP = p.l();
    Scratch t;
    uint32_t r = arm("MemHeapFreeBytes", {id, freeP ? t.at(0) : 0, maxP ? t.at(1) : 0});
    t.out32(0, freeP); t.out32(1, maxP);
    return r;
}
TRAP68(0xA2CF, KeySetMask) { return arm("KeySetMask", {p.l()}); }
TRAP68(0xA00E, MemHeapCompact) { return 0; }
// MemCardInfo(cardNo, cardNameP, manufNameP, versionP, crDateP, romSizeP, ramSizeP, freeBytesP).
// Name, maker, version and date come from the ROM's card header ("PalmCard", "Tapwave, Inc.").
TRAP68(0xA004, MemCardInfo) {
    uint16_t card = p.w();
    uint32_t nameP = p.l(), manufP = p.l(), versionP = p.l(), dateP = p.l();
    uint32_t romP = p.l(), ramP = p.l(), freeP = p.l();
    if (card) return memErrInvalidParam;
    auto str = [](uint32_t dst, const char* s) {
        if (dst) mem_write(dst, s, (uint32_t)strnlen(s, 31) + 1);
    };
    const uint8_t* rom = g.rom;
    char name[32] = "PalmCard", manuf[32] = "Tapwave, Inc.";
    uint16_t version = 1;
    uint32_t date = 0;
    if (rom) {
        memcpy(name, rom + 0x10, 31); memcpy(manuf, rom + 0x30, 31);
        memcpy(&version, rom + 0x50, 2); memcpy(&date, rom + 0x54, 4);
    }
    str(nameP, name); str(manufP, manuf);
    if (versionP) wb16(versionP, version);
    if (dateP) wb32(dateP, date);
    if (romP) wb32(romP, layout::ROM_SIZE);
    if (ramP) wb32(ramP, layout::RAM_SIZE);
    if (freeP) wb32(freeP, heap::free_bytes());
    return 0;
}

// ---- data manager -----------------------------------------------------------------------
TRAP68(0xA041, DmCreateDatabase) {
    uint16_t card=p.w(); uint32_t name=p.l(), creator=p.l(), type=p.l(); uint8_t res=p.b();
    if(card) return sysErrParamErr;
    return arm("DmCreateDatabase",{name,creator,type,res});
}
TRAP68(0xA051, DmSetRecordInfo) {
    uint32_t db=p.l(); uint16_t index=p.w(); uint32_t attr=p.l(), uid=p.l(); Scratch t;
    if(attr) w16(t.at(0),rb16(attr));
    if(uid) w32(t.at(1),rb32(uid));
    return arm("DmSetRecordInfo",{db,index,attr?t.at(0):0,uid?t.at(1):0});
}
TRAP68(0xA049, DmOpenDatabase) {
    uint16_t card=p.w(); uint32_t id=p.l(); uint16_t mode=p.w();
    return card?0:arm("DmOpenDatabase",{id,mode});
}
TRAP68(0xA04A, DmCloseDatabase) { return arm("DmCloseDatabase",{p.l()}); }
TRAP68(0xA04E, DmGetLastErr) { return arm("DmGetLastErr",{}); }
TRAP68(0xA04F, DmNumRecords) { return arm("DmNumRecords",{p.l()}); }
TRAP68(0xA046, DmDatabaseInfo) {
    uint16_t card=p.w(); uint32_t id=p.l(), name=p.l();
    uint32_t ps[10]; for(auto& q:ps) q=p.l();
    if(card || !id) return sysErrParamErr;
    uint32_t tmp=heap::alloc(40,true); if(!tmp) return memErrNotEnoughSpace;
    uint32_t q[10]={};
    for(int i=0;i<10;++i) if(ps[i]) q[i]=tmp+4*i;
    uint32_t result=arm("DmDatabaseInfo",{id,name,q[0],q[1],q[2],q[3],q[4],q[5],q[6],q[7],q[8],q[9]});
    if(!result) for(int i=0;i<10;++i) if(ps[i]) {
      if(i<2) wb16(ps[i],r16(q[i])); else wb32(ps[i],r32(q[i]));
    }
    heap::free(tmp); return result;
}
TRAP68(0xA047, DmSetDatabaseInfo) {
    uint16_t card=p.w(); uint32_t id=p.l(), name=p.l();
    uint32_t ps[10]; for(auto& q:ps) q=p.l();
    if(card || !id) return sysErrParamErr;
    uint32_t tmp=heap::alloc(40,true); if(!tmp) return memErrNotEnoughSpace;
    uint32_t q[10]={};
    for(int i=0;i<10;++i) if(ps[i]) {
      q[i]=tmp+4*i;
      if(i<2) w16(q[i],rb16(ps[i])); else w32(q[i],rb32(ps[i]));
    }
    uint32_t result=arm("DmSetDatabaseInfo",{id,name,q[0],q[1],q[2],q[3],q[4],q[5],q[6],q[7],q[8],q[9]});
    heap::free(tmp); return result;
}
TRAP68(0xA07B, DmFindRecordByID) {
    uint32_t db=p.l(), uid=p.l(), idx=p.l(); Scratch t;
    uint32_t r=arm("DmFindRecordByID",{db,uid,idx?t.at(0):0});
    if(!r) t.out16(0,idx);
    return r;
}
TRAP68(0xA055, DmNewRecord) {
    uint32_t db=p.l(), idx=p.l(), n=p.l(); Scratch t;
    if(idx) w16(t.at(0),rb16(idx));
    uint32_t r=arm("DmNewRecord",{db,idx?t.at(0):0,n});
    t.out16(0,idx); return r;
}
TRAP68(0xA056, DmRemoveRecord) { uint32_t db=p.l(); return arm("DmRemoveRecord",{db,p.w()}); }
TRAP68(0xA05B, DmQueryRecord) { uint32_t db=p.l(); return arm("DmQueryRecord",{db,p.w()}); }
TRAP68(0xA05C, DmGetRecord) { uint32_t db=p.l(); return arm("DmGetRecord",{db,p.w()}); }
TRAP68(0xA05D, DmResizeRecord) { uint32_t db=p.l(); uint16_t idx=p.w(); return arm("DmResizeRecord",{db,idx,p.l()}); }
TRAP68(0xA05E, DmReleaseRecord) { uint32_t db=p.l(); uint16_t idx=p.w(); return arm("DmReleaseRecord",{db,idx,p.b()}); }


TRAP68(0xA045, DmFindDatabase) {
    uint16_t card=p.w(); uint32_t name=p.l(); return card?0:arm("DmFindDatabase",{name});
}
TRAP68(0xA060, DmGet1Resource) { uint32_t t = p.l(); uint16_t id = p.w(); return arm("DmGet1Resource", {t, id}); }
TRAP68(0xA05F, DmGetResource) { uint32_t t = p.l(); uint16_t id = p.w(); return arm("DmGetResource", {t, id}); }
TRAP68(0xA061, DmReleaseResource) { p.l(); return 0; }
TRAP68(0xA076, DmWrite) {
    uint32_t rec = p.l(), off = p.l(), src = p.l(), n = p.l();
    return arm("DmWrite", {rec, off, src, n});
}
TRAP68(0xA078, DmGetNextDatabaseByTypeCreator) {
    uint8_t fresh = p.b(); uint32_t stateP = p.l(), type = p.l(), creator = p.l(); uint8_t latest = p.b();
    uint32_t cardP = p.l(), dbIDP = p.l();
    uint32_t out = heap::alloc(4, true);
    uint32_t r = arm("DmGetNextDatabaseByTypeCreator", {fresh, stateP, type, creator, latest, out});
    if (cardP) wb16(cardP, 0);
    if (dbIDP) wb32(dbIDP, r32(out));
    heap::free(out);
    return r;
}

// ---- window / bitmap / pen input ----------------------------------------------------------
TRAP68(0xA1C4, RctSetRectangle) {
    uint32_t r=p.l();
    for (int i=0;i<8;i+=2) wb16(r+i,p.w());
    return 0;
}
static std::map<int,uint32_t> classic_palette;
static uint32_t classic_color(int index) {
    auto it=classic_palette.find(index);
    return it==classic_palette.end()?gfx::palm_index_rgb(index):it->second;
}
TRAP68(0xA39E, WinRGBToIndex) {
    uint32_t rgb=p.l();
    if (!rgb || classic_palette.empty()) return arm("WinRGBToIndex",{rgb});
    int best=0, dist=INT32_MAX;
    for(int i=0;i<256;++i) {
        uint32_t c=classic_color(i);
        int dr=(int)(c>>16)-r8(rgb+1), dg=(int)((c>>8)&255)-r8(rgb+2), db=(int)(c&255)-r8(rgb+3);
        int d=dr*dr+dg*dg+db*db;
        if(d<dist) { best=i; dist=d; }
    }
    return best;
}
TRAP68(0xA3DD, BmpCreate) {
    uint16_t w=p.w(), h=p.w(); uint8_t depth=p.b();
    uint32_t ct=p.l(), err=p.l();
    if (g.opt.trace) LOG("68k bitmap create %u x %u depth %u ct=%08x err=%08x",w,h,depth,ct,err);
    if (!w || !h || w>2048 || h>2048 || (depth!=1 && depth!=2 && depth!=4 && depth!=8 && depth!=16)) {
        if(err) wb16(err,sysErrParamErr);
        return 0;
    }
    uint32_t colors=ct?rb16(ct):0;
    if(colors>256) { if(err) wb16(err,sysErrParamErr); return 0; }
    uint32_t extra=ct?2+4*colors:0;
    uint32_t stride=((w*depth+15)/16)*2, b=heap::alloc(16+extra+stride*h,true);
    if (!b) { if(err) wb16(err,memErrNotEnoughSpace); return 0; }
    wb16(b,w); wb16(b+2,h); wb16(b+4,stride); w8(b+8,depth); w8(b+9,2); w8(b+13,0xff);
    if(extra) { wb16(b+6,0x4000); mem_write(b+16,host_ptr(ct,extra),extra); }
    if(err) wb16(err,0);
    return b;
}
TRAP68(0xA3DE, BmpDelete) { uint32_t b=p.l(); if(heap::valid(b) && b!=screen_bmp) heap::free(b); return 0; }
TRAP68(0xA200, WinGetDisplayWindow) { return ui_display_window(); }
TRAP68(0xA3A2, WinGetBitmap) {
    p.l();
    if (!screen_bmp) screen_bmp = heap::alloc(32, true);
    // BitmapType v3 header (big endian, as a 68k app sees it): width, height, rowBytes,
    // flags, pixelSize, version, size, pixelFormat, ...
    uint32_t o = arm("SysGetOrientation", {});
    int w = SCREEN_W, h = SCREEN_H;
    if (o == 1 || o == 3) std::swap(w, h);
    wb16(screen_bmp + 0, (uint16_t)w); wb16(screen_bmp + 2, (uint16_t)h); wb16(screen_bmp + 4, (uint16_t)(w * 2));
    wb16(screen_bmp + 6, 0); w8(screen_bmp + 8, 16); w8(screen_bmp + 9, 3);
    return screen_bmp;
}
TRAP68(0xA376, BmpGetBits) {
    uint32_t bmp = p.l();
    if(g.opt.trace) LOG("BmpGetBits(%08x) screen=%08x",bmp,screen_bmp);
    if (bmp && bmp == screen_bmp) return host_screen_addr();
    if (bmp && heap::valid(bmp) && heap::size(bmp)>=16 && r8(bmp+9)==2) return bmp+16+((rb16(bmp+6)&0x4000)?2+rb16(bmp+16)*4:0);
    LOG("68k: BmpGetBits(%08x) on an unsupported bitmap", bmp);
    return 0;
}
TRAP68(0xA470, PinsDispatch) {
    switch (p.sel) {
        case 0: return arm("PINSetInputAreaState", {p.w()});
        case 1: return arm("PINGetInputAreaState", {});
        case 2: return arm("PINSetInputTriggerState", {p.w()});
        case 3: return arm("PINGetInputTriggerState", {});
        case 16: return arm("StatHide", {});
        case 17: return arm("StatShow", {});
        case 19: return arm("SysGetOrientation", {});
        case 20: return arm("SysSetOrientation", {p.w()});
        case 21: return arm("SysGetOrientationTriggerState", {});
        case 22: return arm("SysSetOrientationTriggerState", {p.w()});
        // The Pen Input Area never resizes the display here: accept the constraints and policy.
        case 13: return 0;   // WinSetConstraintsSize(winH, minH, prefH, maxH, minW, prefW, maxW)
        case 14: return 0;   // FrmSetDIAPolicyAttr(formP, diaPolicy)
    }
    unimplemented(("PinsDispatch selector " + std::to_string(p.sel)).c_str(), 0x10000 | p.sel);
    return 0;
}

TRAP68(0xA33E, WinScreenMode) {
    uint8_t op = p.b(); uint32_t wP = p.l(), hP = p.l(), dP = p.l(), cP = p.l();
    Scratch t;   // the ARM side reads the inputs (Set, GetSupported*) in host byte order
    if (wP) w32(t.at(0), rb32(wP));
    if (hP) w32(t.at(1), rb32(hP));
    if (dP) w32(t.at(2), rb32(dP));
    if (cP) w8(t.at(3), r8(cP));
    uint32_t r = arm("WinScreenMode", {op, wP ? t.at(0) : 0, hP ? t.at(1) : 0, dP ? t.at(2) : 0, cP ? t.at(3) : 0});
    if (op == 0 || op == 1 || op == 4 || op == 5) { t.out32(0, wP); t.out32(1, hP); t.out32(2, dP); t.out8(3, cP); }
    return r;
}
TRAP68(0xA20B, WinGetDisplayExtent) {
    uint32_t xP = p.l(), yP = p.l();
    Scratch t;
    arm("WinGetBounds", {0, t.p});
    if (xP) wb16(xP, r16(t.p + 4));
    if (yP) wb16(yP, r16(t.p + 6));
    return 0;
}
TRAP68(0xA39D, WinPalette) {
    uint8_t op=p.b(); int16_t start=(int16_t)p.w(); uint16_t entries=p.w(); uint32_t ptr=p.l();
    if(g.opt.trace) LOG("68k palette op=%u start=%d n=%u",op,start,entries);
    if(op==2) { classic_palette.clear(); return 0; }
    if(op>1 || !ptr || entries>256 || start<-1 || (start>=0 && start+entries>256)) return sysErrParamErr;
    for(uint32_t i=0;i<entries;++i) {
        uint32_t color=ptr+4*i;
        uint8_t index=start<0?r8(color):(uint8_t)(start+i);
        if(op==0) {
            uint32_t c=classic_color(index); w8(color,index);
            w8(color+1,c>>16); w8(color+2,c>>8); w8(color+3,c);
        } else classic_palette[index]=(r8(color+1)<<16)|(r8(color+2)<<8)|r8(color+3);
    }
    return 0;
}
TRAP68(0xA3EC, HighDensityDispatch) {
    switch (p.sel) {
        case 8: return arm("WinSetCoordinateSystem", {p.w()});
        case 9: return arm("WinGetCoordinateSystem", {});
        case 14: {   // WinScreenGetAttribute(selector, UInt32* attrP)
            uint8_t sel = p.b(); uint32_t attrP = p.l();
            Scratch t;
            uint32_t r = arm("WinScreenGetAttribute", {sel, t.at(0)});
            t.out32(0, attrP);
            return r;
        }
    }
    unimplemented(("HighDensityDispatch selector " + std::to_string(p.sel)).c_str(), 0x30000 | p.sel);
    return 0;
}
// A minimal form so launchers can show (and remove) a splash form.
TRAP68(0xA32B, FrmNewForm) { return heap::alloc(64, true); }
TRAP68(0xA171, FrmDrawForm) { return 0; }
TRAP68(0xA170, FrmDeleteForm) { uint32_t f = p.l(); if (heap::valid(f)) heap::free(f); return 0; }

// VFS Manager (FileSystemDispatch, selector in d2)
TRAP68(0xA348, FileSystemDispatch) {
    switch (p.sel) {
        case 19: { uint16_t vol = p.w(); uint32_t name = p.l(); return arm("VFSDirCreate", {vol, name}); }
        case 22: return 0;   // VFSRegisterDefaultDirectory: no default directories are tracked
        case 27: {   // VFSVolumeEnumerate(UInt16* volRefNumP, UInt32* volIteratorP)
            uint32_t volP = p.l(), itP = p.l();
            Scratch t;
            if (itP) w32(t.at(1), rb32(itP));
            uint32_t r = arm("VFSVolumeEnumerate", {t.at(0), t.at(1)});
            t.out16(0, volP);
            t.out32(1, itP);
            return r;
        }
    }
    char buf[64];
    snprintf(buf, sizeof buf, "FileSystemDispatch selector %u", p.sel);
    unimplemented(buf, 0x40000 | p.sel);
    return sysErrParamErr;
}

// ---- misc ---------------------------------------------------------------------------------
// 68k code sees the classic 100 Hz tick (TNA code gets 1000 Hz through TwGlue).
TRAP68(0xA0F5, TimGetSeconds) { return arm("TimGetSeconds",{}); }
TRAP68(0xA0F7, TimGetTicks) { return uptime_ms() / 10; }
TRAP68(0xA2E9, SysTicksPerSecond) { return 100; }
// SysBatteryInfo(set, warnP, criticalP, shutdownP, maxTicksP, kindP, pluggedInP, percentP):
// the TwGlue version, with the 16- and 32-bit outputs converted to 68k byte order.
TRAP68(0xA324, SysBatteryInfo) {
    uint8_t set = p.b();
    uint32_t warnP = p.l(), critP = p.l(), shutP = p.l(), ticksP = p.l(), kindP = p.l(), plugP = p.l(), pctP = p.l();
    Scratch t;
    if (set) {
        if (warnP) w16(t.at(0), rb16(warnP));
        if (critP) w16(t.at(1), rb16(critP));
        if (shutP) w16(t.at(2), rb16(shutP));
        if (ticksP) w32(t.at(3), rb32(ticksP));
    }
    uint32_t r = arm("SysBatteryInfo", {set, warnP ? t.at(0) : 0, critP ? t.at(1) : 0, shutP ? t.at(2) : 0,
                                         ticksP ? t.at(3) : 0, kindP, plugP, pctP});
    if (!set) { t.out16(0, warnP); t.out16(1, critP); t.out16(2, shutP); t.out32(3, ticksP); }
    return r;
}
TRAP68(0xA0C2, SysRandom) {   // Palm OS linear congruential generator, 0..sysRandomMax
    static uint32_t seed = 1;
    int32_t ns = (int32_t)p.l();
    if (ns) seed = (uint32_t)ns;
    seed = seed * 0x015A4E35u + 1;
    return (seed >> 16) & 0x7FFF;
}
TRAP68(0xA355, SysNotifyBroadcast) { p.l(); return 0; }
TRAP68(0xA0C0, SysSetAutoOffTime) { return 0; }
TRAP68(0xA130, EvtResetAutoOffTimer) { return 0; }
TRAP68(0xA2A9, DlkGetSyncInfo) {
    uint32_t succP = p.l(), lastP = p.l(), stateP = p.l(), nameP = p.l(), logP = p.l(), logLenP = p.l();
    if (succP) wb32(succP, 0);
    if (lastP) wb32(lastP, 0);
    if (stateP) w8(stateP, 0);
    if (nameP) wstr(nameP, "Ecliptic");   // HotSync user name
    if (logP) w8(logP, 0);
    if (logLenP) wb16(logLenP, 0);
    return 0;
}
TRAP68(0xA0C5, StrCopy) { uint32_t d = p.l(), s = p.l(); return arm("StrCopy", {d, s}); }
TRAP68(0xA0C6, StrCat) { uint32_t d = p.l(), s = p.l(); return arm("StrCat", {d, s}); }
TRAP68(0xA0C7, StrLen) { return arm("StrLen", {p.l()}); }

TRAP68(0xA462, SndPlayResource) {
    uint32_t ptr=p.l(), vol=p.l(), flags=p.l();
    return arm("SndPlayResource",{ptr,vol,flags});
}

// ---- native code --------------------------------------------------------------------------
TRAP68(0xA45A, PceNativeCall) {
    uint32_t fn = p.l(), userData = p.l();
    if (!fn) { LOG("68k: PceNativeCall(NULL)"); return 0; }
    return tna::run(fn, userData);
}
// TwSecGetFunctions from 68k code returns a table of 68k-callable functions: big-endian
// pointers to stubs "trap #15; dc.w 0xAF0n; rts" handled by the pseudo-traps below. Every
// verification succeeds, as with the ARM table (misc.cpp).
static uint32_t sec_table_68k() {
    static uint32_t table = 0;
    if (table) return table;
    table = sys_area_alloc(9 * 4);
    uint32_t stubs = heap::alloc(8 * 6, true);
    wb32(table, 1);   // version
    for (int i = 0; i < 8; i++) {
        uint32_t st = stubs + i * 6;
        wb16(st, 0x4E4F); wb16(st + 2, (uint16_t)(0xAF00 + i)); wb16(st + 4, 0x4E75);
        wb32(table + 4 + i * 4, st);
    }
    return table;
}
TRAP68(0xAF00, TwSecGetPublicKey) { uint32_t k = p.l(); if (k) mem_fill(k, 0, 162); return 0; }
TRAP68(0xAF01, TwSecGetHardwareId) {
    uint32_t id = p.l();
    if (id) for (uint32_t i = 0; i < 128; i++) w8(id + i, (uint8_t)(0x5A ^ i));
    return 0;
}
TRAP68(0xAF02, TwSecVerifyDatabase) { return 1; }
TRAP68(0xAF03, TwSecVerifyCurrentApp) { return 1; }
TRAP68(0xAF04, TwSecVerifyMemory) { return 1; }
TRAP68(0xAF05, TwSecFailureReset) { LOG("!! 68k TwSecFailureReset"); g.quit = true; return 0; }
TRAP68(0xAF06, TwSecVerifyDatabaseWithKey) { return 1; }
TRAP68(0xAF07, TwSecVerifyPointerOwnership) { return 1; }

// OEMDispatch2 is the Tapwave TAL dispatcher (TwTraps.h): selector in d2.
TRAP68(0xA443, TwDispatch) {
    if (p.sel==270) {
        uint32_t output=p.l(), name=p.l(), mode=p.l(); Scratch t;
        uint32_t r=arm("TwInputOpen",{t.at(0),name,mode}); t.out32(0,output); return r;
    }
    if (p.sel==271) return arm("TwInputClose",{p.l()});
    if (p.sel==272) return arm("TwInputActivate",{p.l()});
    if (p.sel==273) return arm("TwInputDeactivate",{p.l()});
    if (p.sel==279 || p.sel==282) {
        uint32_t h=p.l(), ptr=p.l(), n=p.l();
        if (n>4096 || (n&3) || (!ptr && n)) return sysErrParamErr;
        Scratch scratch; uint32_t buf=n>64?heap::alloc(n,true):scratch.at(0);
        if (!buf) return memErrNotEnoughSpace;
        if(p.sel==279) for(uint32_t i=0;i<n;i+=4) w32(buf+i,rb32(ptr+i));
        uint32_t r=arm(p.sel==279?"TwInputSetFormat":"TwInputPoll",{h,buf,n});
        if(p.sel==282 && !r) for(uint32_t i=0;i<n;i+=4) wb32(ptr+i,r32(buf+i));
        if (n>64) heap::free(buf);
        return r;
    }
    if (p.sel == 388) {   // TwLoadModule(dbType, dbCreator, rsrcType, rsrcID, flags, entryP)
        uint32_t type = p.l(), creator = p.l(), rtype = p.l(), rid = p.l(), flags = p.l(), entryP = p.l();
        Db* db = app_db;
        if (type || creator) {
            db = nullptr;
            for (Db* d : dm::all()) if (!d->deleted && (!type || d->type == type) && (!creator || d->creator == creator)) db = d;
        }
        LOG("68k: TwLoadModule('%s', %u, flags %x)", db ? db->name.c_str() : "?", rid, flags);
        if (!db || rid > 0xFFFF) return sysErrParamErr;
        if (!(flags & 1)) LOG("68k: TwLoadModule without twLoadFlagTNA is treated as a TNA load");
        uint32_t entry = tna::load(db, rtype, (uint16_t)rid);
        if (!entry) return sysErrLibNotFound;
        if (entryP) wb32(entryP, entry);
        if (flags & 2) tna::run(entry, 0);   // twLoadFlagQuickRun
        return 0;
    }
    if (p.sel == 389) return 0;   // TwUnloadModule
    if (p.sel == 358) return sec_table_68k();   // TwSecGetFunctions
    char buf[96];
    snprintf(buf, sizeof buf, "TwDispatch selector %u %s", p.sel, tw_selector_name(p.sel));
    unimplemented(buf, 0x20000 | p.sel);
    return 0;
}

namespace m68k {

void init() {
    uc_err e = uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &m);
    if (e) { LOG("uc_open(m68k): %s", uc_strerror(e)); m = nullptr; return; }
    uc_ctl_set_cpu_model(m, UC_CPU_M68K_M68040);
    map_shared(LOWMEM_BASE, LOWMEM_SIZE, g.lowmem);
    map_shared(RAM_BASE, RAM_SIZE, g.ram);
    map_shared(ROM_BASE, ROM_SIZE, g.rom);
    map_shared(VRAM_BASE, VRAM_SIZE, g.vram);
    map_shared(TRAP_BASE, TRAP_SIZE, g.trap);
    uc_hook h1, h2;
    uc_hook_add(m, &h1, UC_HOOK_INTR, (void*)hook_intr, nullptr, 1, 0);
    uc_hook_add(m, &h2, UC_HOOK_MEM_INVALID, (void*)hook_bad_mem, nullptr, 1, 0);
    // Supervisor mode, as Palm OS runs applications. SR first: writing it switches stacks.
    set_mreg(UC_M68K_REG_SR, 0x2000);
    uint32_t stack = heap::alloc(STACK_68K_SIZE, true);
    stack_top = stack + STACK_68K_SIZE - 16;
    set_mreg(UC_M68K_REG_A7, stack_top);
    wb16(RETURN_68K, 0x4E71);   // nop: never executed, emulation stops here
}

bool faulted() { return fault; }

bool run_app(Db* app) {
    if (!m) return false;
    app_db = app;
    code1_h = find_res(app, "code", 1);
    code0_h = find_res(app, "code", 0);
    if (!code1_h) return false;
    app_ref = dm::open(app, 1);
    uint32_t entry = heap::deref(code1_h);
    LOG("68k: running code #1 (%u bytes at %08x)", heap::size(entry), entry);
    uint32_t r = call_function(entry, nullptr, 0, false);
    LOG("68k: PilotMain returned %u", r);
    return true;
}

uint32_t call68k(uint32_t trapOrFunction, uint32_t argsP, uint32_t sizeAndWantA0) {
    if (!m) return 0;
    bool wantA0 = sizeAndWantA0 & 0x10000000;   // kPceNativeWantA0
    uint32_t n = sizeAndWantA0 & 0x0FFFFFFF;
    std::vector<uint8_t> args(n);
    if (n) mem_read(argsP, args.data(), n);
    if (trapOrFunction <= 0xFFF) {
        // A system trap: run the host implementation on a copy of the arguments.
        uint16_t num = (uint16_t)(0xA000 | trapOrFunction);
        uint32_t sp = (depth ? mreg(UC_M68K_REG_A7) - 64 : stack_top) - n;
        sp &= ~3u;
        if (n) mem_write(sp, args.data(), n);
        return dispatch(num, sp, 0);
    }
    return call_function(trapOrFunction, args.data(), n, wantA0);
}

}  // namespace m68k
