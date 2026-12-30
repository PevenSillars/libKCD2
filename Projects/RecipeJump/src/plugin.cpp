// RecipeJump test plugin (GPL-3.0, built on libKCD2; parts follow its Autobrew sample).
// In the alchemy book: F7 remembers the open recipe, F8 flips back to it.
#include <cstring>
#include <MinHook.h>

#include "KCSE/KCSEAPI.h"
#include "REL.h"
#include "crysystem/SSystemGlobalEnvironment.h"
#include "crysystem/CCryAction.h"
#include "entitymodule/C_DocumentItem.h"
#include "game/S_GameContext.h"
#include "playermodule/C_PlayerModule.h"
#include "playermodule/C_ActionSets.h"
#include "playermodule/C_Alchemy.h"

using namespace wh::playermodule;
using wh::entitymodule::C_DocumentItem;

namespace {

C_Alchemy* g_alchemy = nullptr;   // set only while Henry is at a bench

uint32_t  g_target    = 0;        // recipe remembered with F7
bool      g_seeking   = false;
bool      g_rewinding = false;    // first back to the start, then forward
int       g_turns     = 0;
ULONGLONG g_nextTurn  = 0;
bool      g_waiting   = false;    // a turn was sent, page id not changed yet
uint32_t  g_before    = 0;
ULONGLONG g_sentAt    = 0;
int       g_misses    = 0;        // turns in a row that changed nothing

void Log(const char* text, uint32_t a = 0, uint32_t b = 0)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways("[RecipeJump] %s (%u, %u)", text, a, b);
}

C_DocumentItem* OpenBook()
{
    if (!g_alchemy || std::strcmp(g_alchemy->m_currentContext.c_str(), "alchemy_reading") != 0)
        return nullptr;
    const EntityId id = EntityId(g_alchemy->m_brewState.m_kindEntityId[E_AlchemyVerb::OpenBook]);
    auto* fw = CCryAction::GetInstance();
    auto* items = fw ? fw->GetIItemSystem() : nullptr;
    if (!id || !items)
        return nullptr;
    auto* book = reinterpret_cast<C_DocumentItem*>(items->GetItem(id));
    if (!book || book->m_bookKind != wh::entitymodule::E_DocumentBookKind::AlchemyBook
        || book->m_useGuidPageNavigation)
        return nullptr;
    return book;
}

void TurnPage(bool forward)
{
    auto* ctx = wh::game::S_GameContext::GetInstance();
    auto* player = ctx ? ctx->m_pPlayerModule : nullptr;
    if (player && player->m_pActionSets)
        static_cast<C_ActionSets*>(player->m_pActionSets)
            ->TriggerAction(forward ? "read_next" : "read_prev");
}

bool Pressed(int key, bool& wasDown)
{
    const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
    const bool pressed = down && !wasDown;
    wasDown = down;
    return pressed;
}

void Update()
{
    static bool f7 = false, f8 = false;
    const bool remember = Pressed(VK_F7, f7);
    const bool jump = Pressed(VK_F8, f8);

    C_DocumentItem* book = OpenBook();
    if (!book) {
        g_seeking = false;
        return;
    }
    const uint32_t current = book->m_currentNumericPageId;

    if (remember && !g_seeking) {
        g_target = current;
        Log("remembered page id", current);
    }
    if (jump && g_target && !g_seeking) {
        g_seeking = g_rewinding = true;
        g_turns = 0;
        g_waiting = false;
        g_misses = 0;
        g_nextTurn = 0;
        Log("jump: from, to", current, g_target);
    }
    if (!g_seeking)
        return;

    const ULONGLONG now = GetTickCount64();
    if (current == g_target) {
        g_seeking = false;
        Log("arrived: id, turns", current, uint32_t(g_turns));
        return;
    }

    // Don't trust the can-turn flags (both read false in game). Try a turn and
    // watch the page id. The game sometimes ignores a turn, so only four
    // misses in a row count as the end of the book.
    if (g_waiting) {
        if (current != g_before) {
            g_waiting = false;
            g_misses = 0;
            g_nextTurn = now + 900;       // let the animation finish
        } else if (now - g_sentAt > 1500) {
            g_waiting = false;
            if (++g_misses < 4) {
                Log("turn ignored, retrying: id, misses", current, uint32_t(g_misses));
                return;
            }
            g_misses = 0;
            if (g_rewinding) {
                g_rewinding = false;      // at the start: now go forward
                Log("no change going back: id, flags", current,
                    uint32_t(book->m_canTurnPreviousPage) * 10 + uint32_t(book->m_canTurnNextPage));
            } else {
                g_seeking = false;
                Log("gave up, no change going forward: id, turns", current, uint32_t(g_turns));
            }
        }
        return;
    }
    if (now < g_nextTurn)
        return;
    if (++g_turns > 150) {
        g_seeking = false;
        Log("gave up, too many turns: id, turns", current, uint32_t(g_turns));
        return;
    }
    Log(g_rewinding ? "turn back: id, turns" : "turn forward: id, turns", current, uint32_t(g_turns));
    g_before = current;
    g_sentAt = now;
    g_waiting = true;
    TurnPage(!g_rewinding);
}

void Tick()
{
    Update();
    KCSE::GetTaskInterface()->AddTask(&Tick);
}

// Same two game functions the Autobrew sample hooks to track a bench session.
char (*g_origStart)(C_Alchemy*, uint32_t) = nullptr;
uint64_t (*g_origEnd)(C_Alchemy*) = nullptr;

char OnStart(C_Alchemy* self, uint32_t table)
{
    const char ok = g_origStart(self, table);
    if (ok)
        g_alchemy = self;
    return ok;
}

uint64_t OnEnd(C_Alchemy* self)
{
    g_alchemy = nullptr;
    g_seeking = false;
    return g_origEnd(self);
}

bool Hook(uint64_t relId, void* detour, void** original)
{
    void* target = reinterpret_cast<void*>(REL::ID(relId).address());
    return MH_CreateHook(target, detour, original) == MH_OK && MH_EnableHook(target) == MH_OK;
}

}  // namespace

KCSE_PLUGIN_INFO("RecipeJump", "RecipeJump", 1);
KCSE_PLUGIN_LOAD(kcse)
{
    if (MH_Initialize() != MH_OK)
        return false;
    if (!Hook(47131, reinterpret_cast<void*>(&OnStart), reinterpret_cast<void**>(&g_origStart))
        || !Hook(54603, reinterpret_cast<void*>(&OnEnd), reinterpret_cast<void**>(&g_origEnd)))
        return false;
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
