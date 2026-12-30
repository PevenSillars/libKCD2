// RecipeJump (GPL-3.0, built on libKCD2; parts follow its Autobrew sample).
// Alchemy book contents page: Up/Down choose, Enter turns to it.
// Hold G, or turn back from the first recipe, to flip back to it.
#include <cstdlib>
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
bool      g_replace   = true;     // show the contents instead of a recipe
bool      g_listFresh = false;
ULONGLONG g_lostAt    = 0;
bool      g_flipping  = false;    // turning back to the contents
bool      g_leaving   = false;    // turning from the contents to recipe one
ULONGLONG g_turnAt    = 0;        // when that turn was sent
ULONGLONG g_changedAt = 0;        // when the page id changed during it
uint32_t  g_fakePage  = 0;        // id the turn started from
uint32_t  g_lastPage  = 0;        // id on the previous tick

struct PageData {                 // the game's own draw of the first recipe
    bool valid = false;
    std::string id, name, desc;
    std::vector<const I_AlchemyRecipeStep*> steps;
    float dyslexia = 1.0f;
} g_first;
uint32_t  g_shownOn   = 0;        // page the contents was drawn over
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

using SetRecipeFn = void (*)(void*, const CryStringT<char>&, const CryStringT<char>&,
    const CryStringT<char>&, const std::vector<const I_AlchemyRecipeStep*>&, bool, float);
SetRecipeFn g_origSetRecipe = nullptr;

// The patched AlchemyBook.gfx reads this: keys split by ';', and in the title
// slot "row of the cursor,recipe id for the picture".
void Compose(std::string& info, std::string& keys)
{
    const int count = int(g_list.size());
    int first = g_cursor - kRows / 2;
    if (first > count - kRows) first = count - kRows;
    if (first < 0) first = 0;
    keys.clear();
    for (int i = first; i < count && i < first + kRows; ++i) {
        if (!keys.empty()) keys += ";";
        const std::string& key = g_list[i].name;
        keys += (!key.empty() && key[0] == '@') ? key.substr(1) : key;
    }
    info = std::to_string(g_cursor - first) + "," + std::to_string(g_list[g_cursor].id);
}

void Draw(C_DocumentItem* book)
{
    if (!book->m_uiBook || g_list.empty())
        return;
    std::string info, keys;
    Compose(info, keys);
    const CryStringT<char> id("rj_contents");
    const CryStringT<char> title(info.c_str());
    const CryStringT<char> body(keys.c_str());
    const std::vector<const I_AlchemyRecipeStep*> noSteps;
    // The flag picks one of two page buffers. Draw into both.
    book->m_uiBook->SetRecipe(id, title, body, noSteps, false, 1.0f);
    book->m_uiBook->SetRecipe(id, title, body, noSteps, true, 1.0f);
}

void EnsureList()
{
    if (g_listFresh || !g_alchemy || !g_alchemy->m_pPlayerActor)
        return;
    BuildList();
    g_listFresh = !g_list.empty();
    if (g_cursor >= int(g_list.size()))
        g_cursor = 0;
}

void SetCursor(uint32_t recipeId)
{
    g_cursor = 0;
    for (int i = 0; i < int(g_list.size()); ++i)
        if (g_list[i].id == recipeId)
            g_cursor = i;
}

// The game draws the first recipe as the book opens: swap in the contents.
void OnSetRecipe(void* self, const CryStringT<char>& id, const CryStringT<char>& name,
    const CryStringT<char>& desc, const std::vector<const I_AlchemyRecipeStep*>& steps,
    bool right, float dyslexia)
{
    const bool mine = std::strcmp(id.c_str(), "rj_contents") == 0;
    const bool back = (GetAsyncKeyState('A') & 0x8000) != 0;
    const bool next = (GetAsyncKeyState('D') & 0x8000) != 0;
    if (g_alchemy && !mine) {
        EnsureList();
        if (!g_list.empty() && uint32_t(std::atoi(id.c_str())) == g_list.front().id) {
            g_first.valid = true;
            g_first.id = id.c_str();
            g_first.name = name.c_str();
            g_first.desc = desc.c_str();
            g_first.steps = steps;
            g_first.dyslexia = dyslexia;
        }
        // D on the contents: the game asks for recipe two, show recipe one.
        if (g_first.valid && (g_leaving || (g_showing && next))) {
            const CryStringT<char> myId(g_first.id.c_str());
            const CryStringT<char> title(g_first.name.c_str());
            const CryStringT<char> body(g_first.desc.c_str());
            g_origSetRecipe(self, myId, title, body, g_first.steps, right, g_first.dyslexia);
            return;
        }
        if (g_replace && !g_seeking && !g_list.empty()
            && (g_flipping || g_showing || (!back && !next))) {
            if (!g_showing && !g_flipping)
                SetCursor(uint32_t(std::atoi(id.c_str())));
            std::string info, keys;
            Compose(info, keys);
            const CryStringT<char> myId("rj_contents");
            const CryStringT<char> title(info.c_str());
            const CryStringT<char> body(keys.c_str());
            const std::vector<const I_AlchemyRecipeStep*> noSteps;
            g_origSetRecipe(self, myId, title, body, noSteps, right, 1.0f);
            return;
        }
    }
    g_origSetRecipe(self, id, name, desc, steps, right, dyslexia);
}

