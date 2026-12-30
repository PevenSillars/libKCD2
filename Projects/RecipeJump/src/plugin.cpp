// RecipeJump (GPL-3.0, built on libKCD2; parts follow its Autobrew sample).
// Alchemy book contents page: Up/Down choose, Enter turns to it, F6 reopens.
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
bool      g_right     = false;    // which page the glossary goes on (F6 swaps)
bool      g_ourDraw   = false;    // true while the plugin is drawing

uint32_t  g_target    = 0;
bool      g_seeking   = false;
bool      g_bounce    = false;    // chosen page is underneath: turn away first
bool      g_waiting   = false;
uint32_t  g_before    = 0;
ULONGLONG g_sentAt    = 0;
ULONGLONG g_nextTurn  = 0;
int       g_misses    = 0;
int       g_turns     = 0;
float     g_oldSpeed  = 1.0f;

constexpr float kSpeed = 4.0f;    // page turn speed while jumping
constexpr int   kRows  = 9;       // recipes listed at once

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

// Diagnostic: log what the game sends to the book (vtable slots 6 and 7).
using SetRecipeFn = void (*)(void*, const CryStringT<char>&, const CryStringT<char>&,
    const CryStringT<char>&, const std::vector<const I_AlchemyRecipeStep*>&, bool, float);
using SetEmptyFn = void (*)(void*, bool);
SetRecipeFn g_origSetRecipe = nullptr;
SetEmptyFn  g_origSetEmpty = nullptr;

void LogText(const char* label, const char* text)
{
    auto* env = SSystemGlobalEnvironment::GetInstance();
    if (env && env->pLog)
        env->pLog->LogAlways("[RecipeJump] %s: %.300s", label, text);
}

void OnSetRecipe(void* self, const CryStringT<char>& id, const CryStringT<char>& name,
    const CryStringT<char>& desc, const std::vector<const I_AlchemyRecipeStep*>& steps,
    bool right, float dyslexia)
{
    if (!g_ourDraw) {
        Log("GAME SetRecipe: right, steps", right, uint32_t(steps.size()));
        LogText("  id", id.c_str());
        LogText("  name", name.c_str());
        LogText("  desc", desc.c_str());
        Log("  dyslexia x100", uint32_t(dyslexia * 100));
    }
    g_origSetRecipe(self, id, name, desc, steps, right, dyslexia);
}

void OnSetEmpty(void* self, bool right)
{
    if (!g_ourDraw)
        Log("GAME SetEmptyRecipe: right", right);
    g_origSetEmpty(self, right);
}

void HookBook(C_DocumentItem* book)
{
    static bool done = false;
    if (done || !book->m_uiBook)
        return;
    done = true;
    void** table = *reinterpret_cast<void***>(book->m_uiBook);
    if (MH_CreateHook(table[6], reinterpret_cast<void*>(&OnSetRecipe),
                      reinterpret_cast<void**>(&g_origSetRecipe)) == MH_OK)
        MH_EnableHook(table[6]);
    if (MH_CreateHook(table[7], reinterpret_cast<void*>(&OnSetEmpty),
                      reinterpret_cast<void**>(&g_origSetEmpty)) == MH_OK)
        MH_EnableHook(table[7]);
    Log("book drawing calls hooked");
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

    std::string text;
    for (int i = first; i < count && i < first + kRows; ++i) {
        const std::string& key = g_list[i].name;
        text += (i == g_cursor) ? "> " : "   ";
        text += key;
        text += "<br/>";
    }
    text += "<br/>Up / Down, then Enter. F6 swaps page.";

    const std::vector<const I_AlchemyRecipeStep*> noSteps;
    g_ourDraw = true;
    book->m_uiBook->SetRecipe(CryStringT<char>(""), CryStringT<char>("Contents"),
                              CryStringT<char>(text.c_str()), noSteps, g_right, 1.0f);
    g_ourDraw = false;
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
            g_bounce = false;
            g_misses = 0;
            g_nextTurn = now + 350;
        } else if (now - g_sentAt > 900) {
            g_waiting = false;
            if (++g_misses >= 6)
                StopSeek(book, "gave up: id, turns");
        }
        return;
    }
    if (now < g_nextTurn)
        return;
    if (current == g_target && !g_bounce) {
        StopSeek(book, "arrived: id, turns");
        return;
    }
    if (++g_turns > 150) {
        StopSeek(book, "gave up: id, turns");
        return;
    }
    // Pages are in id order, so head straight for the target.
    const bool forward = g_bounce ? g_target == g_list.front().id : g_target > current;
    g_before = current;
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
    HookBook(book);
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
    if (reopen) {
        g_right = !g_right;
        g_drawnAt = 0;
        Log("glossary moved: right", g_right);
    }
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
        g_bounce = g_target == book->m_currentNumericPageId;
        g_waiting = false;
        g_misses = g_turns = 0;
        g_nextTurn = 0;
        g_oldSpeed = book->m_pageTurnSpeedMultiplier;
        g_seeking = true;
        Log("jump: from, to", book->m_currentNumericPageId, g_target);
        return;
    }
    // The game redraws the page after opening, so keep putting ours back.
    if (now - g_drawnAt > 150) {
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
