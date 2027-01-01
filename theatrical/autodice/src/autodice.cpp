// autodice.cpp -- Theatrical AutoDice for Kingdom Come: Deliverance II (kcd2_autodice.dll).
// Copyright (C) 2026 Flubbermunchkin -- GNU GPL v3 (see LICENSE.txt).
//
// Henry plays his own turns at the dice table: after every throw he looks the dice over, sets aside the
// ones worth keeping one by one, then either throws the rest again or passes - through the same game
// functions the player's keys call (dice_hold, dice_score, dice_pass). The game itself throws the dice
// (with each die's own weights), scores, busts and moves the money; the mod never writes game state.
// The choice of dice and when to stop comes from dice_engine.h (expected-value play with the real
// weights of Henry's dice, the target score and how close the opponent is to winning).
// Badges are left to the player. Use: sit down to dice, press F3 (kcd2_autodice.ini); F3 again stops.
// F6, anywhere: which six of the dice Henry carries make the strongest set (dice_pick.h), from the side
// weights in the game's own item data; shown on screen and written to the log. While the game's "choose your
// dice" window is open they are also picked there, through the function a click on a die uses; the player
// still confirms the window.
// Game code is found by RTTI + signature at startup (kcd2_common.h); on a mismatch nothing is hooked.
// Log: kcd2_autodice.log next to the DLL.
//
// How the dice game is organised (build 15693, see NOTES.md):
//   C_Dice (minigame, vtbl[14] = per-frame update) +0x498 input state (5 = the player may act),
//     +0x4A0 C_DiceGameModel*.
//   C_DiceGameModel: +0x18 delegate (second vtable; slot 10 scores the dice currently held),
//     +0x20 / +0x30 player models (0 = Henry), +0x100 target score, +0x108 current state.
//   State C_PlayerTurnDiceGameState = a player chooses dice; state +0x18 = that player's model.
//   C_DiceGamePlayerModel: +0x18 points this turn, +0x30 banked total, +0x58 index,
//     +0xD8/+0xE0 dice on the table (vector of shared_ptr<C_DieModel>, 16 bytes each).
//   C_DieModel: +0x28 id, +0x40 state (0 free, 1 held this throw, 2 set aside earlier this turn), +0x58 face 0..5,
//     +0x88 six side weights (float), +0xA0 first side value (6 = joker face: devil's head die).
#include "kcd2_common.h"
#include "dice_engine.h"
#include "dice_turn.h"
#include "dice_pick.h"
#include <thread>
#include <atomic>
#include <mutex>
#include <random>
#include <string>

using kc::logf;
template<class T> static T& F(uintptr_t p, uintptr_t o) { return *(T*)(p + o); }
static uint64_t (*g_clock)() = GetTickCount64;

// ---------------- signatures (build 15693 addresses in comments; struct offsets stay literal) ----------------
static const char* SIG_UPDATE   = "F3 0F 10 89 60 05 00 00 E9 ?? ?? ?? ??";                       // C_Dice vtbl[14] 0x2E9272C
static const char* SIG_SCORE    = "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 90 78 01 00 00 84 C0 74 ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 83 C4 20 5B C3";   // dice_score handler 0x2E91B3C
static const char* SIG_PASS     = "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 90 78 01 00 00 84 C0 74 ?? 48 8B CB E8 ?? ?? ?? ?? 45 33 C0 48 8B 88 08 01 00 00 48 8D 50 18 48 8B 01 FF 90 B0 00 00 00 48 8B CB E8 ?? ?? ?? ?? 48 83 C4 20 5B C3";   // dice_pass handler 0x2E919E0
static const char* SIG_HOLDDIE  = "4C 8B 91 08 01 00 00 44 8B DA 48 8D 51 18 45 8A C8 45 8B C3 49 8B CA 49 8B 02 48 FF 60 60";   // C_DiceGameModel::HoldDie(id, hold) 0x2E97F64
static const char* SIG_HOLD_KEY = "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 01 48 8B F9 FF 90 78 01 00 00 84 C0 74 ?? 48 8D 54 24 20 48 8B CF E8 ?? ?? ?? ?? 48 8B 74 24 20 48 85 F6 74 ?? 48 8B 46 48 48 8B CF 8A 58 40 E8 ?? ?? ?? ?? 48 8B 56 48 80 FB 01 48 8B C8 41 0F 95 C0 8B 52 28 E8 ?? ?? ?? ??";   // dice_hold handler 0x2E8FA84 (calls HoldDie with die +0x28 / +0x40)
static const char* SIG_EVAL     = "4C 8B DC 48 83 EC 78 48 8D 05 ?? ?? ?? ?? 49 89 43 B8";          // C_DiceGameModel delegate vtbl[10] 0x2E947F4
static const char* SIG_GATE     = "83 B9 98 04 00 00 05 0F 94 C0 C3";                               // C_Dice vtbl[47] 0x2E8E45C: input state 5
static const char* SIG_GETMODEL = "40 53 48 83 EC 20 48 83 B9 A0 04 00 00 00 48 8B D9 75 ?? E8 ?? ?? ?? ?? 48 8B 83 A0 04 00 00 48 83 C4 20 5B C3";   // 0x2E8B054: C_Dice +0x4A0
static const char* SIG_CURPM    = "40 53 48 83 EC 20 48 8B 81 A0 04 00 00 48 8B D9 48 8B 88 08 01 00 00 48 8B 01 FF 50 20 48 63 40 58";   // 0x2E8A604: model +0x108 state, vtbl[4] player, +0x58
static const char* SIG_COLLECT  = "48 89 5C 24 18 55 56 57 48 83 EC 20 48 8B 02 41 8A E8 48 8B F2 48 3B 42 08 74 ?? 48 89 42 08 48 8B 99 D8 00 00 00 48 8B B9 E0 00 00 00 48 3B DF 74 ?? 48 8B 03 40 38 68 40 75 ?? 83 B8 A0 00 00 00 06 8B 48 58 75 ??";   // 0x2E89FF4: player dice +0xD8/+0xE0, die +0x40/+0xA0/+0x58
static const char* SIG_TURNPTS  = "4C 8B DC 49 89 4B 08 53 48 81 EC 80 00 00 00 41 8B 58 18";       // 0x2E8B508: player +0x18 points this turn
static const char* SIG_TOTAL    = "48 83 EC 28 44 8B 41 30 4C 8B CA 48 8B D1";                      // 0x2E95554: player +0x30 total
static const char* SIG_PLAYERS  = "48 89 5C 24 08 44 89 4C 24 20 44 89 44 24 18 57 48 83 EC 20 48 8B DA E8 ?? ?? ?? ?? 83 7C 24 40 00 48 8B F8 7C ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8D 54 24 40 48 8B 48 20 E8 ?? ?? ?? ?? 83 7C 24 48 00 7C ?? 48 8B CF E8 ?? ?? ?? ?? 48 8D 54 24 48 48 8B 48 30";   // Dice.SetScore 0x2ECF8C8: model +0x20/+0x30
static const char* SIG_TARGET   = "B8 A0 86 01 00 3B C8 0F 4C C1 48 8D B3 08 01 00 00 89 83 00 01 00 00";   // C_DiceGameModel ctor 0x2E7F4C8: +0x100 target, +0x108 state
static const char* SIG_WEIGHTS  = "45 88 48 40 49 89 48 48 49 8D 88 88 00 00 00 66 45 89 50 50 66 45 89 50 52 45 89 48 58";   // C_DieModel ctor 0x2E7F7C1: +0x40, +0x58, weights +0x88

