// TreeTest (GPL-3.0, built on libKCD2).
// F9: remove the tree you are looking at. F10: bring the last one back.
// Nothing is saved: reloading a save restores every tree.
#include <array>
#include <cstring>
#include <deque>
#include <unordered_set>
#include <utility>
#include <cstdint>
#include <vector>
#include <MinHook.h>

#include "KCSE/KCSEAPI.h"
#include "REL.h"
#include "Offsets/Offsets_VTABLE.h"
#include "Offsets/vtables/ILog.h"
#include "Offsets/vtables/ISystem.h"
#include "crysystem/CCamera.h"
#include "crysystem/CCryAction.h"
#include "crysystem/SSystemGlobalEnvironment.h"

namespace {

void* g_query = nullptr;              // the player's CWorldQuery
std::vector<char*> g_removed;         // hidden render nodes, newest last

template <class... A>
void Log(const char* fmt, A... args)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways(fmt, args...);
}

void** Table(const REL::ID& id) { return reinterpret_cast<void**>(id.address()); }

// Safe pointer read: 0 if the address cannot be read.
uintptr_t Peek(uintptr_t at)
{
    __try {
        return *reinterpret_cast<const uintptr_t*>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Only the world query sitting at the camera belongs to the player.
void Remember(void* self)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (!env || !env->pSystem
        || Peek(reinterpret_cast<uintptr_t>(self)) != REL::ID(1068031).address())
        return;
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    const float* p = reinterpret_cast<const float*>(static_cast<char*>(self) + 0x4C);
    const float dx = p[0] - cam.m03, dy = p[1] - cam.m13, dz = p[2] - cam.m23;
    if (dx * dx + dy * dy + dz * dz < 16.0f)
        g_query = self;
}

using UpdateFn = void (*)(void*, void*, int);
using LookIdFn = uint32_t (*)(void*, bool);
UpdateFn g_origUpdate = nullptr;
LookIdFn g_origLookId = nullptr;

void OnUpdate(void* self, void* context, int slot)
{
    g_origUpdate(self, context, slot);
    Remember(self);
}

uint32_t OnLookId(void* self, bool ignoreGlass)
{
    const uint32_t id = g_origLookId(self, ignoreGlass);
    Remember(self);
    return id;
}

// The hit gives a physics object. Find the render node that owns it by looking
// for a pointer to a vegetation or brush whose physics pointer points back.
char* FindNode(uintptr_t collider, const char*& kind)
{
    const uintptr_t veg = REL::ID(457501).address();     // CVegetation vtable
    const uintptr_t brush = REL::ID(591001).address();   // CBrush vtable
    for (uintptr_t off = 0; off < 0x200; off += 8) {
        const uintptr_t q = Peek(collider + off);
        if (q < 0x10000 || (q & 7))
            continue;
        const uintptr_t vt = Peek(q);
        if (vt == veg && Peek(q + 0x60) == collider) { kind = "tree/plant"; return reinterpret_cast<char*>(q); }
        if (vt == brush && Peek(q + 0x80) == collider) { kind = "static object"; return reinterpret_cast<char*>(q); }
    }
    return nullptr;
}

// IRenderNode slot 20 = OffsetPosition (moves the collision too), 68 = hide.
void SetGone(char* node, bool gone)
{
    void** table = *reinterpret_cast<void***>(node);
    const Vec3 move(0.0f, 0.0f, gone ? -300.0f : 300.0f);
    reinterpret_cast<void (*)(void*, const Vec3&)>(table[20])(node, move);
    reinterpret_cast<void (*)(void*, bool)>(table[68])(node, gone);
}

// The hooks may never fire, so also search for the world query: follow pointers
// outward from the player until an object with the CWorldQuery vtable turns up.
void* SearchFromPlayer()
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    auto* fw = CCryAction::GetInstance();
    const uintptr_t actor = fw ? reinterpret_cast<uintptr_t>(fw->GetClientActor()) : 0;
    if (!env || !actor) {
        Log("[TreeTest] no player yet");
        return nullptr;
    }
    const uintptr_t table = REL::ID(1068031).address();
    const uintptr_t physics = reinterpret_cast<uintptr_t>(env->pPhysicalWorld);
    std::deque<std::pair<uintptr_t, int>> todo{ { actor, 0 } };
    std::unordered_set<uintptr_t> seen{ actor };
    while (!todo.empty()) {
        const auto [at, depth] = todo.front();
        todo.pop_front();
        const uintptr_t size = depth == 0 ? 0x1200 : 0x300;
        for (uintptr_t off = 0; off < size; off += 8) {
            const uintptr_t q = Peek(at + off);
            if (q < 0x10000 || q > 0x7FFFFFFFFFFF || (q & 7) || !seen.insert(q).second)
                continue;
            if (Peek(q) == table && Peek(q + 0x70) == physics) {
                Log("[TreeTest] world query found at depth %d", depth + 1);
                return reinterpret_cast<void*>(q);
            }
            if (depth < 3 && seen.size() < 60000)
                todo.push_back({ q, depth + 1 });
        }
    }
    Log("[TreeTest] world query not found, searched %d pointers", int(seen.size()));
    return nullptr;
}

