// RSPartsForge (GPL-3.0, built on libKCD2).
// Faster forging only while an rsparts work piece is in use; all else stays vanilla.
#include <cstdint>
#include <cstring>
#include <MinHook.h>

#include "KCSE/KCSEAPI.h"
#include "REL.h"
#include "crysystem/SSystemGlobalEnvironment.h"
#include "Offsets/Offsets_RTTI.h"
#include "rpgmodule/S_RpgParams.h"

namespace {

constexpr float     kFast      = 0.083f;        // about 12 good hits
constexpr uintptr_t kUpdateRva = 0x857D90;      // C_Blacksmithing::Update, game 1.5.6

void Log(const char* text, const char* a, float b)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways("[RSPartsForge] %s '%s' %.3f", text, a, b);
}

// C_Blacksmithing +0xC0 is the work piece state; its name (a CryString) is at +0x30.
const char* WorkpieceName(const char* self)
{
    __try {
        const char* state = *reinterpret_cast<const char* const*>(self + 0xC0);
        if (!state)
            return "";
        const char* name = *reinterpret_cast<const char* const*>(state + 0x30);
        return name ? name : "";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "";
    }
}

using UpdateFn = void (*)(void*, float);
UpdateFn g_origUpdate = nullptr;
float    g_vanilla = 0.0f;
char     g_last[128] = "?";

void OnUpdate(void* self, float dt)
{
    const char* name = WorkpieceName(static_cast<const char*>(self));
    auto* defs = wh::rpgmodule::S_RpgParamDefs::Get();
    float& gain = defs->BlacksmithingMaxCompletionGainFactor.Value().asFloat;
    if (g_vanilla == 0.0f && gain > 0.0f)
        g_vanilla = gain;
    const bool ours = std::strstr(name, "rsp_") != nullptr;
    if (g_vanilla > 0.0f)
        gain = ours ? kFast : g_vanilla;
    if (std::strncmp(name, g_last, sizeof(g_last) - 1) != 0) {
        strncpy_s(g_last, name, _TRUNCATE);
        Log(ours ? "fast forging for" : "normal forging for", name, gain);
    }
    g_origUpdate(self, dt);
}

}  // namespace

KCSE_PLUGIN_INFO("RSPartsForge", "RSPartsForge", 1);
KCSE_PLUGIN_LOAD(kcse)
{
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA("WHGame.dll"));
    if (!base || MH_Initialize() != MH_OK)
        return false;
    void* target = reinterpret_cast<void*>(base + kUpdateRva);
    const bool ok = MH_CreateHook(target, reinterpret_cast<void*>(&OnUpdate),
                                  reinterpret_cast<void**>(&g_origUpdate)) == MH_OK
                    && MH_EnableHook(target) == MH_OK;
    Log("hook installed", ok ? "yes" : "no", 0.0f);
    return ok;
}