// Only for "best dice" (F6); if one of these is missing that feature is off and the rest works.
static const char* SIG_FRAMEWORK_REF  = "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 50 40 84 C0";                        // mov rcx,[CCryAction*] (global 0x549D328)
static const char* SIG_GETCLIENTACTOR = "48 83 EC 28 48 8B 89 88 00 00 00 33 C0 48 85 C9 74 ?? E8 ?? ?? ?? ?? 48 83 C4 28 C3";   // CCryAction vtbl[64]
static const char* SIG_SS_UPDATE = "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B 3D ?? ?? ?? ?? 48 8B F1 33 D2 0F 29 74 24 20";   // CScriptSystem vtbl[1] 0xA26B94
static const char* SIG_SS_EXEC   = "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 48 83 EC 50 48 8B F9 48 89 50 E8";   // vtbl[6] ExecuteBuffer 0x4D4484

// Only for picking them in the game's dice window; if one of these is missing F6 just names the dice. Addresses: game build 0x6A39042B.
static const char* SIG_WIN_PICK     = "48 89 5C 24 08 44 88 44 24 18 55 56 57 48 8B EC 48 83 EC 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 41 8B F1 48 8B FA 48 8B D9 E8";   // 0x8E7D90: pick / put back (list, items, pick?, amount, tell the window)
static const char* SIG_WIN_GETUI    = "E8 ?? ?? ?? ?? 48 8D 54 24 40 48 8D 4C 24 20 4C 8B B0 C8 01 00 00";       // 0x2E7865E, dice action opening the window: modules +0x1C8
static const char* SIG_WIN_LISTENER = "48 8D 86 E8 00 00 00 48 89 45 58 EB ?? 48 89 5D 58 8B 8E F0 00 00 00";    // 0x2E7871F, same function: the action +0xE8 listens to the picks
static const char* SIG_WIN_SIX      = "83 F8 0F 75 ?? 4C 8B 7F 08 33 F6 48 8B 1F 49 3B DF 0F 84 ?? ?? ?? ?? 48 8B 0B E8 ?? ?? ?? ?? 83 F8 0F 8D 4E 01 0F 45 CE 48 83 C3 08 8B F1 49 3B DF 75 ?? 83 F9 06 7C";   // 0x2E741ED: each picked item is one die, a seventh pushes the first one out
static const char* SIG_WIN_OPEN     = "48 89 5C 24 10 55 56 57 41 56 41 57 48 8B EC 48 83 EC 30 4C 8D 79 A8 4C 8B F2 41 8A 47 69 48 8B F1 3C 02 0F 84 ?? ?? ?? ?? 3C 01 0F 84 ?? ?? ?? ?? 8A 02 48 83 C2 28 88 41 10";   // I_UIItemSelection vtbl[1] 0x6E68BC: +0x10 what is being chosen
static const char* SIG_WIN_LIST     = "48 8D 5E 58 49 8B D6 48 8B CB 48 8B B8 90 00 00 00";                      // 0x6E69CC, same function: +0x58 the item list
static const char* SIG_WIN_LISTOPEN = "48 8B 97 08 01 00 00 48 8D B3 E8 05 00 00 48 85 D2 74 ?? 48 8B 06 48 8B CE 48 89 93 88 06 00 00";   // 0x8E6F20: list +0x688 the listener (cleared when it closes)
static const char* SIG_WIN_CHOSEN   = "48 8B 81 60 06 00 00 48 39 81 68 06 00 00 0F 95 C0 88 81 50 07 00 00";    // 0x1F6A0CE: list +0x660/+0x668 the picked items
static const char* SIG_DIECLASS     = "0F 10 80 C8 00 00 00 0F 11 07 F2 0F 10 88 D8 00 00 00 F2 0F 11 4F 10";    // 0x2E7AFB8: side weights at +0xC8 of the die's item class

// ---------------- layout ----------------
// Inventory and items as in Autobrew (C_Actor soul +0x668, its inventory soul +0x198, items +0x08) and libKCD2's S_DieItemClass.
static const uintptr_t A_SOUL = 0x668, SOUL_INV = 0x198, INV_ITEMS = 0x08, I_CLASS = 0x48, I_AMOUNT = 0x50, ITEM_SIZE = 0xA8;
static const uintptr_t C_NAME = 0x18, C_WEIGHTS = 0xC8, C_VALUES = 0xE0, DIECLASS_SIZE = 0xF8;
static const uintptr_t UI_SELECTION = 0x1C8, W_KIND = 0x10, W_LIST = 0x58, L_CHOSEN = 0x660, L_LISTENER = 0x688, ACT_LISTENER = 0xE8;
static const uint8_t W_KIND_DICE = 5;
static const uintptr_t D_INPUT = 0x498, D_MODEL = 0x4A0;
static const uintptr_t M_DELEGATE = 0x18, M_PM0 = 0x20, M_PM1 = 0x30, M_TARGET = 0x100, M_STATE = 0x108;
static const uintptr_t S_PLAYER = 0x18;
static const uintptr_t P_TURN = 0x18, P_TOTAL = 0x30, P_DICE0 = 0xD8, P_DICE1 = 0xE0;
static const uintptr_t Z_ID = 0x28, Z_HELD = 0x40, Z_FACE = 0x58, Z_W = 0x88, Z_SIDE0 = 0xA0;
static const int INPUT_PLAYER = 5;

typedef void (*Update_t)(void*, float);
typedef void (*Action_t)(void*);                          // dice_score / dice_pass handlers (C_Dice*)
typedef void (*HoldDie_t)(void*, uint32_t, bool);         // C_DiceGameModel*, die id, hold
typedef bool (*Eval_t)(void*, bool, int*, void*, bool);   // delegate, held dice?, out score, functor, flag
static Update_t pOrigUpdate = nullptr;
static Action_t pScore = nullptr, pPass = nullptr;
static HoldDie_t pHoldDie = nullptr;
static Eval_t pEval = nullptr;
static uintptr_t vtPlayerTurn = 0, vtDie = 0, vtPlayer = 0, vtModel = 0;

