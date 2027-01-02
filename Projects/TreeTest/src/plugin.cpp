// TreeTest (GPL-3.0, built on libKCD2).
// Six left-click swings at a trunk fell the tree: it topples and leaves a stump.
// F9 fells at once (testing). F10 brings the last one back.
// Nothing is saved: reloading a save restores every tree.
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "KCSE/KCSEAPI.h"
#include "REL.h"
#include "Offsets/Offsets_VTABLE.h"
#include "Offsets/vtables/ILog.h"
#include "Offsets/vtables/IScriptSystem.h"
#include "Offsets/vtables/ISystem.h"
#include "crysystem/CCamera.h"
#include "crysystem/SSystemGlobalEnvironment.h"

namespace {

struct Felled { char* node; int number; };
std::vector<Felled> g_felled;         // newest last

template <class... A>
void Log(const char* fmt, A... args)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways(fmt, args...);
}

uintptr_t VegetationTable() { return REL::ID(457501).address(); }   // CVegetation

struct Found { char* node; float x, y, z; int radius, type; };
constexpr int kMax = 60000, kTypes = 2048;

// Filled by the background scan, read by the game thread under g_lock.
std::mutex g_lock;
std::vector<Found> g_near;
std::vector<char*> g_examples;                 // one node per plant type
std::atomic<float> g_px{ 0 }, g_py{ 0 };
Found g_buffer[kMax];
char* g_typeNode[kTypes];

void ScanBlock(const char* from, const char* to, uintptr_t table, float cx, float cy, int& count)
{
    __try {
        for (const char* p = from; p + 0x88 <= to; p += 8) {
            if (*reinterpret_cast<const uintptr_t*>(p) != table)
                continue;
            const int type = *reinterpret_cast<const int*>(p + 0x78);
            if (type >= 0 && type < kTypes)
                g_typeNode[type] = const_cast<char*>(p);
            const float* pos = reinterpret_cast<const float*>(p + 0x50);
            const float dx = pos[0] - cx, dy = pos[1] - cy;
            if (!(dx * dx + dy * dy < 60.0f * 60.0f) || count >= kMax)
                continue;
            g_buffer[count++] = { const_cast<char*>(p), pos[0], pos[1], pos[2],
                                  static_cast<unsigned char>(p[0x84]), type };
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void Scan(float cx, float cy)
{
    const uintptr_t table = VegetationTable();
    int count = 0;
    std::memset(g_typeNode, 0, sizeof(g_typeNode));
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
    std::lock_guard<std::mutex> hold(g_lock);
    g_near.assign(g_buffer, g_buffer + count);
    g_examples.clear();
    for (char* node : g_typeNode)
        if (node)
            g_examples.push_back(node);
}

// Rescans off the game thread whenever Henry has moved 25 m, so nothing freezes.
void ScanLoop()
{
    float lastX = 0, lastY = 0;
    for (;;) {
        Sleep(500);
        const float x = g_px, y = g_py;
        if ((x == 0 && y == 0) || (std::fabs(x - lastX) < 25 && std::fabs(y - lastY) < 25))
            continue;
        Scan(x, y);
        lastX = x;
        lastY = y;
    }
}

// IRenderNode slot 20 = OffsetPosition (moves the collision too), 68 = hide.
void SetGone(char* node, bool gone)
{
    void** table = *reinterpret_cast<void***>(node);
    const Vec3 move(0.0f, 0.0f, gone ? -300.0f : 300.0f);
    reinterpret_cast<void (*)(void*, const Vec3&)>(table[20])(node, move);
    reinterpret_cast<void (*)(void*, bool)>(table[68])(node, gone);
}

bool StillVegetation(const char* node)
{
    __try {
        return *reinterpret_cast<const uintptr_t*>(node) == VegetationTable();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void RunLua(const std::string& code)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pScriptSystem)
        env->pScriptSystem->ExecuteBuffer(code.c_str(), code.size(), "TreeTest", nullptr);
}

// Model file, turn and size of a plant. Only call on the game thread.
std::string Model(char* node, float& yaw, float& scale)
{
    Matrix34 m;
    m.SetIdentity();
    void** table = *reinterpret_cast<void***>(node);
    auto get = reinterpret_cast<void* (*)(void*, unsigned, Matrix34*, bool)>(table[22]);
    void* object = get(node, 0, &m, false);
    if (!object)
        return {};
    scale = std::sqrt(m.m00 * m.m00 + m.m10 * m.m10 + m.m20 * m.m20);
    yaw = std::atan2(m.m10, m.m00);
    void** methods = *reinterpret_cast<void***>(object);
    const char* path = reinterpret_cast<const char* (*)(void*)>(methods[41])(object);
    return path ? path : "";
}

std::string StumpModel()
{
    static std::string found;
    if (!found.empty())
        return found;
    std::lock_guard<std::mutex> hold(g_lock);
    for (char* node : g_examples) {
        if (!StillVegetation(node))
            continue;
        float yaw, scale;
        const std::string path = Model(node, yaw, scale);
        if (path.find("stump") != std::string::npos || path.find("parez") != std::string::npos) {
            Log("[TreeTest] stump model: %s", path.c_str());
            return found = path;
        }
    }
    Log("[TreeTest] no stump model loaded among %d plant types", int(g_examples.size()));
    return found;
}

// The tree in line with the view, within reach metres. Bushes are skipped.
bool Aimed(float reach, Found& out)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    const float ox = cam.m03, oy = cam.m13, oz = cam.m23;
    const float dx = cam.m01, dy = cam.m11, dz = cam.m21;
    std::lock_guard<std::mutex> hold(g_lock);
    const Found* best = nullptr;
    for (const Found& f : g_near) {
        if (f.radius < 60 || std::fabs(f.x - ox) > reach + 1 || std::fabs(f.y - oy) > reach + 1)
            continue;
        bool inLine = false;
        for (float t = 0.3f; t <= reach && !inLine; t += 0.1f) {
            const float x = ox + dx * t - f.x, y = oy + dy * t - f.y, z = oz + dz * t - f.z;
            inLine = x * x + y * y < 0.6f * 0.6f && z > -0.5f && z < 4.0f;
        }
        if (inLine && (!best || f.radius > best->radius))
            best = &f;
    }
    if (!best || !StillVegetation(best->node))
        return false;
    for (const Felled& gone : g_felled)
        if (gone.node == best->node)
            return false;
    out = *best;
    return true;
}

// Spawns the falling copy and the stump, and runs the fall.
const char* kFall = R"lua(
local function spawn(name, model, pos, scale)
    local e = System.SpawnEntity({ class = "BasicEntity", name = name, position = pos })
    if not e then error("could not spawn " .. name) end
    e:LoadObject(0, model)
    e:SetScale(scale)
    return e
end
local ok, err = pcall(function()
    local stump = %s
    if stump ~= "" then
        local s = spawn("treetest_stump%d", stump, pos, 1)
        s:SetAngles({ x = 0, y = 0, z = yaw })
    end
    local tree = spawn("treetest_fall%d", [[%s]], pos, scale)
    local time = 0
    local function step()
        time = time + 0.03
        local tip = math.min(1, (time / 2.6) ^ 2) * math.rad(88)
        -- turn by yaw, then tip towards the fall direction
        local a, b = math.cos(fall), math.sin(fall)
        local c, d = math.cos(yaw - fall), math.sin(yaw - fall)
        local ct, st = math.cos(tip), math.sin(tip)
        local m00 = a * ct * c - b * d
        local m10 = b * ct * c + a * d
        local m20 = -st * c
        local m21 = st * d
        local m22 = ct
        tree:SetAngles({ x = math.atan2(m21, m22), y = math.asin(-m20), z = math.atan2(m10, m00) })
        if time < 6 then
            Script.SetTimer(30, step)
        else
            System.RemoveEntity(tree.id)
        end
    end
    step()
end)
if not ok then System.LogAlways("[TreeTest] fall failed: " .. tostring(err)) end
)lua";

void Fell(const Found& f)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    float yaw = 0, scale = 1;
    const std::string model = Model(f.node, yaw, scale);
    Log("[TreeTest] felling size %d, scale %.2f, model %s", f.radius, scale, model.c_str());
    if (model.empty())
        return;
    const std::string stump = StumpModel();
    const int number = static_cast<int>(GetTickCount64() % 1000000000);
    SetGone(f.node, true);
    g_felled.push_back({ f.node, number });

    const float away = std::atan2(f.y - cam.m13, f.x - cam.m03);   // falls away from Henry
    char head[256], body[4096];
    std::snprintf(head, sizeof(head),
        "local pos = { x = %.3f, y = %.3f, z = %.3f }\nlocal yaw, scale, fall = %.4f, %.4f, %.4f\n",
        f.x, f.y, f.z, yaw, scale, away);
    const std::string quoted = "[[" + stump + "]]";
    std::snprintf(body, sizeof(body), kFall, quoted.c_str(), number, number, model.c_str());
    RunLua(std::string(head) + body);
}