void Open(C_DocumentItem* book)
{
    EnsureList();
    if (g_list.empty())
        return;
    g_shownOn = book->m_currentNumericPageId;
    SetCursor(g_shownOn);
    // The contents sits in front of recipe one, so D always leads there.
    g_shownOn = g_list.front().id;
    book->m_currentNumericPageId = g_shownOn;
    g_replace = g_showing = true;
    g_drawnAt = 0;
    g_redraws = 1;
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

// Turn back onto the first spread with the game's own animation.
void FlipToContents(C_DocumentItem* book)
{
    EnsureList();
    if (g_list.size() < 2) {
        Open(book);
        return;
    }
    SetCursor(book->m_currentNumericPageId);
    g_fakePage = g_list[1].id;
    book->m_currentNumericPageId = g_fakePage;
    g_replace = g_flipping = true;
    g_turnAt = GetTickCount64();
    g_changedAt = 0;
    TurnPage(false);
}

void LeaveContents()
{
    g_showing = g_replace = false;
    g_leaving = true;
    g_turnAt = GetTickCount64();
    g_changedAt = 0;
}

// Returns true while a flip to or from the contents is still running.
bool Flipping(C_DocumentItem* book, ULONGLONG now)
{
    if (!g_flipping && !g_leaving)
        return false;
    const uint32_t start = g_flipping ? g_fakePage : g_list.front().id;
    if (!g_changedAt && book->m_currentNumericPageId != start)
        g_changedAt = now;
    if (g_changedAt && now - g_changedAt > 700) {
        if (g_flipping) {
            g_showing = true;
            g_shownOn = book->m_currentNumericPageId;
            g_drawnAt = 0;
            g_redraws = 1;
        } else {
            book->m_currentNumericPageId = g_list.front().id;
        }
        g_flipping = g_leaving = false;
    } else if (!g_changedAt && now - g_turnAt > 1500) {
        Log("flip ignored: flipping, page", g_flipping, start);
        const bool wasFlipping = g_flipping;
        g_flipping = g_leaving = false;
        if (wasFlipping)
            Open(book);               // no animation, but still get there
    }
    return true;
}

void Update()
{
    static bool g = false, up = false, down = false, enter = false;
    static bool keyA = false, keyD = false, keyQ = false;
    const bool prevPage = Pressed('A', keyA);
    const bool nextPage = Pressed('D', keyD);
    const bool herbs = Pressed('Q', keyQ);
    static ULONGLONG gSince = 0;
    static bool gUsed = false;
    Pressed('G', g);
    const bool goUp = Pressed(VK_UP, up);
    const bool goDown = Pressed(VK_DOWN, down);
    const bool choose = Pressed(VK_RETURN, enter);

    C_DocumentItem* book = OpenBook();
    const ULONGLONG now = GetTickCount64();
    if (!book) {
        g_seeking = false;
        if (!g_lostAt)
            g_lostAt = now;
        else if (now - g_lostAt > 500) {   // book really closed
            g_replace = true;
            g_showing = g_listFresh = g_flipping = g_leaving = false;
            g_first.valid = false;
        }
        return;
    }
    g_lostAt = 0;

    if (g_seeking) {
        Seek(book);
        return;
    }
    if (Flipping(book, now))
        return;
    const uint32_t lastPage = g_lastPage;
    g_lastPage = book->m_currentNumericPageId;
    if (!g_showing && g_replace) {
        Open(book);
        return;
    }
    if (!g_showing) {
        if (!g)
            gSince = 0, gUsed = false;
        else if (!gSince)
            gSince = now;
        const bool held = gSince && !gUsed && now - gSince > 500;
        // Previous on the first recipe leads back to the contents.
        const bool before = prevPage && !g_list.empty() && lastPage == g_list.front().id
            && book->m_currentNumericPageId == g_list.front().id;
        if (held || before) {
            gUsed = true;
            FlipToContents(book);
        }
        return;
    }
    if (nextPage && g_first.valid) {
        LeaveContents();
        return;
    }
    if (prevPage || nextPage || herbs) {               // player moved on
        g_showing = g_replace = false;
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
    if (choose && g_cursor == 0 && g_first.valid) {
        LeaveContents();
        TurnPage(true);
        return;
    }
    if (choose) {
        g_showing = g_replace = false;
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
    g_replace = true;
    g_listFresh = g_showing = false;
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

// C_UIBook's I_UIBook table (game 1.5.6). Returns SetRecipe, or null if the
// name stored beside the table is not C_UIBook (a different game version).
void* FindSetRecipe()
{
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA("WHGame.dll"));
    if (!base)
        return nullptr;
    __try {
        void** table = reinterpret_cast<void**>(base + 0x3D2BE08);
        const auto* locator = reinterpret_cast<const uint32_t*>(table[-1]);
        const char* name = reinterpret_cast<const char*>(base + locator[3] + 16);
        return std::strstr(name, "C_UIBook") ? table[6] : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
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
    void* draw = FindSetRecipe();
    if (draw && MH_CreateHook(draw, reinterpret_cast<void*>(&OnSetRecipe),
                              reinterpret_cast<void**>(&g_origSetRecipe)) == MH_OK)
        MH_EnableHook(draw);
    Log("book drawing hooked", draw != nullptr);
    KCSE::GetTaskInterface()->AddTask(&Tick);
    return true;
}