// ---------------- settings ----------------
static kc::Hotkey g_key, g_bestKey;
static double g_speed = 1.0, g_risk = 1.0;
static bool g_pickIt = true, g_pickAlways = false;            // F6 in the dice window picks them; without the key, each time it opens

// ---------------- reading the game ----------------
struct Snap {
    uintptr_t dice = 0, model = 0, state = 0, pm = 0, opp = 0;
    bool turn = false;        // Henry may choose dice now
    int target = 0, turnPts = 0, total = 0, oppTotal = 0;
    std::vector<uintptr_t> dieObj;
    std::vector<dice::Die> table;     // all dice in the player's table vector
    std::vector<uint8_t> held;        // die state: dice::FREE / HELD / LOCKED
    std::vector<dice::Die> oppDice;
};
static bool read_dice(uintptr_t pm, std::vector<uintptr_t>& obj, std::vector<dice::Die>& out, std::vector<uint8_t>* held) {
    uintptr_t b = F<uintptr_t>(pm, P_DICE0), e = F<uintptr_t>(pm, P_DICE1);
    if (e < b || (e - b) % 16 || (e - b) / 16 > 6) return false;
    for (uintptr_t p = b; p < e; p += 16) {
        uintptr_t z = F<uintptr_t>(p, 0);
        if (!z || !kc::is_a(z, vtDie)) return false;
        dice::Die d;
        d.id = F<int>(z, Z_ID);
        int face = F<int>(z, Z_FACE);
        if (face < 0 || face > 5) return false;
        d.jokerFace0 = F<int>(z, Z_SIDE0) == 6;
        d.face = (d.jokerFace0 && face == 0) ? dice::JOKER : face;
        float s = 0; bool ok = true;
        for (int i = 0; i < 6; i++) { float w = F<float>(z, Z_W + 4 * i); if (!(w >= 0.f && w < 1000.f)) ok = false; d.w[i] = w; s += w; }
        if (!ok || s <= 0.f) for (float& w : d.w) w = 1.f;
        obj.push_back(z); out.push_back(d);
        uint8_t st = F<uint8_t>(z, Z_HELD); if (st > dice::LOCKED) return false;
        if (held) held->push_back(st);
    }
    return true;
}
static bool snap(uintptr_t dice, Snap& s) {
    s = Snap{}; s.dice = dice;
    s.model = F<uintptr_t>(dice, D_MODEL);
    if (!s.model || !kc::is_a(s.model, vtModel)) return false;
    s.state = F<uintptr_t>(s.model, M_STATE);
    uintptr_t pm0 = F<uintptr_t>(s.model, M_PM0), pm1 = F<uintptr_t>(s.model, M_PM1);
    if (!s.state || !pm0 || !pm1 || !kc::is_a(pm0, vtPlayer) || !kc::is_a(pm1, vtPlayer)) return false;
    s.pm = pm0; s.opp = pm1;
    s.target = F<int>(s.model, M_TARGET);
    s.turnPts = F<int>(pm0, P_TURN); s.total = F<int>(pm0, P_TOTAL); s.oppTotal = F<int>(pm1, P_TOTAL);
    s.turn = F<int>(dice, D_INPUT) == INPUT_PLAYER && kc::is_a(s.state, vtPlayerTurn) && F<uintptr_t>(s.state, S_PLAYER) == pm0;
    if (!read_dice(pm0, s.dieObj, s.table, &s.held)) return false;
    std::vector<uintptr_t> o; read_dice(pm1, o, s.oppDice, nullptr);
    return true;
}
static void faces_str(const Snap& s, char* out, size_t cap) {
    size_t k = 0; out[0] = 0;
    for (size_t i = 0; i < s.table.size() && k + 8 < cap; i++)
        k += sprintf_s(out + k, cap - k, "%s%s%s", i ? " " : "", s.table[i].face == dice::JOKER ? "J" : std::to_string(s.table[i].face + 1).c_str(),
                       s.held[i] == dice::LOCKED ? "#" : s.held[i] == dice::HELD ? "*" : "");
}
static std::vector<dice::TableDie> table_of(const Snap& s) {
    std::vector<dice::TableDie> t(s.table.size());
    for (size_t i = 0; i < t.size(); i++) { t[i].die = s.table[i]; t[i].state = s.held[i]; }
    return t;
}

// ---------------- the decision runs on a worker thread (the first one of a game can take a moment) ----------------
static std::mutex g_mx;
static std::atomic<int> g_job{0};          // 0 idle, 1 running, 2 done
static dice::Decision g_result; static double g_threat = 0;
static void think(dice::Context cx, std::vector<dice::Die> table, std::vector<dice::Die> aside, std::vector<dice::Die> opp, int turn) {
    std::thread([=]() {
        std::vector<const dice::Die*> op; for (auto& x : opp) op.push_back(&x);
        dice::Context c = cx;
        c.oppThreat = dice::win_this_turn(std::max(50, c.target - c.opp), dice::avg_dist(op));
        dice::Decision d = dice::decide(c, table, aside, turn);
        { std::lock_guard<std::mutex> l(g_mx); g_result = d; g_threat = c.oppThreat; }
        g_job = 2;
    }).detach();
}

// ---------------- Henry's turn ----------------
enum Phase { IDLE, LOOK, THINK, HOLD, CHECK, ACT, WAIT };
static const char* PH[] = {"idle", "look", "think", "hold", "check", "act", "wait"};
static bool g_on = false, g_dead = false;
static Phase g_ph = IDLE;
static uint64_t g_at = 0, g_since = 0;
static uintptr_t g_dice = 0, g_waitState = 0;
static dice::Decision g_plan;
static dice::ThrowView g_view;             // the dice the plan was made for (free = just thrown, aside = locked)
static dice::Context g_cx; static int g_turnAtLook = 0;
static uintptr_t g_logState = 0; static int g_logInput = -1;
static uintptr_t g_base = 0;
static std::vector<int> g_wantIds;         // die ids to be held
static bool g_jokerRefused = false;         // the game does not score a devil's head on its own
static int g_holdTries = 0, g_throws = 0, g_turns = 0, g_lastTotal = 0;
static std::mt19937 g_rng(GetTickCount());
static uint64_t pause_ms(int lo, int hi) { return (uint64_t)(std::uniform_int_distribution<int>(lo, hi)(g_rng) / g_speed); }

static void stop(const char* why) { if (g_on) logf("stop: %s", why); g_on = false; g_ph = IDLE; }
static void enter(Phase p, uint64_t delay) { g_ph = p; g_at = g_clock() + delay; g_since = g_clock(); }

