// TreeTest (GPL-3.0, built on libKCD2).
// With an axe: six swings fell a tree, three more cut the trunk into logs.
// G picks up a log, B builds, N turns the piece. F9 fells at once, F10 restores.
// The gameplay is the Lua script below (game.lua); this code finds the trees.
// Nothing is saved: reloading a save restores every tree.
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "KCSE/KCSEAPI.h"
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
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

// Safe pointer read: 0 if the address cannot be read.
uintptr_t Peek(uintptr_t at)
{
    __try {
        return *reinterpret_cast<const uintptr_t*>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

uintptr_t VegetationTable() { return REL::ID(457501).address(); }   // CVegetation

uintptr_t BrushTable() { return REL::ID(591001).address(); }      // CBrush

struct Found { char* node; float x, y, z; int radius, type; };
constexpr int kMax = 60000, kTypes = 2048;

// Filled by the background scan, read by the game thread under g_lock.
std::mutex g_lock;
std::vector<Found> g_near;
std::vector<char*> g_examples;                 // one node per plant type
std::vector<char*> g_brushes;                  // static objects nearby
constexpr int kMaxBrush = 20000;
char* g_brushBuffer[kMaxBrush];
int g_brushCount = 0;
std::atomic<float> g_px{ 0 }, g_py{ 0 };
Found g_buffer[kMax];
char* g_typeNode[kTypes];

void ScanBlock(const char* from, const char* to, uintptr_t table, float cx, float cy, int& count)
{
    __try {
        for (const char* p = from; p + 0x88 <= to; p += 8) {
            const uintptr_t found = *reinterpret_cast<const uintptr_t*>(p);
            if (found == BrushTable()) {
                const float* m = reinterpret_cast<const float*>(p + 0x50);
                const float bx = m[3] - cx, by = m[7] - cy;
                if (bx * bx + by * by < 80.0f * 80.0f && g_brushCount < kMaxBrush)
                    g_brushBuffer[g_brushCount++] = const_cast<char*>(p);
                continue;
            }
            if (found != table)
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
    g_brushCount = 0;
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
    g_brushes.assign(g_brushBuffer, g_brushBuffer + g_brushCount);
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

bool RunLua(const std::string& code)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    return env && env->pScriptSystem
        && env->pScriptSystem->ExecuteBuffer(code.c_str(), code.size(), "TreeTest", nullptr);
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

const char* kGame = R"lua(
TreeTest_ready, TreeTest_axe, TreeTest_used, TreeTest_building = 0, 0, 0, 0
TreeTest = { logs = 0, turn = 0,
    trunks = {}, placed = {}, count = 0 }
local T = TreeTest
local HALF_PI = math.pi / 2

-- The HUD only shows text cleanly from a localisation key (see the treetest mod).
local function say(text, key)
    System.LogAlways("[TreeTest] " .. text)
    if key then pcall(function() Game.SendInfoText("@ui_treetest_" .. key, true, nil, 2) end) end
end

local function ground(x, y, fallback)
    local ok, z = pcall(function() return System.GetTerrainElevation({ x = x, y = y, z = fallback }) end)
    if ok and z and z > 0 then return z end
    return player:GetWorldPos().z
end

local function spawn(model, pos, scale)
    T.count = T.count + 1
    local e = System.SpawnEntity({ class = "BasicEntity", name = "treetest_" .. T.count, position = pos })
    if not e then error("could not spawn " .. model) end
    e:LoadObject(0, model)
    e:SetScale(scale)
    return e
end

local function remove(e)
    if e then System.RemoveEntity(e.id) end
end

local function solid(e)
    local ok = pcall(function() e:Physicalize(0, PE_STATIC, { mass = -1 }) end)
    if not ok then System.LogAlways("[TreeTest] could not make a log solid") end
end

-- A model's size: local box, else world box (entity still unrotated). Values are copied.
local function bounds(e, dmin, dmax)
    for _, name in ipairs({ "GetLocalBBox", "GetWorldBBox" }) do
        local ok, a, b = pcall(function() return e[name](e) end)
        if ok and a and b then
            local o = name == "GetWorldBBox" and e:GetWorldPos() or { x = 0, y = 0, z = 0 }
            local low = { x = a.x - o.x, y = a.y - o.y, z = a.z - o.z }
            local high = { x = b.x - o.x, y = b.y - o.y, z = b.z - o.z }
            if high.z - low.z > 0.01 then return low, high, true end
        end
    end
    System.LogAlways("[TreeTest] could not measure a model, using a guess")
    return dmin, dmax, false
end

function T.HasAxe()
    TreeTest_axe = 0
    for hand = 0, 1 do
        local id = player.human:GetItemInHand(hand)
        local item = id and ItemManager.GetItem(id)
        if item then
            local name = tostring(ItemManager.GetItemName(item.class))
            if string.find(string.lower(name), "axe") then TreeTest_axe = 1 end
        end
    end
end

-- Wood chips: small pieces of the stump model thrown from the cut.
function T.Chips(pos, towardX, towardY, count)
    if not T.chipModel or T.chipModel == "" then return end
    local chips = {}
    for i = 1, count do
        local e = spawn(T.chipModel, pos, 0.04 + math.random() * 0.05)
        chips[i] = { e = e, x = pos.x, y = pos.y, z = pos.z,
            vx = towardX * (1 + math.random()) + (math.random() - 0.5) * 2,
            vy = towardY * (1 + math.random()) + (math.random() - 0.5) * 2,
            vz = 1 + math.random() * 2, spin = math.random() * 6 }
    end
    local time = 0
    local function step()
        time = time + 0.03
        for _, c in ipairs(chips) do
            c.vz = c.vz - 9.8 * 0.03
            c.x, c.y = c.x + c.vx * 0.03, c.y + c.vy * 0.03
            c.z = math.max(ground(c.x, c.y, c.z), c.z + c.vz * 0.03)
            c.e:SetWorldPos({ x = c.x, y = c.y, z = c.z })
            c.e:SetAngles({ x = c.spin * time, y = c.spin * time * 0.7, z = c.spin })
        end
        if time < 1.6 then Script.SetTimer(30, step)
        else for _, c in ipairs(chips) do remove(c.e) end end
    end
    step()
end

-- Turn by yaw, then tip by "tip" towards the direction "fall".
local function tipped(e, yaw, fall, tip)
    local a, b = math.cos(fall), math.sin(fall)
    local c, d = math.cos(yaw - fall), math.sin(yaw - fall)
    local ct, st = math.cos(tip), math.sin(tip)
    e:SetAngles({ x = math.atan2(st * d, ct), y = math.asin(st * c),
        z = math.atan2(b * ct * c + a * d, a * ct * c - b * d) })
end

function T.Fell(n, x, y, z, yaw, scale, fall, model, stumpModel)
    local trunk = { n = n, hits = 0 }
    local stumpHeight = 0
    if stumpModel ~= "" then
        trunk.stump = spawn(stumpModel, { x = x, y = y, z = z }, scale * 1.4)
        trunk.stump:SetAngles({ x = 0, y = 0, z = yaw })
        local _, high = bounds(trunk.stump, { x = 0, y = 0, z = 0 }, { x = 0, y = 0, z = 0.35 })
        stumpHeight = math.max(0.15, math.min(0.7, high.z * scale * 1.4))
        solid(trunk.stump)
    end
    local base = { x = x, y = y, z = z + stumpHeight }
    trunk.tree = spawn(model, base, scale)
    local _, high = bounds(trunk.tree, { x = 0, y = 0, z = 0 }, { x = 0, y = 0, z = 14 })
    local height = math.max(4, high.z * scale)
    local fx, fy = math.cos(fall), math.sin(fall)
    local radius = math.max(0.18, math.min(0.45, 0.3 * scale))
    -- Tip until the trunk meets the ground, uphill or downhill.
    local rest = math.rad(20)
    while rest < math.rad(115) do
        local touching = false
        for i = 2, 10 do
            local along = height * 0.75 * i / 10
            local px, py = x + fx * along * math.sin(rest), y + fy * along * math.sin(rest)
            if base.z + radius * math.sin(rest) + along * math.cos(rest) <= ground(px, py, z) + radius then touching = true end
        end
        if touching then break end
        rest = rest + math.rad(1)
    end
    local function foot(angle)   -- the butt turns about the stump's edge
        local out = radius * (1 - math.cos(angle))
        return { x = base.x + fx * out, y = base.y + fy * out, z = base.z + radius * math.sin(angle) }
    end
    local last = foot(rest)
    trunk.x, trunk.y, trunk.z = last.x, last.y, last.z
    trunk.ex = last.x + fx * height * 0.6 * math.sin(rest)
    trunk.ey = last.y + fy * height * 0.6 * math.sin(rest)
    trunk.ez = last.z + height * 0.6 * math.cos(rest)
    local DT = 0.02
    local angle, speed, time, hit = 0, 0, 0, false
    local function step()
        if not trunk.tree then return end
        time = time + DT
        local settled = false
        if time < 0.5 then
            if time <= DT then T.sound(2) end
            angle = 0.06 * (time / 0.5) ^ 2            -- the slow first creak
        else
            speed = speed + 1.5 * 9.8 / height * math.sin(angle) * DT   -- a falling pole
            angle = angle + speed * DT
            if angle >= rest and speed > 0 then
                angle = rest
                if not hit then
                    hit = true
                    T.sound(3)
                    T.Chips({ x = trunk.ex, y = trunk.ey, z = ground(trunk.ex, trunk.ey, z) + 0.2 }, 0, 0, 20)
                end
                speed = -speed * 0.18                   -- small bounce
                if speed > -0.08 then settled = true end
            end
        end
        trunk.tree:SetWorldPos(foot(angle))
        tipped(trunk.tree, yaw, fall, angle)
        if settled or time > 15 then
            trunk.down = true
            say("The tree is down", "down")
        else
            Script.SetTimer(20, step)
        end
    end
    T.trunks[n] = trunk
    step()
end

function T.Restore(n)
    local trunk = T.trunks[n]
    if not trunk then return end
    remove(trunk.tree)
    remove(trunk.stump)
    trunk.tree = nil
    T.trunks[n] = nil
end

-- Does the view pass within "reach" of the line from a to b?
local function looksAt(ox, oy, oz, dx, dy, dz, a, reach, close)
    for t = 0.3, reach, 0.15 do
        local px, py, pz = ox + dx * t, oy + dy * t, oz + dz * t
        local vx, vy, vz = a.ex - a.x, a.ey - a.y, a.ez - a.z
        local s = ((px - a.x) * vx + (py - a.y) * vy + (pz - a.z) * vz) / (vx * vx + vy * vy + vz * vz + 1e-6)
        s = math.max(0, math.min(1, s))
        local qx, qy, qz = px - a.x - vx * s, py - a.y - vy * s, pz - a.z - vz * s
        if qx * qx + qy * qy + qz * qz < close * close then return { x = px, y = py, z = pz }, s end
    end
end

-- How the log model lies, so it can be laid flat along any heading.
local function logShape(e)
    local low, high, measured = bounds(e, { x = -0.15, y = -1.65, z = 0 }, { x = 0.15, y = 1.65, z = 0.3 })
    local sx, sy, sz = high.x - low.x, high.y - low.y, high.z - low.z
    local shape = { cx = (low.x + high.x) / 2, cy = (low.y + high.y) / 2, cz = (low.z + high.z) / 2 }
    if sx >= sy and sx >= sz then shape.axis, shape.length, shape.thick = "x", sx, math.max(sy, sz)
    elseif sy >= sz then shape.axis, shape.length, shape.thick = "y", sy, math.max(sx, sz)
    else shape.axis, shape.length, shape.thick = "z", sz, math.max(sx, sy) end
    shape.scale = math.min(2.5 / shape.length, 0.55 / shape.thick)
    shape.length, shape.thick = shape.length * shape.scale, shape.thick * shape.scale
    if not T.sized then
        T.sized = true
        System.LogAlways(string.format("[TreeTest] log size %.2f x %.2f x %.2f, measured %s", sx, sy, sz, tostring(measured)))
    end
    return shape
end

-- Puts a log's middle at (x, y, z), pointing along "heading".
local function lay(e, shape, x, y, z, heading)
    local cx, cy, cz = shape.cx * shape.scale, shape.cy * shape.scale, shape.cz * shape.scale
    local tip, turn = 0, heading
    if shape.axis == "y" then turn = heading - HALF_PI
    elseif shape.axis == "z" then tip = HALF_PI end
    local rx, rz = cx * math.cos(tip) + cz * math.sin(tip), -cx * math.sin(tip) + cz * math.cos(tip)
    e:SetAngles({ x = 0, y = tip, z = turn })
    e:SetWorldPos({ x = x - (rx * math.cos(turn) - cy * math.sin(turn)),
        y = y - (rx * math.sin(turn) + cy * math.cos(turn)), z = z - rz })
end

local function newLog(x, y, z, heading)
    local e = spawn(T.logModel, { x = x, y = y, z = z }, 1)
    local shape = logShape(e)
    e:SetScale(shape.scale)
    lay(e, shape, x, y, z, heading)
    return e, shape
end

local function cut(trunk)
    local heading = math.atan2(trunk.ey - trunk.y, trunk.ex - trunk.x)
    remove(trunk.tree)
    trunk.tree = nil
    T.loose = T.loose or {}
    local fx, fy = math.cos(heading), math.sin(heading)
    local reach = math.sqrt((trunk.ex - trunk.x) ^ 2 + (trunk.ey - trunk.y) ^ 2) / 0.6
    local along, made, count = 0.4, 0, 3
    while made < count do
        local e, shape = newLog(trunk.x, trunk.y, trunk.z, heading)
        if made == 0 then
            count = math.max(3, math.min(5, math.floor(reach * 0.75 / (shape.length + 0.08))))
        end
        local middle = along + shape.length / 2
        local x, y = trunk.x + fx * middle, trunk.y + fy * middle
        local turn = heading + (math.random() - 0.5) * 0.12
        local z = ground(x, y, trunk.z) + shape.thick / 2
        lay(e, shape, x, y, z, turn)
        solid(e)
        table.insert(T.loose, { e = e, x = x, y = y, heading = turn, length = shape.length })
        T.Chips({ x = x, y = y, z = z }, 0, 0, 3)
        along = along + shape.length + 0.08
        made = made + 1
    end
    say(made .. " logs cut", "cut")
end

-- Called on every left click, before the plugin looks for a standing tree.
function T.Swing(ox, oy, oz, dx, dy, dz)
    T.HasAxe()
    TreeTest_used = 0
    if TreeTest_building == 1 then TreeTest_used = 2 T.Place() return end
    if TreeTest_axe ~= 1 then return end
    for n, trunk in pairs(T.trunks) do
        if trunk.down and trunk.tree then
            local at = looksAt(ox, oy, oz, dx, dy, dz, trunk, 3.5, 0.8)
            if at then
                TreeTest_used = 1
                trunk.hits = trunk.hits + 1
                T.sound(1)
                T.Chips(at, -dx, -dy, 8)
                say("Cutting the trunk: " .. trunk.hits .. " of 3")  -- log only
                if trunk.hits >= 3 then cut(trunk) end
                return
            end
        end
    end
end

function T.PickUp()
    local me = player:GetWorldPos()
    for i, log in ipairs(T.loose or {}) do
        local vx, vy = math.cos(log.heading), math.sin(log.heading)
        local t = math.max(-log.length / 2, math.min(log.length / 2, (me.x - log.x) * vx + (me.y - log.y) * vy))
        if (log.x + vx * t - me.x) ^ 2 + (log.y + vy * t - me.y) ^ 2 < 4 then
            remove(log.e)
            table.remove(T.loose, i)
            T.logs = T.logs + 1
            T.sound(4)
            say("Logs carried: " .. T.logs, "have_" .. math.min(T.logs, 99))
            return
        end
    end
    say("No log within reach", "noreach")
end

-- Prefab houses from the game. Cost follows the floor area.
local HOUSES = "objects/manmade/structures/living/houses/"
local HUTS = {
    { file = "house_1s_2r_a", cost = 18 },
    { file = "house_1s_2r_b", base = "house_1s_2r_b_base", cost = 22 },
    { file = "house_1s_4r_d", cost = 30 },
}
T.hut = 1
local function sound(code)   -- the plugin plays it
    TreeTest_sound, TreeTest_soundCount = code, (TreeTest_soundCount or 0) + 1
end
T.sound = sound

local function stopBuilding()
    TreeTest_building = 0
    remove(T.ghost)
    T.ghost, T.spot = nil, nil
end

local function showGhost()
    remove(T.ghost)
    local hut = HUTS[T.hut]
    T.ghost = spawn(HOUSES .. hut.file .. ".cgf", player:GetWorldPos(), 1)
    if hut.base then T.ghost:LoadObject(1, HOUSES .. hut.base .. ".cgf") end
    local low, high, measured = bounds(T.ghost, { x = -4, y = -3, z = 0 }, { x = 4, y = 3, z = 4 })
    T.box = { x = (low.x + high.x) / 2, y = (low.y + high.y) / 2, z = low.z,
        hx = (high.x - low.x) / 2, hy = (high.y - low.y) / 2,
        half = math.max(high.x - low.x, high.y - low.y) / 2 }
    if measured then
        hut.cost = math.max(12, math.min(40, math.floor((high.x - low.x) * (high.y - low.y) / 3 + 0.5)))
    end
    say(string.format("%s: %d logs, you have %d", hut.file, hut.cost, T.logs), "hut" .. T.hut .. "_" .. hut.cost)
end

function T.Build()
    if TreeTest_building == 1 then stopBuilding() say("Build mode off", "buildoff") return end
    TreeTest_building = 1
    showGhost()
end

function T.Cycle()
    if TreeTest_building ~= 1 then return end
    T.hut = T.hut % #HUTS + 1
    showGhost()
end

function T.Turn()
    T.turn = (T.turn + 1) % 8
end

-- Every frame while building: stand the preview where Henry is looking.
function T.Preview(ox, oy, oz, dx, dy, dz)
    if TreeTest_building ~= 1 or not T.ghost then return end
    local flat = math.sqrt(dx * dx + dy * dy) + 1e-6
    local far = 20
    for t = 1, 20, 0.25 do
        if oz + dz * t <= ground(ox + dx * t, oy + dy * t, oz + dz * t) then far = t * flat break end
    end
    -- never closer than the hut's own size, so it cannot land on Henry
    far = math.max(T.box.half + 2, math.min(20, far))
    local x, y = ox + dx / flat * far, oy + dy / flat * far
    local heading = math.atan2(dy, dx) + T.turn * math.pi / 4
    local c, s = math.cos(heading), math.sin(heading)
    local lowest, highest
    for i = -1, 1 do
        for j = -1, 1 do
            local u, v = i * T.box.hx * 0.8, j * T.box.hy * 0.8
            local g = ground(x + u * c - v * s, y + u * s + v * c, oz)
            lowest = math.min(lowest or g, g)
            highest = math.max(highest or g, g)
        end
    end
    -- parts below the origin are foundations and stay buried
    T.spot = { x = x - (T.box.x * c - T.box.y * s), y = y - (T.box.x * s + T.box.y * c),
        z = lowest - math.max(0, T.box.z) - 0.05, heading = heading, steep = highest - lowest > 1.2 }
    T.ghost:SetWorldPos(T.spot)
    T.ghost:SetAngles({ x = 0, y = 0, z = heading })
end

function T.Place()
    local spot, hut = T.spot, HUTS[T.hut]
    if not spot then return end
    if spot.steep then say("The ground is too steep here", "steep") return end
    if T.logs < hut.cost then
        say("You need " .. (hut.cost - T.logs) .. " more logs", "short_" .. (hut.cost - T.logs))
        return
    end
    T.logs = T.logs - hut.cost
    local e = T.ghost
    T.ghost = nil
    solid(e)
    table.insert(T.placed, e)
    stopBuilding()
    sound(5)
    say("Hut built. Logs left: " .. T.logs, "built")
end

TreeTest_ready = 1   -- last line: only set if the whole script ran
)lua";

// A number from the game's Lua state, or fallback if it is not there.
float Number(const char* name, float fallback)
{
    struct Any { int type; int pad; union { float number; const void* ptr; float vec[4]; }; };
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (!env || !env->pScriptSystem)
        return fallback;
    Any any{};                                   // type 0 = accept anything
    if (!env->pScriptSystem->GetGlobalAny(name, reinterpret_cast<ScriptAnyValue&>(any)))
        return fallback;
    return any.type == 4 ? any.number : fallback;  // 4 = number
}

void RunFormat(const char* format, ...)
{
    char code[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(code, sizeof(code), format, args);
    va_end(args);
    RunLua(code);
}

bool Ready()
{
    if (Number("TreeTest_ready", 0) == 1)
        return true;
    static int attempts = 0;
    const bool report = attempts < 5;            // don't flood the log
    if (report) {
        ++attempts;
        RunLua("System.LogAlways('[TreeTest] probe: Lua runs')");
    }
    const bool ran = RunLua(kGame);
    const bool ok = Number("TreeTest_ready", 0) == 1;
    if (report) {
        Log("[TreeTest] attempt %d: ExecuteBuffer %d, ready read back %d", attempts, int(ran), int(ok));
        RunLua("System.LogAlways('[TreeTest] probe: table=' .. type(TreeTest) "
               ".. ' ready=' .. tostring(TreeTest_ready))");
    }
    return ok;
}

bool Has(const std::string& text, const char* word) { return text.find(word) != std::string::npos; }

// A single log from the game's own files.
std::string LogModel()
{
    return "objects/natural/vegetation/trees/fallen_trees/tree_log_b.cgf";
}

void Fell(const Found& f)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    float yaw = 0, scale = 1;
    const std::string model = Model(f.node, yaw, scale);
    Log("[TreeTest] felling size %d, scale %.2f, model %s", f.radius, scale, model.c_str());
    if (model.empty() || !Ready())
        return;
    const std::string stump = StumpModel();
    std::string wood = LogModel();
    if (wood.empty())
        wood = stump;
    static int number = 0;
    ++number;
    SetGone(f.node, true);
    g_felled.push_back({ f.node, number });
    const float away = std::atan2(f.y - cam.m13, f.x - cam.m03);   // falls away from Henry
    RunFormat("TreeTest.logModel = [[%s]] TreeTest.chipModel = [[%s]]", wood.c_str(), stump.c_str());
    RunFormat("local ok, e = pcall(TreeTest.Fell, %d, %.3f, %.3f, %.3f, %.4f, %.4f, %.4f, [[%s]], [[%s]]) "
           "if not ok then System.LogAlways('[TreeTest] fell failed: ' .. tostring(e)) end",
           number, f.x, f.y, f.z, yaw, scale, away, model.c_str(), stump.c_str());
}

// Calls a script function with the camera position and view direction.
void WithView(const char* function)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    RunFormat("local ok, e = pcall(TreeTest.%s, %.3f, %.3f, %.3f, %.4f, %.4f, %.4f) "
           "if not ok then System.LogAlways('[TreeTest] %s: ' .. tostring(e)) end",
           function, cam.m03, cam.m13, cam.m23, cam.m01, cam.m11, cam.m21, function);
}

char* g_shaking = nullptr;
ULONGLONG g_shakeEnd = 0;

void Shake(char* node, float distance)
{
    void** table = *reinterpret_cast<void***>(node);
    const Vec3 move(distance, 0.0f, 0.0f);
    reinterpret_cast<void (*)(void*, const Vec3&)>(table[20])(node, move);
}

void EndShake()
{
    if (g_shaking && StillVegetation(g_shaking))
        Shake(g_shaking, -0.05f);
    g_shaking = nullptr;
}

// 1 chop, 2 creak, 3 crash, 4 pick up, 5 hammering. A file named chop.wav,
// creak.wav etc. in a "TreeTestSounds" folder beside the DLL replaces the built-in one.
std::vector<char> MakeSound(int kind)
{
    constexpr int rate = 22050;
    const float length[] = { 0, 0.22f, 1.4f, 1.6f, 0.18f, 1.5f };
    const int count = int(rate * length[kind]);
    std::vector<char> wav(44 + count * 2, 0);
    auto put = [&](int at, uint32_t value, int bytes) { std::memcpy(&wav[at], &value, bytes); };
    std::memcpy(&wav[0], "RIFF", 4); put(4, 36 + count * 2, 4); std::memcpy(&wav[8], "WAVEfmt ", 8);
    put(16, 16, 4); put(20, 1, 2); put(22, 1, 2); put(24, rate, 4); put(28, rate * 2, 4);
    put(32, 2, 2); put(34, 16, 2); std::memcpy(&wav[36], "data", 4); put(40, count * 2, 4);
    uint32_t seed = 12345;
    float low = 0;
    for (int i = 0; i < count; ++i) {
        const float t = float(i) / rate;
        seed = seed * 1103515245u + 12345u;
        const float noise = float((seed >> 16) & 0x7fff) / 16384.0f - 1.0f;
        low += (noise - low) * 0.12f;
        auto knock = [&](float at, float pitch) {
            const float u = t - at;
            return u < 0 ? 0.0f : std::exp(-u * 28) * std::sin(6.2832f * pitch * u) * 0.7f
                                + std::exp(-u * 60) * noise * 0.5f;
        };
        float v = 0;
        if (kind == 1) v = knock(0, 140);
        if (kind == 2) v = low * 1.6f * std::pow(std::fabs(std::sin(6.2832f * (7 + 9 * t) * t)), 6.0f) * (t / 1.4f);
        if (kind == 3) v = low * 2.2f * std::exp(-t * 2.5f) + knock(0, 60) + knock(0.18f, 90) * 0.5f;
        if (kind == 4) v = knock(0, 220) * 0.6f;
        if (kind == 5) v = knock(0, 180) + knock(0.35f, 165) + knock(0.7f, 190) + knock(1.05f, 170);
        const short sample = short((v > 1 ? 1 : v < -1 ? -1 : v) * 22000);
        std::memcpy(&wav[44 + i * 2], &sample, 2);
    }
    return wav;
}

void Play(int kind)
{
    if (kind < 1 || kind > 5)
        return;
    static const char* const names[] = { "", "chop", "creak", "crash", "pickup", "build" };
    HMODULE self = nullptr;
    char path[MAX_PATH]{};
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Play), &self);
    GetModuleFileNameA(self, path, MAX_PATH);
    std::string file(path);
    file = file.substr(0, file.find_last_of('\\') + 1) + "TreeTestSounds\\" + names[kind] + ".wav";
    if (GetFileAttributesA(file.c_str()) != INVALID_FILE_ATTRIBUTES) {
        PlaySoundA(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
        return;
    }
    static std::vector<char> built[6];          // must outlive asynchronous playback
    if (built[kind].empty())
        built[kind] = MakeSound(kind);
    PlaySoundA(built[kind].data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

ULONGLONG g_chopAt = 0;                          // when the axe lands

void Swing()
{
    static char* target = nullptr;
    static int hits = 0;
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    CURSORINFO cursor{ sizeof(CURSORINFO) };
    if (now - last < (Number("TreeTest_used", 0) == 2 ? 300u : 900u)
        || (GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING)) || !Ready())
        return;
    WithView("Swing");                  // building, and chopping a fallen trunk
    if (Number("TreeTest_used", 0) != 0) {
        last = now;
        return;
    }
    Found f;
    if (Number("TreeTest_axe", 0) != 1 || !Aimed(3.0f, f))
        return;
    last = now;
    if (f.node != target) {
        target = f.node;
        hits = 0;
        const std::string stump = StumpModel();
        RunFormat("TreeTest.chipModel = [[%s]]", stump.c_str());
    }
    ++hits;
    g_chopAt = now + 300;
    Log("[TreeTest] hit %d of 6", hits);
    auto* env = SSystemGlobalEnvironment::GetInstance();
    const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
    const float dx = f.x - cam.m03, dy = f.y - cam.m13;
    const float far_ = std::sqrt(dx * dx + dy * dy) + 0.01f;
    RunFormat("pcall(TreeTest.Chips, { x = %.3f, y = %.3f, z = %.3f }, %.3f, %.3f, 10)",
           f.x - dx / far_ * 0.3f, f.y - dy / far_ * 0.3f, cam.m23 - 0.7f, -dx / far_, -dy / far_);
    EndShake();
    if (hits >= 6) {
        Fell(f);
        target = nullptr;
    } else {
        Shake(f.node, 0.05f);
        g_shaking = f.node;
        g_shakeEnd = now + 90;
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
    static bool click = false, f9 = false, f10 = false, g = false, bKey = false, n = false, right = false;
    static ULONGLONG frame = 0;
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pSystem) {
        const Matrix34& cam = env->pSystem->GetViewCamera().m_Matrix;
        g_px = cam.m03;
        g_py = cam.m13;
        const ULONGLONG now = GetTickCount64();
        if (g_shaking && now >= g_shakeEnd)
            EndShake();
        const bool swing = Pressed(VK_LBUTTON, click);
        const bool cycle = Pressed(VK_RBUTTON, right);
        const bool pick = Pressed('G', g), build = Pressed('B', bKey), turn = Pressed('N', n);
        const bool fell = Pressed(VK_F9, f9), restore = Pressed(VK_F10, f10);
        if (swing)
            Swing();
        if (g_chopAt && now >= g_chopAt) {
            g_chopAt = 0;
            Play(1);
        }
        static float played = 0;
        const float wanted = Number("TreeTest_soundCount", 0);
        if (wanted != played) {
            played = wanted;
            Play(int(Number("TreeTest_sound", 0)));
        }
        CURSORINFO pointer{ sizeof(CURSORINFO) };
        if (cycle && Number("TreeTest_building", 0) == 1
            && !(GetCursorInfo(&pointer) && (pointer.flags & CURSOR_SHOWING)))
            RunLua("pcall(TreeTest.Cycle)");
        if (pick && Ready())
            RunLua("pcall(TreeTest.PickUp)");
        if (build && Ready())
            RunLua("local ok, e = pcall(TreeTest.Build) if not ok then System.LogAlways('[TreeTest] build: ' .. tostring(e)) end");
        if (turn && Ready())
            RunLua("pcall(TreeTest.Turn)");
        if (now - frame > 30) {
            frame = now;
            if (Number("TreeTest_building", 0) == 1)
                WithView("Preview");             // does nothing unless building
        }
        Found f;
        if (fell && Aimed(10.0f, f))
            Fell(f);
        if (restore && !g_felled.empty()) {
            const Felled last = g_felled.back();
            g_felled.pop_back();
            if (StillVegetation(last.node)) {     // a save load may have replaced it
                SetGone(last.node, false);
                RunFormat("if TreeTest then pcall(TreeTest.Restore, %d) end", last.number);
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
    Log("[TreeTest] loaded, version 5 (logs and building)");
    std::thread(ScanLoop).detach();
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