void Swing()
{
    static char* target = nullptr;
    static int hits = 0;
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    CURSORINFO cursor{ sizeof(CURSORINFO) };
    if (now - last < 900 || (GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING)))
        return;
    Found f;
    if (!Aimed(3.0f, f))
        return;
    last = now;
    if (f.node != target) {
        target = f.node;
        hits = 0;
        // Logged so the next version can require an axe.
        RunLua(R"lua(for hand = 0, 1 do
            local id = player.human:GetItemInHand(hand)
            local item = id and ItemManager.GetItem(id)
            if item then System.LogAlways("[TreeTest] in hand " .. hand .. ": " ..
                tostring(ItemManager.GetItemName(item.class))) end
        end)lua");
    }
    Log("[TreeTest] hit %d of 6", ++hits);
    if (hits >= 6) {
        Fell(f);
        target = nullptr;
    }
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
    static bool click = false, f9 = false, f10 = false;
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pSystem) {
        const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
        g_px = cam.m03;
        g_py = cam.m13;
        if (Pressed(VK_LBUTTON, click))
            Swing();
        Found f;
        if (Pressed(VK_F9, f9) && Aimed(10.0f, f))
            Fell(f);
        if (Pressed(VK_F10, f10) && !g_felled.empty()) {
            const Felled last = g_felled.back();
            g_felled.pop_back();
            if (StillVegetation(last.node)) {     // a save load may have replaced it
                SetGone(last.node, false);
                char code[160];
                std::snprintf(code, sizeof(code),
                    "local s = System.GetEntityByName('treetest_stump%d') "
                    "if s then System.RemoveEntity(s.id) end", last.number);
                RunLua(code);
                Log("[TreeTest] restored");
            }
        }
    }
    KCSE::GetTaskInterface()->AddTask(&Tick);
}

}  // namespace

KCSE_PLUGIN_INFO("TreeTest", "TreeTest", 1);
KCSE_PLUGIN_LOAD(kcse)
{
    Log("[TreeTest] loaded, version 4 (chopping)");
    std::thread(ScanLoop).detach();
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