static void tick(uintptr_t dice) {
    uint64_t now = g_clock();
    if (g_key.pressed()) {
        if (g_on) { stop("user key"); return; }
        g_on = true; g_ph = IDLE; logf("on: Henry plays his own turns (%s again stops)", "key");
    }
    if (!g_on) return;
    if (dice != g_dice) { g_dice = dice; g_ph = IDLE; }
    Snap s;
    if (!snap(dice, s)) { if (g_ph != IDLE) KC_DLOG("dice table not readable right now - waiting"); g_ph = IDLE; return; }

    {   // trace for the first test session: every state change with the dice as the game holds them
        uintptr_t sv = F<uintptr_t>(s.state, 0); int in = F<int>(dice, D_INPUT);
        if (sv != g_logState || in != g_logInput) {
            g_logState = sv; g_logInput = in;
            char fs0[64]; faces_str(s, fs0, sizeof fs0);
            uintptr_t a0 = F<uintptr_t>(s.pm, 0x168), a1 = F<uintptr_t>(s.pm, 0x170);
            KC_DLOG("state vtbl +0x%llX input %d player %s turn-state %d | table [%s] | 2nd vector %lld | turn %d total %d opp %d",
                    (unsigned long long)(sv - g_base), in, F<uintptr_t>(s.state, S_PLAYER) == s.pm ? "Henry" : "other", (int)s.turn, fs0,
                    (a1 >= a0 && a1 - a0 < 0x200) ? (long long)((a1 - a0) / 16) : -1LL, s.turnPts, s.total, s.oppTotal);
        }
    }
    if (!s.turn) {                                          // opponent's turn, dice rolling, scoring, badges...
        if (s.total != g_lastTotal) { logf("score: Henry %d, opponent %d (target %d)", s.total, s.oppTotal, s.target); g_lastTotal = s.total; }
        if ((g_ph == THINK || g_ph == HOLD || g_ph == CHECK) && now - g_since < 4000) return;   // e.g. a die being picked up
        if (g_ph != IDLE && g_ph != WAIT) KC_DLOG("turn left Henry's hands in phase %s", PH[g_ph]);
        g_ph = IDLE;
        return;
    }
    if (g_ph == WAIT) {                                     // our action has not taken effect yet
        if (s.state != g_waitState) { g_ph = IDLE; }
        else if (now - g_since > 5000) { logf("the game did not react to the action - stopping (press the key to try again)"); stop("no reaction"); }
        return;
    }
    if (g_ph == IDLE) { enter(LOOK, pause_ms(700, 1300)); return; }   // the dice have just landed: take a look
    if (now < g_at) return;

    char fs[64]; faces_str(s, fs, sizeof fs);
    switch (g_ph) {
    case LOOK: {
        if (s.table.empty()) { logf("no dice on the table in Henry's turn - stopping"); stop("no dice"); return; }
        if (g_job == 1) return;
        g_view = dice::view_of(table_of(s));
        if (g_view.free.empty()) {                          // every die set aside: the game is about to hand all six back
            if (now - g_since > 4000) { logf("no free dice on the table [%s] - stopping", fs); stop("no free dice"); }
            return;
        }
        dice::Context cx; cx.total = s.total; cx.opp = s.oppTotal; cx.target = s.target > 0 ? s.target : 4000; cx.risk = g_risk;
        logf("throw: [%s]  turn %d, total %d, opponent %d, target %d (%d dice thrown, %d set aside)", fs, s.turnPts, s.total,
             s.oppTotal, cx.target, (int)g_view.free.size(), (int)g_view.aside.size());
        g_cx = cx; g_turnAtLook = s.turnPts;
        g_job = 1; think(cx, g_view.free, g_view.aside, s.oppDice, s.turnPts);
        enter(THINK, 0);
        return;
    }
    case THINK: {
        if (g_job != 2) return;
        g_job = 0;
        { std::lock_guard<std::mutex> l(g_mx); g_plan = g_result; g_cx.oppThreat = g_threat; }
        if (g_plan.bust && !dice::joker_alone() && !g_jokerRefused) {       // Henry is asked to choose, so something should score
            bool j = false; for (auto& d : g_view.free) j |= d.face == dice::JOKER;
            if (j) { logf("only a devil's head is left to keep - trying it on its own"); dice::joker_alone() = true; enter(LOOK, 0); return; }
        }
        if (g_plan.bust) { logf("nothing scores - waiting for the game to call the bust"); g_waitState = s.state; enter(WAIT, 0); return; }
        g_wantIds = dice::wanted_ids(g_view, g_plan);
        char hs[64]; size_t k = 0; hs[0] = 0;
        for (int i : g_plan.hold) k += sprintf_s(hs + k, sizeof hs - k, "%s%s", k ? " " : "", g_view.free[i].face == dice::JOKER ? "J" : std::to_string(g_view.free[i].face + 1).c_str());
        logf("plan: set aside [%s] for %d, then %s  (pass %.0f / throw on %.0f)", hs, g_plan.score, g_plan.pass ? "PASS" : "THROW AGAIN", g_plan.passValue, g_plan.throwValue);
        g_holdTries = 0;
        enter(HOLD, pause_ms(300, 600));
        return;
    }
    case HOLD: {                                            // one die per step, like a hand reaching out
        dice::HoldStep st = dice::next_hold(table_of(s), g_wantIds);   // never touches dice set aside earlier
        if (st.index >= 0) {
            size_t i = (size_t)st.index;
            if (++g_holdTries > 3 * (int)g_view.free.size() + 6) { logf("dice do not respond to holding [%s] - stopping", fs); stop("hold failed"); return; }
            pHoldDie((void*)s.model, (uint32_t)s.table[i].id, st.hold);
            KC_DLOG("%s die %d (%s)", st.hold ? "hold" : "release", s.table[i].id, s.table[i].face == dice::JOKER ? "joker" : std::to_string(s.table[i].face + 1).c_str());
            enter(HOLD, pause_ms(380, 720));
            return;
        }
        enter(CHECK, pause_ms(150, 300));
        return;
    }
    case CHECK: {                                           // the game's own scoring of the held dice
        int sc = 0; bool ok = pEval((void*)(s.model + M_DELEGATE), true, &sc, nullptr, false);
        if (!ok || sc <= 0) {
            logf("the game does not accept [%s] as a scoring set (%d) - releasing them and stopping", fs, sc);
            for (size_t i = 0; i < s.table.size(); i++) if (s.held[i] == dice::HELD) pHoldDie((void*)s.model, (uint32_t)s.table[i].id, false);
            if (dice::joker_alone()) { dice::joker_alone() = false; g_jokerRefused = true; }
            stop("selection rejected"); return;
        }
        if (sc != g_plan.score) {                           // the game's count wins: decide pass / throw again with it
            bool pass = dice::pass_with(g_cx, g_view, g_plan, g_turnAtLook, sc);
            logf("note: the game scores this set %d (engine %d) - badge or rule difference; now %s", sc, g_plan.score, pass ? "PASS" : "THROW AGAIN");
            g_plan.score = sc; g_plan.pass = pass;
        }
        enter(ACT, pause_ms(500, 1000));
        return;
    }
    case ACT: {
        g_waitState = s.state; g_throws++;
        if (g_plan.pass) { logf("pass: banking %d + %d", s.turnPts, g_plan.score); g_turns++; pPass((void*)dice); }
        else { int left = (int)(g_view.free.size() - g_plan.hold.size()); logf("throw again with %d dice", left ? left : 6); pScore((void*)dice); }
        enter(WAIT, 0);
        return;
    }
    default: return;
    }
}

