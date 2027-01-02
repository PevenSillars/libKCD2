// TreeTest (GPL-3.0, built on libKCD2).
// F9: remove the tree you are looking at. F10: bring the last one back.
// Nothing is saved: reloading a save restores every tree.
#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <vector>

#include "KCSE/KCSEAPI.h"
#include "REL.h"
#include "Offsets/Offsets_VTABLE.h"
#include "Offsets/vtables/ILog.h"
#include "Offsets/vtables/ISystem.h"
#include "crysystem/CCamera.h"
#include "crysystem/SSystemGlobalEnvironment.h"

namespace {

std::vector<char*> g_removed;         // hidden trees, newest last

template <class... A>
void Log(const char* fmt, A... args)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways(fmt, args...);
}

uintptr_t VegetationTable() { return REL::ID(457501).address(); }   // CVegetation

struct Found { char* node; float x, y, z; int radius, type; };
constexpr int kMax = 20000;
Found g_found[kMax];

// Look through one memory block for vegetation objects near (cx, cy).
void ScanBlock(const char* from, const char* to, uintptr_t table, float cx, float cy, int& count)
{
    __try {
        for (const char* p = from; p + 0x88 <= to; p += 8) {
            if (*reinterpret_cast<const uintptr_t*>(p) != table)
                continue;
            const float* pos = reinterpret_cast<const float*>(p + 0x50);
            const float dx = pos[0] - cx, dy = pos[1] - cy;
            if (!(dx * dx + dy * dy < 15.0f * 15.0f) || count >= kMax)
                continue;
            g_found[count++] = { const_cast<char*>(p), pos[0], pos[1], pos[2],
                                 static_cast<unsigned char>(p[0x84]),
                                 *reinterpret_cast<const int*>(p + 0x78) };
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

int Scan(float cx, float cy)
{
    const uintptr_t table = VegetationTable();
    int count = 0;
    MEMORY_BASIC_INFORMATION info{};
    const char* at = nullptr;
    while (VirtualQuery(at, &info, sizeof(info)) == sizeof(info)) {
        const char* base = static_cast<const char*>(info.BaseAddress);
        const char* end = base + info.RegionSize;
        if (info.State == MEM_COMMIT && info.Type == MEM_PRIVATE && info.Protect == PAGE_READWRITE)
            ScanBlock(base, end, table, cx, cy, count);
        if (end <= at)
            break;
        at = end;
    }
    return count;
}

// IRenderNode slot 20 = OffsetPosition (moves the collision too), 68 = hide.
void SetGone(char* node, bool gone)
{
    void** table = *reinterpret_cast<void***>(node);
    const Vec3 move(0.0f, 0.0f, gone ? -300.0f : 300.0f);
    reinterpret_cast<void (*)(void*, const Vec3&)>(table[20])(node, move);
    reinterpret_cast<void (*)(void*, bool)>(table[68])(node, gone);
}

void RemoveLookedAt()
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (!env || !env->pSystem)
        return;
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    const float ox = cam.m03, oy = cam.m13, oz = cam.m23;        // camera position
    const float dx = cam.m01, dy = cam.m11, dz = cam.m21;        // view direction
    Log("[TreeTest] camera %.1f %.1f %.1f dir %.2f %.2f %.2f", ox, oy, oz, dx, dy, dz);

    const int count = Scan(ox, oy);
    Log("[TreeTest] %d plants and trees within 15 m", count);

    // Walk along the view up to 10 m and collect what has its trunk line nearby.
    // Of those, take the biggest.
    const Found* best = nullptr;
    for (int i = 0; i < count; ++i) {
        const Found& f = g_found[i];
        bool inLine = false;
        for (float t = 0.5f; t <= 10.0f && !inLine; t += 0.1f) {
            const float x = ox + dx * t - f.x, y = oy + dy * t - f.y, z = oz + dz * t - f.z;
            inLine = x * x + y * y < 0.7f * 0.7f && z > -0.5f && z < 6.0f;
        }
        if (inLine && (!best || f.radius > best->radius))
            best = &f;
    }
    if (!best) {
        Log("[TreeTest] nothing in line with the view");
        return;
    }
    Log("[TreeTest] removing type %d, size %d, at %.1f %.1f %.1f",
        best->type, best->radius, best->x, best->y, best->z);
    SetGone(best->node, true);
    g_removed.push_back(best->node);
}

bool Pressed(int key, bool& wasDown)
{
    const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
    const bool pressed = down && !wasDown;
    wasDown = down;
    return pressed;
}

bool StillVegetation(const char* node)
{
    __try {
        return *reinterpret_cast<const uintptr_t*>(node) == VegetationTable();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Tick()
{
    static bool f9 = false, f10 = false;
    if (Pressed(VK_F9, f9))
        RemoveLookedAt();
    if (Pressed(VK_F10, f10) && !g_removed.empty()) {
        char* node = g_removed.back();
        g_removed.pop_back();
        if (StillVegetation(node)) {          // a save load may have replaced it
            SetGone(node, false);
            Log("[TreeTest] restored");
        }
    }
    KCSE::GetTaskInterface()->AddTask(&Tick);
}

}  // namespace

KCSE_PLUGIN_INFO("TreeTest", "TreeTest", 1);
KCSE_PLUGIN_LOAD(kcse)
{
    Log("[TreeTest] loaded, version 3");
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