void RemoveLookedAt()
{
    // Check the saved pointer is still a world query (loading a save replaces it).
    if (g_query && Peek(reinterpret_cast<uintptr_t>(g_query)) != REL::ID(1068031).address())
        g_query = nullptr;
    if (!g_query)
        g_query = SearchFromPlayer();
    if (!g_query)
        return;
    void** table = *reinterpret_cast<void***>(g_query);
    // Slot 34 = GetLookAtPoint(maxDistance, ignoreGlass), returns a ray_hit.
    auto look = reinterpret_cast<const char* (*)(void*, float, bool)>(table[34]);
    const char* hit = look(g_query, 8.0f, false);
    if (!hit) {
        Log("[TreeTest] nothing within 8 m");
        return;
    }
    const float dist = *reinterpret_cast<const float*>(hit);
    const uintptr_t collider = Peek(reinterpret_cast<uintptr_t>(hit) + 8);
    const char* kind = "unknown";
    char* node = collider ? FindNode(collider, kind) : nullptr;
    if (!node) {
        Log("[TreeTest] hit at %.1f m, collider %d, no render node found", dist, int(collider != 0));
        return;
    }
    const float* pos = reinterpret_cast<const float*>(node + 0x50);   // vegetation position
    Log("[TreeTest] removing %s at %.1f m (%.1f %.1f %.1f)", kind, dist, pos[0], pos[1], pos[2]);
    if (std::strcmp(kind, "tree/plant") != 0) {
        Log("[TreeTest] not vegetation, leaving it alone");
        return;
    }
    SetGone(node, true);
    g_removed.push_back(node);
}

bool Pressed(int key, bool& wasDown)
{
    const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
    const bool pressed = down && !wasDown;
    wasDown = down;
    return pressed;
}

void Tick()
{
    static bool f9 = false, f10 = false;
    if (Pressed(VK_F9, f9))
        RemoveLookedAt();
    if (Pressed(VK_F10, f10) && !g_removed.empty()) {
        char* node = g_removed.back();
        g_removed.pop_back();
        // The node is gone if a save was loaded since; check before touching it.
        if (Peek(reinterpret_cast<uintptr_t>(node)) == REL::ID(457501).address()) {
            SetGone(node, false);
            Log("[TreeTest] restored");
        }
    }
    KCSE::GetTaskInterface()->AddTask(&Tick);
}

bool Hook(void* target, void* detour, void** original)
{
    return MH_CreateHook(target, detour, original) == MH_OK && MH_EnableHook(target) == MH_OK;
}

}  // namespace

KCSE_PLUGIN_INFO("TreeTest", "TreeTest", 1);
KCSE_PLUGIN_LOAD(kcse)
{
    if (MH_Initialize() != MH_OK)
        return false;
    void** query = Table(REL::ID(1068031));              // CWorldQuery vtable
    const bool a = Hook(query[22], reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&g_origUpdate));
    const bool b = Hook(query[33], reinterpret_cast<void*>(&OnLookId), reinterpret_cast<void**>(&g_origLookId));
    Log("[TreeTest] hooks %d %d", int(a), int(b));
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