// ---------------- which six dice to bring (F6) ----------------
// English names of the game's die classes; others show their internal name.
static const struct { const char *id, *name; } DIE_NAMES[] = {
    {"die_Antiocha", "Saint Antiochus'"}, {"die_aranka", "Aranka's"}, {"die_basic", "Uncommon"}, {"die_Ci", "Ci"}, {"die_e", "Fer"},
    {"die_Gamblerova_bad", "Lousy gambler's"}, {"die_Gamblerova_good", "Cautious cheater's"}, {"die_Kolacova", "Pie"}, {"die_Kralova", "King's"},
    {"die_Lu", "Lu"}, {"die_Matematikova", "Mathematician's"}, {"die_sarlatan", "St. Stephen's"}, {"die_Tengri", "Tengri's"}, {"die_Vozkova", "Wagoner's"},
    {"dieAdversity", "Unlucky"}, {"dieBalanced", "Shrinking"}, {"dieBalatro", "Balatro's"}, {"dieBlue", "Painted"}, {"dieCursed", "Monk's"},
    {"dieDevil", "Devil's head"}, {"dieEven", "Even"}, {"dieFavourable", "Favourable"}, {"dieHolyTrinity", "Holy Trinity"},
    {"dieKingdomCome", "Heavenly Kingdom"}, {"dieLucky", "Lucky"}, {"dieLuckyQuest", "Lucky (quest)"}, {"dieNormal", "Ordinary"}, {"dieOdd", "Odd"},
    {"dieSkull", "Hugo's"}, {"dieStripping", "Strip"}, {"dieTeeth_a", "Molar"}, {"dieTeeth_b", "Premolar"}, {"dieTeeth_c", "Wisdom tooth"},
    {"dieUnbalanced", "Unbalanced"}, {"dieUnlucky", "Misfortune"}, {"malir_die_b", "Painter's B"}, {"malir_die_g", "Painter's G"}, {"malir_die_r", "Painter's R"},
    {"prepadeni_dieBarn", "Weighted"}, {"problemovejParchant_pearlDice", "Mother-of-pearl"}, {"zachranaPtacka_die_klobas", "Greasy"},
    {"zachranaPtacka_die_mud", "Grimy"}, {"zachranaPtacka_die_sad_sergeant", "Sad Greaser's"}, {"zachranaPtacka_die_trojak", "Trinity"},
    {"zikmunduvTabor_grozavGotchaDie", "Grozav's lucky"},
};
typedef void* (*GetClientActor_t)(void*);
typedef void* (*SsUpdate_t)(void*, void*, void*, void*);
typedef bool  (*SsExec_t)(void*, const char*, size_t, const char*, void*);
static GetClientActor_t pClientActor = nullptr; static uintptr_t g_fwGlobal = 0, vtCryAction = 0, vtActor = 0, vtDieItem = 0;
static SsUpdate_t g_ssUpdate = nullptr; static SsExec_t g_ssExec = nullptr;
static kc::Image g_im; static bool g_bestOk = false;
static std::atomic<bool> g_picking{false}, g_noticeReady{false};
static char g_notice[400];                                   // one line of game script, written before g_noticeReady

static void say(const std::string& text) {                   // on screen, by the script system on the game thread
    if (!g_ssExec || g_noticeReady) return;
    std::string t; for (char c : text) if (c >= ' ' && c < 127 && c != '"' && c != '\\' && c != '@') t += c;
    sprintf_s(g_notice, "Game.SendInfoText(\"%.300s\", false)", t.c_str());
    g_noticeReady = true;
}
static std::string die_name(uintptr_t cls) {
    const char* p = F<const char*>(cls, C_NAME); char b[48] = {0};
    if (!p || !kc::readable((uintptr_t)p, 1)) return "unknown die";
    for (int i = 0; i < 47 && kc::readable((uintptr_t)p + i, 1) && p[i]; i++) b[i] = (p[i] >= ' ' && p[i] < 127) ? p[i] : '?';
    for (auto& n : DIE_NAMES) if (!strcmp(n.id, b)) return n.name;
    return b;
}
// A std::vector<C_Item*> in the game, copied. false = does not look like one.
static bool read_items(uintptr_t vec, size_t most, std::vector<uintptr_t>& out) {
    out.clear(); if (!kc::readable(vec, 24)) return false;
    uintptr_t b = F<uintptr_t>(vec, 0), e = F<uintptr_t>(vec, 8), c = F<uintptr_t>(vec, 16);
    if (b > e || e > c || (e - b) % 8 || (e - b) / 8 > most || (e > b && !kc::readable(b, e - b))) return false;
    out.assign((uintptr_t*)b, (uintptr_t*)e); return true;
}
static uintptr_t die_class(uintptr_t it) {                   // the item's class if it is a die, else 0
    if (!it || !kc::readable(it, ITEM_SIZE)) return 0;
    uintptr_t cls = F<uintptr_t>(it, I_CLASS);
    return cls && kc::is_a(cls, vtDieItem) && kc::readable(cls, DIECLASS_SIZE) ? cls : 0;
}
struct Owned { std::vector<dice::Kind> kinds; std::vector<uintptr_t> cls; std::vector<uintptr_t> items; };   // cls[k] = class of kinds[k]; items = every die
// The dice in Henry's inventory, with the weights from their item class. false = not found or not as expected.
static bool owned_dice(Owned& o) {
    uintptr_t fw = *(uintptr_t*)g_fwGlobal; if (!fw || !kc::is_a(fw, vtCryAction)) return false;
    uintptr_t actor = (uintptr_t)pClientActor((void*)fw); if (!actor || !kc::is_a(actor, vtActor)) return false;
    uintptr_t soul = F<uintptr_t>(actor, A_SOUL); if (!soul || !kc::readable(soul + SOUL_INV, 8)) return false;
    uintptr_t is = soul + SOUL_INV, vt = F<uintptr_t>(is, 0); if (!g_im.in_image(vt) || !g_im.in_text(F<uintptr_t>(vt, 0))) return false;
    typedef void* (*GetInventory_t)(void*);
    uintptr_t inv = (uintptr_t)((GetInventory_t)F<uintptr_t>(vt, 0))((void*)is);
    std::vector<uintptr_t> all; if (!inv || !read_items(inv + INV_ITEMS, 100000, all)) return false;
    for (uintptr_t it : all) {
        uintptr_t cls = die_class(it); if (!cls) continue;
        int amount = F<int>(it, I_AMOUNT); if (amount <= 0 || amount > 1000) return false;
        if (amount != 1) KC_DLOG("note: an item of %d %s dice - the game counts it as one die", amount, die_name(cls).c_str());
        o.items.push_back(it);
        size_t k = std::find(o.cls.begin(), o.cls.end(), cls) - o.cls.begin();
        if (k < o.cls.size()) { o.kinds[k].count++; continue; }
        dice::Kind d; d.name = die_name(cls); d.count = 1; float sum = 0;
        for (int i = 0; i < 6; i++) { float w = F<float>(cls, C_WEIGHTS + 4 * i); if (!(w >= 0.f && w < 1000.f)) return false; d.die.w[i] = w; sum += w; }
        if (sum <= 0.f) for (float& w : d.die.w) w = 1.f;
        d.die.jokerFace0 = F<int>(cls, C_VALUES) == 6;       // 6 on the first side = devil's head, as in C_DieModel
        o.cls.push_back(cls); o.kinds.push_back(d);
    }
    return true;
}

