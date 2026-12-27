// The cheats use what the game has for its own scripts and mission list, on the players' ships alone.
#include "game/cheats.h"

#include <chrono>
#include <cstring>
#include <string>

#include "common/options.h"

namespace {

using Clock = std::chrono::steady_clock;
using kernel::CallGuest;
using kernel::R32;
using kernel::W32;

constexpr uint32_t kObjects = 0x0034401C;       // the engine's list of objects; its method at +0x60 finds one by name
constexpr uint32_t kScripts = 0x0033FA80;       // the script engine
constexpr uint32_t kRunScript = 0x00078F8C;     // its method for a line of script
constexpr uint32_t kDynamicCast = 0x00202EBD;   // the C++ runtime's, null when it is no such class
constexpr uint32_t kGameObject = 0x002EADC8;    // CGameObject
constexpr uint32_t kCraft = 0x002EBF14;         // CCraft, a ship
constexpr uint32_t kRechargeWeapons = 0x000D4F5B;  // a ship's method, the script command of the name
constexpr const char* kPlayers[] = {"_player", "_player2"};

Clock::time_point g_loading;

// a string of the title's on the guest's stack, for the calls inside a scope: where it begins and ends, and its memory
class Text {
public:
    Text(X86Context& ctx, const std::string& s) : ctx_(ctx), esp_(ctx.esp) {
        ctx.esp = (ctx.esp - uint32_t(s.size()) - 16) & ~3u;
        uint32_t chars = ctx.esp + 12;
        std::memcpy(kernel::HostPtr(chars), s.c_str(), s.size() + 1);
        W32(ctx.esp, chars);
        W32(ctx.esp + 4, chars + uint32_t(s.size()));
        W32(ctx.esp + 8, chars + uint32_t(s.size()) + 1);
        at = ctx.esp;
    }
    ~Text() { ctx_.esp = esp_; }
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;
    uint32_t at;

private:
    X86Context& ctx_;
    uint32_t esp_;
};

uint32_t CallMethod(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    uint32_t result = CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return result;
}

// null while there is none
uint32_t Ship(X86Context& ctx, const char* player) {
    uint32_t objects = R32(kObjects);
    if (!objects) return 0;
    Text name(ctx, player);
    uint32_t object = CallMethod(ctx, objects, R32(R32(objects) + 0x60), {name.at});
    return object ? CallGuest(ctx, kDynamicCast, {object, 0, kGameObject, kCraft, 0}) : 0;
}

void SetInvincible(X86Context& ctx, const char* player, bool on) {
    uint32_t scripts = R32(kScripts);
    if (!scripts) return;
    Text line(ctx, std::string("set ") + player + ".invincible = " + (on ? "true" : "false"));
    CallMethod(ctx, scripts, kRunScript, {line.at});
}

}  // namespace

void cheats::Loading() { g_loading = Clock::now(); }

void cheats::Step(X86Context& ctx) {
    static bool was_invincible = false;
    static Clock::time_point next;
    if (!g_options.invincible && !g_options.full_weapons && !was_invincible) return;
    // a few times a second does, and not while a mission's objects are being made
    Clock::time_point now = Clock::now();
    if (now < next || now - g_loading < std::chrono::seconds(2)) return;
    next = now + std::chrono::milliseconds(250);
    bool invincible = g_options.invincible;
    for (const char* player : kPlayers) {
        uint32_t ship = Ship(ctx, player);
        if (!ship) continue;
        if (g_options.full_weapons) CallMethod(ctx, ship, kRechargeWeapons, {0});
        if (invincible || was_invincible) SetInvincible(ctx, player, invincible);
    }
    was_invincible = invincible;
}

// The mission list's questions (thiscall on it, ret 4, the answer in al), asked for a script each: is this bonus
// mission, or this training mission, open
X86_EXTERN_FUNC(__imp__sub_0007CA50);
X86_FUNC(sub_0007CA50) {
    __imp__sub_0007CA50(ctx, base);
    if (g_options.all_missions) ctx.eax = (ctx.eax & ~0xFFu) | 1;
}

X86_EXTERN_FUNC(__imp__sub_0007C71B);
X86_FUNC(sub_0007C71B) {
    __imp__sub_0007C71B(ctx, base);
    if (g_options.all_missions) ctx.eax = (ctx.eax & ~0xFFu) | 1;
}

// The first story mission not completed (thiscall; a string for its name, a byte set when all are; ret 8). For the
// scripts (the call at 0x000806D6) all are; the game's own callers get the truth, so what is saved is what was earned.
X86_EXTERN_FUNC(__imp__sub_0007D5F1);
X86_FUNC(sub_0007D5F1) {
    uint32_t caller = R32(ctx.esp), all_done = R32(ctx.esp + 8);
    __imp__sub_0007D5F1(ctx, base);
    if (g_options.all_missions && caller == 0x000806DBu && !ctx.eax) *static_cast<uint8_t*>(kernel::HostPtr(all_done)) = 1;
}
