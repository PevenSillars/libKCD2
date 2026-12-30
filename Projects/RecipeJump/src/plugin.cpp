// RecipeJump (GPL-3.0, built on libKCD2; parts follow its Autobrew sample).
// Alchemy book contents page: Up/Down choose, Enter turns to it, F6 reopens.
// The title shows the selected recipe.
#include <cstring>
#include <string>
#include <vector>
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
#include "playermodule/C_AlchemyRecipeDatabase.h"
#include "entitymodule/C_Actor.h"
#include "rpgmodule/C_RPGModule.h"
#include "rpgmodule/I_RPGMinigames.h"
#include "rpgmodule/C_RPGMinigames.h"

using namespace wh::playermodule;
using wh::entitymodule::C_DocumentItem;

namespace {

C_Alchemy* g_alchemy = nullptr;   // set only while Henry is at a bench

struct Entry { uint32_t id; std::string name; };

std::vector<Entry> g_list;        // learned recipes, in page (id) order
int       g_cursor    = 0;
bool      g_showing   = false;    // contents page is drawn
bool      g_autoShown = false;
uint32_t  g_shownOn   = 0;        // page the contents was drawn over
ULONGLONG g_openedAt  = 0;
ULONGLONG g_drawnAt   = 0;

uint32_t  g_target    = 0;
bool      g_seeking   = false;
bool      g_shortcut  = false;    // try to reach the target in one turn
uint32_t  g_realPage  = 0;        // id to restore if that turn is ignored
int       g_redraws   = 0;        // extra draws left after opening
bool      g_waiting   = false;
uint32_t  g_before    = 0;
ULONGLONG g_sentAt    = 0;
ULONGLONG g_nextTurn  = 0;
int       g_misses    = 0;
int       g_turns     = 0;
float     g_oldSpeed  = 1.0f;

constexpr float kSpeed = 4.0f;    // page turn speed while jumping
constexpr int   kRows  = 14;       // recipes listed at once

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

void BuildList()
{
    g_list.clear();
    auto* ctx = wh::game::S_GameContext::GetInstance();
    wh::rpgmodule::I_RPGMinigames* rpg =
        ctx && ctx->m_pRPGModule ? ctx->m_pRPGModule->m_pMinigames : nullptr;
    auto* actor = g_alchemy->m_pPlayerActor;
    auto* soul = actor ? actor->m_pSoul : nullptr;
    if (!rpg || !soul)
        return;
    for (uint32_t id = 1; id < 20000; ++id) {
        auto* recipe = C_AlchemyRecipeDatabase::GetRecipeById(id);
        if (!recipe || !rpg->IsRecipeLearned(soul, id))
            continue;
        const std::string name = recipe->m_uiName.c_str();
        for (size_t i = 0; i < g_list.size(); ++i)
            if (g_list[i].name == name) {
                g_list.erase(g_list.begin() + i);
                break;
            }
        g_list.push_back({ id, name });
        Log(recipe->m_uiName.c_str(), id);
    }
    Log("learned recipes", uint32_t(g_list.size()));
}

void Draw(C_DocumentItem* book)
{
    if (!book->m_uiBook || g_list.empty())
        return;
    const int count = int(g_list.size());
    int first = g_cursor - kRows / 2;
    if (first > count - kRows) first = count - kRows;
    if (first < 0) first = 0;

    // The patched AlchemyBook.gfx reads this: keys split by ';', and in the
    // title slot "row of the cursor,recipe id for the picture".
    std::string keys;
    for (int i = first; i < count && i < first + kRows; ++i) {
        if (!keys.empty()) keys += ";";
        const std::string& key = g_list[i].name;
        keys += (!key.empty() && key[0] == '@') ? key.substr(1) : key;
    }
    const std::string info = std::to_string(g_cursor - first) + ","
                           + std::to_string(g_list[g_cursor].id);
    const CryStringT<char> id("rj_contents");
    const CryStringT<char> title(info.c_str());
    const CryStringT<char> body(keys.c_str());
    const std::vector<const I_AlchemyRecipeStep*> noSteps;
    // The flag picks one of two page buffers. Draw into both.
    book->m_uiBook->SetRecipe(id, title, body, noSteps, false, 1.0f);
    book->m_uiBook->SetRecipe(id, title, body, noSteps, true, 1.0f);
}

void Open(C_DocumentItem* book)
{
    BuildList();
    if (g_list.empty())
        return;
    g_shownOn = book->m_currentNumericPageId;
    g_cursor = 0;
    for (int i = 0; i < int(g_list.size()); ++i)
        if (g_list[i].id == g_shownOn)
            g_cursor = i;
    g_showing = true;
    g_drawnAt = 0;
    g_redraws = 3;
    Log("glossary opened over page", g_shownOn);
}

void StopSeek(C_DocumentItem* book, const char* why)
{
    g_seeking = false;
    if (book)
        book->m_pageTurnSpeedMultiplier = g_oldSpeed;
    Log(why, book ? book->m_currentNumericPageId : 0, uint32_t(g_turns));
}

void Seek(C_DocumentItem* book)
{
    const uint32_t current = book->m_currentNumericPageId;
    const ULONGLONG now = GetTickCount64();
    book->m_pageTurnSpeedMultiplier = kSpeed;

    // The game sometimes ignores a turn, so wait to see the id change.
    if (g_waiting) {
        if (current != g_before) {
            g_waiting = false;
            g_misses = 0;
            g_nextTurn = now + 350;
        } else if (now - g_sentAt > 900) {
            g_waiting = false;
            if (g_realPage) {                  // shortcut ignored: undo it
                book->m_currentNumericPageId = g_realPage;
                g_realPage = 0;
            }
            if (++g_misses >= 6)
                StopSeek(book, "gave up: id, turns");
        }
        return;
    }
    if (now < g_nextTurn)
        return;
    if (current == g_target && !g_shortcut) {
        StopSeek(book, "arrived: id, turns");
        return;
    }
    if (++g_turns > 150) {
        StopSeek(book, "gave up: id, turns");
        return;
    }
    // Pages are in id order, so head straight for the target.
    bool forward = g_target > current;
    g_realPage = 0;
    uint32_t from = current;
    if (g_shortcut && current == g_target) {
        // Already underneath the contents: turn away, then come back.
        g_shortcut = false;
        forward = current != g_list.back().id;
    } else if (g_shortcut) {
        // Pretend to be on the page next to the target, then turn once.
        g_shortcut = false;
        size_t i = 0;
        while (i + 1 < g_list.size() && g_list[i].id != g_target)
            ++i;
        forward = i > 0 && current != g_list.back().id;
        if (!forward && i + 1 >= g_list.size())
            forward = true;
        from = g_list[forward ? i - 1 : i + 1].id;
        g_realPage = current;
        book->m_currentNumericPageId = from;
    }
    g_before = from;
    g_sentAt = now;
    g_waiting = true;
    TurnPage(forward);
}

void Update()
{
    static bool f6 = false, up = false, down = false, enter = false;
    static bool keyA = false, keyD = false, keyQ = false;
    const bool prevPage = Pressed('A', keyA);
    const bool nextPage = Pressed('D', keyD);
    const bool herbs = Pressed('Q', keyQ);
    const bool reopen = Pressed(VK_F6, f6);
    const bool goUp = Pressed(VK_UP, up);
    const bool goDown = Pressed(VK_DOWN, down);
    const bool choose = Pressed(VK_RETURN, enter);

    C_DocumentItem* book = OpenBook();
    if (!book) {
        g_seeking = g_showing = g_autoShown = false;
        g_openedAt = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!g_openedAt)
        g_openedAt = now;

    if (g_seeking) {
        Seek(book);
        return;
    }
    if ((!g_autoShown && now - g_openedAt > 800) || (reopen && !g_showing)) {
        g_autoShown = true;
        Open(book);
        return;
    }
    if (!g_showing)
        return;
    if (prevPage || nextPage || herbs) {               // player moved on
        g_showing = false;
        Log("glossary closed by page key, page", book->m_currentNumericPageId);
        return;
    }
    if (book->m_currentNumericPageId != g_shownOn) {
        g_shownOn = book->m_currentNumericPageId;
        Log("page id changed under glossary", g_shownOn);
    }
    const int count = int(g_list.size());
    if (goUp || goDown) {
        g_cursor = (g_cursor + (goDown ? 1 : count - 1)) % count;
        g_drawnAt = 0;
    }
    if (choose) {
        g_showing = false;
        g_target = g_list[g_cursor].id;
        g_shortcut = g_list.size() > 1;
        g_waiting = false;
        g_misses = g_turns = 0;
        g_nextTurn = 0;
        g_oldSpeed = book->m_pageTurnSpeedMultiplier;
        g_seeking = true;
        Log("jump: from, to", book->m_currentNumericPageId, g_target);
        return;
    }
    // The game redraws the page after opening, so keep putting ours back.
    if (!g_drawnAt || (g_redraws > 0 && now - g_drawnAt > 500)) {
        if (g_drawnAt) --g_redraws;
        g_drawnAt = now;
        Draw(book);
    }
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