// ---- the game's "choose your dice" window ----
typedef void* (*Modules_t)();
typedef void (*WinPick_t)(void* list, const void* items, bool pick, uint32_t amount, bool tell);   // what a click on a die calls
static Modules_t pModules = nullptr; static WinPick_t pWinPick = nullptr;
static uintptr_t vtWin = 0, vtList = 0, vtDiceAction = 0; static bool g_winOk = false;
// The window's item list while Henry is choosing his dice for a game, else 0. The list's listener must be the dice game's own action.
static uintptr_t dice_window() {
    if (!g_winOk) return 0;
    uintptr_t m = (uintptr_t)pModules(); if (!m || !kc::readable(m + UI_SELECTION, 8)) return 0;
    uintptr_t w = F<uintptr_t>(m, UI_SELECTION); if (!w || !kc::is_a(w, vtWin)) return 0;
    uintptr_t list = w + W_LIST; if (!kc::is_a(list, vtList) || F<uint8_t>(w, W_KIND) != W_KIND_DICE) return 0;
    uintptr_t l = F<uintptr_t>(list, L_LISTENER); if (!l || !kc::is_a(l - ACT_LISTENER, vtDiceAction)) return 0;
    return list;
}
static void win_pick(uintptr_t list, uintptr_t item, bool pick) {
    uintptr_t one[1] = {item}; uintptr_t vec[3] = {(uintptr_t)one, (uintptr_t)(one + 1), (uintptr_t)(one + 1)};   // std::vector<C_Item*> of one
    pWinPick((void*)list, vec, pick, F<uint32_t>(item, I_AMOUNT), true);
}
// Make the window's picked dice the wanted ones: want[k] dice of class cls[k]. Badges stay as they are. Checks first, then changes.
static bool pick_in_window(uintptr_t list, std::vector<uintptr_t> cls, std::vector<int> want) {
    Owned own; std::vector<uintptr_t> now, keep, drop, add;
    if (!owned_dice(own) || !read_items(list + L_CHOSEN, 64, now)) { logf("dice window: cannot be read right now - nothing picked"); return false; }
    auto take = [&](uintptr_t it) { uintptr_t c = die_class(it); size_t k = std::find(cls.begin(), cls.end(), c) - cls.begin();
                                    if (!c || k >= cls.size() || want[k] <= 0) return false; want[k]--; return true; };
    for (uintptr_t it : now) if (die_class(it)) (take(it) ? keep : drop).push_back(it);
    for (uintptr_t it : own.items) if (std::find(now.begin(), now.end(), it) == now.end() && take(it)) add.push_back(it);
    for (int n : want) if (n > 0) { logf("dice window: Henry no longer has all of these dice - nothing picked"); return false; }
    for (uintptr_t it : drop) win_pick(list, it, false);
    for (uintptr_t it : add) win_pick(list, it, true);
    keep.insert(keep.end(), add.begin(), add.end());
    std::vector<uintptr_t> after, got; bool ok = read_items(list + L_CHOSEN, 64, after);
    for (uintptr_t it : after) if (die_class(it)) got.push_back(it);
    std::sort(got.begin(), got.end()); std::sort(keep.begin(), keep.end()); ok = ok && got == keep;
    logf("dice window: put back %d, picked %d; now %d dice chosen%s", (int)drop.size(), (int)add.size(), (int)got.size(), ok ? "" : " - not the ones intended, please check them");
    return ok;
}

// ---- working out the best six ----
struct Best { std::vector<dice::Kind> kinds; std::vector<int> n; std::string text; };   // kinds[0] = the table's ordinary dice
static Best g_best; static std::vector<uintptr_t> g_bestCls;  // game thread, except while g_picking
static std::atomic<bool> g_bestDone{false};
static uintptr_t g_winSeen = 0; static uint64_t g_winDue = 0;  // PickAlways: the window it has noticed, and when to pick
static bool same_dice(const std::vector<dice::Kind>& a, const std::vector<dice::Kind>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) if (a[i].count != b[i].count || a[i].name != b[i].name || !dice::ExactTable::same(a[i].die, b[i].die)) return false;
    return true;
}
static void best_dice() {                                    // game thread: read the dice, then work on another thread
    if (g_picking || g_bestDone) return;
    Owned o; bool ok = false;
    try { ok = owned_dice(o); } catch (...) {}
    if (!ok) { logf("best dice: Henry's inventory cannot be read right now"); say("Dice: Henry's inventory cannot be read right now"); return; }
    std::vector<dice::Kind>& own = o.kinds;
    own.insert(own.begin(), dice::Kind{"ordinary", dice::Die(), 6});   // the table's own dice fill any gap
    g_bestCls = o.cls;
    if (!g_best.n.empty() && same_dice(own, g_best.kinds)) { g_bestDone = true; return; }   // nothing changed since the last time
    for (size_t i = 1; i < own.size(); i++) { const dice::Kind& k = own[i]; const float* w = k.die.w; float s = w[0] + w[1] + w[2] + w[3] + w[4] + w[5];
        logf("  has %d x %-20s %4.1f %4.1f %4.1f %4.1f %4.1f %4.1f %%%s", k.count, k.name.c_str(), 100 * w[0] / s, 100 * w[1] / s, 100 * w[2] / s, 100 * w[3] / s, 100 * w[4] / s, 100 * w[5] / s, k.die.jokerFace0 ? "  (devil's head for 1)" : ""); }
    g_picking = true;
    std::thread([own]() {
        uint64_t t0 = GetTickCount64();
        dice::Picker pk; dice::Pick p = pk.best(own);
        double plain = dice::set_value(std::vector<dice::Die>(6));
        std::string l; std::vector<std::pair<int, std::string>> v;
        for (size_t i = 0; i < own.size(); i++) if (p.n[i]) v.push_back({i ? -p.n[i] : 1, std::to_string(p.n[i]) + " " + own[i].name});
        std::stable_sort(v.begin(), v.end(), [](const std::pair<int, std::string>& a, const std::pair<int, std::string>& b) { return a.first < b.first; });
        for (auto& x : v) l += (l.empty() ? "" : ", ") + x.second;
        logf("best dice: %s - about %.0f points a turn (six ordinary dice: %.0f); %d sets compared in %llu ms", l.c_str(), p.value, plain, p.tried, (unsigned long long)(GetTickCount64() - t0));
        g_best = Best{own, p.n, l};
        g_bestDone = true; g_picking = false;
    }).detach();
}
static void best_tick() {                                    // game thread, from the script system and from the dice game
    if (g_bestKey.pressed()) best_dice();
    if (g_pickAlways) {
        uintptr_t list = dice_window(), l = list ? F<uintptr_t>(list, L_LISTENER) : 0;
        if (l != g_winSeen) { g_winSeen = l; g_winDue = l ? g_clock() + 500 : 0; }   // once per window, when it has settled
        if (g_winDue && g_clock() >= g_winDue) { g_winDue = 0; best_dice(); }
    }
    if (!g_bestDone) return;
    g_bestDone = false;
    uintptr_t list = g_pickIt ? dice_window() : 0;
    bool picked = list && pick_in_window(list, g_bestCls, std::vector<int>(g_best.n.begin() + 1, g_best.n.end()));   // ordinary dice: the game fills the empty places
    say((picked ? "Best dice picked: " : "Best dice: ") + g_best.text);
}
static void script_tick(void* ss) {
    best_tick();
    if (g_noticeReady) { g_ssExec(ss, g_notice, strlen(g_notice), "TheatricalAutoDice", nullptr); g_noticeReady = false; }
}
static void best_failed() { g_bestOk = false; logf("exception while looking at Henry's dice - best dice is off for this session"); }
static void* SsUpdateHook(void* self, void* a, void* b, void* c) {
    void* r = g_ssUpdate(self, a, b, c);
    if (g_bestOk) {
        __try { script_tick(self); }
        __except (EXCEPTION_EXECUTE_HANDLER) { best_failed(); }
    }
    return r;
}

static void UpdateHook(void* self, float dt) {
    pOrigUpdate(self, dt);
    if (g_bestOk) {                                          // in case the script system rests while the dice window is open
        __try { best_tick(); }
        __except (EXCEPTION_EXECUTE_HANDLER) { best_failed(); }
    }
    if (g_dead) return;
    __try { tick((uintptr_t)self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("exception in tick - AutoDice disabled for this session"); g_on = false; g_dead = true; }
}

// ---------------- startup ----------------
struct Found { uintptr_t vt, update, score, pass, holddie, eval, vtPT, vtDie, vtPlayer, vtModel; };
static bool resolve(kc::Resolver& R, Found& f) {
    f.vt = R.vtable("C_Dice", ".?AVC_Dice@playermodule@wh@@", 0);
    f.update = R.slot("C_Dice::Update", f.vt, 14, SIG_UPDATE);
    R.slot("C_Dice input gate", f.vt, 47, SIG_GATE);
    f.score = R.find("dice_score handler", SIG_SCORE);
    f.pass = R.find("dice_pass handler", SIG_PASS);
    f.holddie = R.find("HoldDie", SIG_HOLDDIE);
    uintptr_t key = R.find("dice_hold handler", SIG_HOLD_KEY);
    if (key && f.holddie && R.branch("dice_hold -> HoldDie", key + 0x56) != f.holddie) R.fail("dice_hold handler", "does not call HoldDie");
    f.vtModel = R.vtable("C_DiceGameModel", ".?AVC_DiceGameModel@playermodule@wh@@", 0);
    uintptr_t vtDel = R.vtable("C_DiceGameModel delegate", ".?AVC_DiceGameModel@playermodule@wh@@", 0x18);
    f.eval = R.slot("score held dice", vtDel, 10, SIG_EVAL);
    f.vtPT = R.vtable("C_PlayerTurnDiceGameState", ".?AVC_PlayerTurnDiceGameState@playermodule@wh@@", 0);
    f.vtDie = R.vtable("C_DieModel", ".?AVC_DieModel@playermodule@wh@@", 0);
    f.vtPlayer = R.vtable("C_DiceGamePlayerModel", ".?AVC_DiceGamePlayerModel@playermodule@wh@@", 0);
    // layout checks: these functions use the offsets the mod reads
    R.find("layout: C_Dice model", SIG_GETMODEL);
    R.find("layout: current player", SIG_CURPM);
    R.find("layout: dice on the table", SIG_COLLECT);
    R.find("layout: points this turn", SIG_TURNPTS);
    R.find("layout: banked total", SIG_TOTAL);
    R.find("layout: players", SIG_PLAYERS);
    R.find("layout: target score", SIG_TARGET);
    R.find("layout: die weights", SIG_WEIGHTS);
    return R.ok();
}
struct FoundBest { uintptr_t fwGlobal, clientActor, vtCA, vtActor, vtDieItem, vtSS, ssUpdate, ssExec; };
static bool resolve_best(kc::Resolver& R, FoundBest& f) {
    uintptr_t ref = R.find("game framework", SIG_FRAMEWORK_REF); f.fwGlobal = ref ? R.riprel("game framework", ref + 3) : 0;
    f.vtCA = R.vtable("CCryAction", ".?AVCCryAction@@", 0);
    f.clientActor = R.slot("CCryAction::GetClientActor", f.vtCA, 64, SIG_GETCLIENTACTOR);
    f.vtActor = R.vtable("C_Player", ".?AVC_Player@entitymodule@wh@@", 0);
    f.vtDieItem = R.vtable("S_DieItemClass", ".?AUS_DieItemClass@entitymodule@wh@@", 0);
    f.vtSS = R.vtable("CScriptSystem", ".?AVCScriptSystem@@", 0);
    uintptr_t cur = f.vtSS ? ((uintptr_t*)f.vtSS)[1] : 0;
    if (cur && !R.im.in_image(cur)) { if (R.find("CScriptSystem::Update", SIG_SS_UPDATE)) f.ssUpdate = cur; }   // another mod hooked it first: chain
    else f.ssUpdate = R.slot("CScriptSystem::Update", f.vtSS, 1, SIG_SS_UPDATE);
    f.ssExec = R.slot("CScriptSystem::ExecuteBuffer", f.vtSS, 6, SIG_SS_EXEC);
    R.find("layout: die item class", SIG_DIECLASS);
    return R.ok();
}
struct FoundWin { uintptr_t pick, modules, vtWin, vtList, vtAction; };
static bool resolve_win(kc::Resolver& R, FoundWin& f) {
    f.pick = R.find("dice window: pick", SIG_WIN_PICK);
    uintptr_t ui = R.find("dice window: where it is", SIG_WIN_GETUI); f.modules = ui ? R.branch("dice window: modules", ui) : 0;
    f.vtWin = R.vtable("C_UIItemSelection", ".?AVC_UIItemSelection@guimodule@wh@@", 0x58);
    R.slot("dice window: open", f.vtWin, 1, SIG_WIN_OPEN);
    f.vtList = R.vtable("C_UIItemSelectionInventory", ".?AVC_UIItemSelectionInventory@guimodule@wh@@", 0);
    f.vtAction = R.vtable("C_OpenInventoryDiceAction", ".?AVC_OpenInventoryDiceAction@playermodule@wh@@", 0);
    R.find("dice window: six dice at most", SIG_WIN_SIX);
    R.find("layout: dice window list", SIG_WIN_LIST);
    R.find("layout: dice window listener", SIG_WIN_LISTOPEN);
    R.find("layout: dice action listener", SIG_WIN_LISTENER);
    R.find("layout: picked items", SIG_WIN_CHOSEN);
    return R.ok();
}
// Hook vtbl[1], chaining to whatever is there: the other Theatrical mods hook the same slot from their own threads.
static bool hook_script_update(uintptr_t vt, uintptr_t expect) {
    void** slot = &((void**)vt)[1];
    DWORD old; if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) return false;
    void* cur = (void*)expect; bool ok = false;
    for (int i = 0; i < 8 && !ok; i++) {
        g_ssUpdate = (SsUpdate_t)cur;
        void* was = InterlockedCompareExchangePointer(slot, (void*)&SsUpdateHook, cur);
        if (was == cur) ok = true; else cur = was;
    }
    VirtualProtect(slot, 8, old, &old);
    return ok;
}
static void install_best(const kc::Image& im) {
    kc::Resolver R; R.im = im; FoundBest f{};
    if (!resolve_best(R, f)) { logf("best dice is not available in this game version; playing is not affected"); return; }
    g_im = im; g_fwGlobal = f.fwGlobal; vtCryAction = f.vtCA; vtActor = f.vtActor; vtDieItem = f.vtDieItem;
    pClientActor = (GetClientActor_t)f.clientActor; g_ssExec = (SsExec_t)f.ssExec;
    kc::Resolver W; W.im = im; FoundWin w{};
    if (resolve_win(W, w)) { pWinPick = (WinPick_t)w.pick; pModules = (Modules_t)w.modules; vtWin = w.vtWin; vtList = w.vtList; vtDiceAction = w.vtAction; g_winOk = true; }
    else logf("picking dice in the game's window is not available in this game version; F6 still names them");
    if (!hook_script_update(f.vtSS, f.ssUpdate)) { logf("best dice is off: could not hook the script system"); return; }
    g_bestOk = true;
}
#ifdef KC_DEVTOOLS
extern "C" __declspec(dllexport) int KC_SelfTest(HMODULE game, uintptr_t* out) {   // offline check (tools/selftest)
    kc::Resolver R; R.im.load(game); Found f{}; bool ok = resolve(R, f);
    uintptr_t* p = (uintptr_t*)&f; for (size_t i = 0; i < sizeof f / 8; i++) out[i] = p[i];
    if (!ok) return -R.fails;
    kc::Resolver R2; R2.im = R.im; FoundBest b{}; if (!resolve_best(R2, b)) return -R2.fails;
    uintptr_t* q = (uintptr_t*)&b; for (size_t i = 0; i < sizeof b / 8; i++) out[sizeof f / 8 + i] = q[i];
    kc::Resolver R3; R3.im = R.im; FoundWin w{}; if (!resolve_win(R3, w)) return -R3.fails;
    uintptr_t* r = (uintptr_t*)&w; for (size_t i = 0; i < sizeof w / 8; i++) out[(sizeof f + sizeof b) / 8 + i] = r[i];
    return (int)((sizeof f + sizeof b + sizeof w) / 8);
}
#endif

static HMODULE g_self = nullptr;
static DWORD WINAPI Init(LPVOID) {
    kc::init(g_self, "kcd2_autodice");
    g_key.vk = kc::ini_key("Play", VK_F3); g_bestKey.vk = kc::ini_key("Best", VK_F6);
    g_speed = std::min(4.0, std::max(0.25, kc::ini_int("Options", "SpeedPercent", 100) / 100.0));
    g_risk = std::min(2.0, std::max(0.5, kc::ini_int("Options", "RiskPercent", 100) / 100.0));
    g_pickIt = kc::ini_int("Options", "PickBest", 1) != 0; g_pickAlways = g_pickIt && kc::ini_int("Options", "PickAlways", 0) != 0;
    HMODULE h = kc::wait_game(); if (!h) { logf("abort: WHGame.dll not loaded"); return 0; }
    kc::Resolver R; R.im.load(h); g_base = R.im.base;
    logf("start v1.2.0 (game ts 0x%08X)", R.im.timestamp);
    Found f{};
    if (!resolve(R, f)) { logf("disabled: this game version is not supported yet - nothing was changed"); return 0; }
    pScore = (Action_t)f.score; pPass = (Action_t)f.pass; pHoldDie = (HoldDie_t)f.holddie; pEval = (Eval_t)f.eval;
    vtPlayerTurn = f.vtPT; vtDie = f.vtDie; vtPlayer = f.vtPlayer; vtModel = f.vtModel;
    dice::warm_up();                                        // build the outcome tables now, not at the table
    pOrigUpdate = (Update_t)f.update;
    kc::write_ptr(&((void**)f.vt)[14], (void*)&UpdateHook);
    install_best(R.im);
    char kn[16], kb[16]; logf("ready (%s at the dice table; %s = best dice%s; speed %.0f%%, risk %.0f%%)", kc::key_name(g_key.vk, kn, sizeof kn),
         kc::key_name(g_bestKey.vk, kb, sizeof kb), !g_bestOk ? " - off" : !g_winOk || !g_pickIt ? ", names them only" : g_pickAlways ? ", picked whenever the dice window opens" : ", picked if the dice window is open", g_speed * 100, g_risk * 100);
    return 0;
}
KC_PLUGIN("Theatrical AutoDice", KC_AUTHOR, 12)
BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID) { if (r == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); g_self = h; KC_START(Init); } return TRUE; }
