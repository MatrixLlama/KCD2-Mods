// dice_engine.h -- scoring and decision engine of Theatrical AutoDice (KCD2 dice / Farkle).
// Copyright (C) 2026 Flubbermunchkin -- GNU GPL v3 (see LICENSE.txt).
//
// Pure C++17, no Windows or game dependencies: the plugin (autodice.cpp) feeds it the dice it reads
// from the game, and the offline simulator (tools/dicesim.cpp) feeds it simulated games.
//
// Rules (the game's own combination table, build 15693: C_DiceGameModel score setup 0x2E8DC9C):
//   single 1 = 100, single 5 = 50
//   1-2-3-4-5 = 500, 2-3-4-5-6 = 750, 1-2-3-4-5-6 = 1500
//   three of a kind: 1s = 1000, otherwise face x 100; every die beyond three doubles it
//   a joker face (devil's head die: side value 6 replaces the 1) completes a combination as any face, but
//   scores nothing on its own (joker_alone() turns that off if a game ever shows otherwise)
// Every die that is set aside must be part of a scoring combination. A throw with no scoring die busts
// the turn. Setting all six dice aside ("hot dice") gives the player all six to throw again.
// Faces are 0-based like the game (0 = one pip ... 5 = six pips); JOKER = 6.
//
// Decisions: for the dice on the table the engine picks which to set aside and whether to throw again
// or pass (bank). It maximises the expected value of the turn with a dynamic programme over
// (which dice are left to throw, turn score): an exact solution with the real side weights of every die
// (ExactTable), so it knows that after hot dice all six come back, good and bad ones. Banking is worth
// min(turn, points still needed to win) and, when the opponent is close to winning, worth less (they may
// win on their next turn) - so it presses on when it has to.
#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <array>
#include <map>
#include <algorithm>

namespace dice {

constexpr int FACES = 6, JOKER = 6, CATS = 7;   // categories: 6 faces + joker
constexpr int NEG = -1000000;

// ---------------- scoring ----------------
inline bool& joker_alone() { static bool b = false; return b; }   // does a lone joker score 100 like a 1?
inline int kind_base(int f) { return f == 0 ? 1000 : (f + 1) * 100; }

// Best score that uses ALL the given dice (counts per face + jokers), or NEG if some die cannot score.
struct Scorer {
    bool alone = false;
    std::map<uint32_t, int> memo;
    static uint32_t key(const int c[6], int j) {
        uint32_t k = 0; for (int f = 0; f < 6; f++) k = k * 8 + (uint32_t)c[f]; return k * 8 + (uint32_t)j;
    }
    int best(int c[6], int j) {
        int n = j; for (int f = 0; f < 6; f++) n += c[f];
        if (!n) return 0;
        uint32_t k = key(c, j);
        auto it = memo.find(k); if (it != memo.end()) return it->second;
        int r = NEG;
        // straights: 1-6, 1-5, 2-6 (jokers fill gaps)
        static const int lo[3] = {0, 0, 1}, hi[3] = {5, 4, 5}, val[3] = {1500, 500, 750};
        for (int s = 0; s < 3; s++) {
            int need = 0; for (int f = lo[s]; f <= hi[s]; f++) if (!c[f]) need++;
            if (need > j) continue;
            int used[6] = {0}; for (int f = lo[s]; f <= hi[s]; f++) if (c[f]) { used[f] = 1; c[f]--; }
            int v = best(c, j - need);
            for (int f = 0; f < 6; f++) c[f] += used[f];
            if (v > NEG) r = std::max(r, v + val[s]);
        }
        // n of a kind (3..6 dice), real dice of the face plus jokers; at least one real die
        for (int f = 0; f < 6; f++) {
            if (!c[f]) continue;
            for (int real = 1; real <= c[f]; real++)
                for (int jk = 0; jk <= j; jk++) {
                    int m = real + jk; if (m < 3 || m > 6) continue;
                    c[f] -= real;
                    int v = best(c, j - jk);
                    c[f] += real;
                    if (v > NEG) r = std::max(r, v + (kind_base(f) << (m - 3)));
                }
        }
        // singles: 1 = 100, 5 = 50
        if (c[0]) { c[0]--; int v = best(c, j); c[0]++; if (v > NEG) r = std::max(r, v + 100); }
        if (c[4]) { c[4]--; int v = best(c, j); c[4]++; if (v > NEG) r = std::max(r, v + 50); }
        if (j && alone) { int v = best(c, j - 1); if (v > NEG) r = std::max(r, v + 100); }
        memo[k] = r;
        return r;
    }
    int score(const int c[6], int j) { int t[6]; memcpy(t, c, sizeof t); return best(t, j); }
};
inline Scorer& scorer() { static Scorer s[2]; Scorer& r = s[joker_alone()]; r.alone = joker_alone(); return r; }

// ---------------- dice ----------------
struct Die {
    int id = 0;            // the game's die id (C_DieModel +0x28)
    int face = 0;          // 0..5 as shown, JOKER for a devil's head
    float w[6] = {1, 1, 1, 1, 1, 1};   // side weights
    bool jokerFace0 = false;           // side 0 is a joker (devil's head die)
    double p(int cat) const {          // probability of landing in category cat
        double s = 0; for (int i = 0; i < 6; i++) s += w[i] > 0 ? w[i] : 0;
        if (s <= 0) return cat < 6 ? 1.0 / 6 : 0;
        if (cat == JOKER) return jokerFace0 ? std::max(0.f, w[0]) / s : 0;
        if (cat == 0 && jokerFace0) return 0;
        return std::max(0.f, w[cat]) / s;
    }
};
using Dist = std::array<double, CATS>;
inline Dist avg_dist(const std::vector<const Die*>& ds) {
    Dist d{}; if (ds.empty()) { for (int i = 0; i < 6; i++) d[i] = 1.0 / 6; return d; }
    for (auto* x : ds) for (int c = 0; c < CATS; c++) d[c] += x->p(c);
    for (auto& v : d) v /= ds.size();
    return d;
}

// ---------------- outcome tables (independent of the dice weights) ----------------
// For k dice: every multiset of categories, its multinomial coefficient, and every scoring keep
// (sub-multiset whose dice all score) with its score and size.
struct Keep { int score, n; };
struct Outcome { std::array<int, CATS> cnt; double coef; std::vector<Keep> keeps; };
struct Tables {
    std::vector<Outcome> out[7];
    Tables() {
        double fact[7] = {1, 1, 2, 6, 24, 120, 720};
        for (int k = 1; k <= 6; k++) {
            std::array<int, CATS> c{};
            gen(k, 0, c, k, fact);
        }
    }
    void gen(int left, int cat, std::array<int, CATS>& c, int k, const double* fact) {
        if (cat == CATS - 1) {
            c[cat] = left;
            Outcome o; o.cnt = c; o.coef = fact[k];
            for (int i = 0; i < CATS; i++) o.coef /= fact[c[i]];
            // keeps: all sub-multisets
            std::array<int, CATS> s{};
            sub(o, s, 0);
            // dominated keeps of equal size: keep only the best score per size
            std::vector<Keep> best(7, Keep{NEG, 0});
            for (auto& kp : o.keeps) if (kp.score > best[kp.n].score) best[kp.n] = kp;
            o.keeps.clear(); for (int n = 1; n <= 6; n++) if (best[n].score > 0) o.keeps.push_back(best[n]);
            out[k].push_back(o);
            return;
        }
        for (int v = 0; v <= left; v++) { c[cat] = v; gen(left - v, cat + 1, c, k, fact); }
        c[cat] = 0;
    }
    void sub(Outcome& o, std::array<int, CATS>& s, int cat) {
        if (cat == CATS) {
            int n = 0; for (int i = 0; i < CATS; i++) n += s[i];
            if (!n) return;
            int sc = scorer().score(s.data(), s[JOKER]);
            if (sc > 0) o.keeps.push_back({sc, n});
            return;
        }
        for (int v = 0; v <= o.cnt[cat]; v++) { s[cat] = v; sub(o, s, cat + 1); }
        s[cat] = 0;
    }
};
inline const Tables& tables() {
    if (joker_alone()) { static Tables t1; return t1; }
    static Tables t0; return t0;
}

// Every scoring keep of k ordered dice (base-7 index of their categories): which dice (bit mask) and points / 50.
struct KeepTable {
    struct K { uint8_t mask; uint8_t pts; };                // most: 6 ones = 8000 = 160
    std::vector<uint32_t> at[7]; std::vector<K> k;
    KeepTable() {
        int N = 1;
        for (int n = 1; n <= 6; n++) {
            N *= 7; at[n].resize(N + 1);
            for (int x = 0; x < N; x++) {
                at[n][x] = (uint32_t)k.size();
                int f[6], y = x; for (int i = 0; i < n; i++) { f[i] = y % 7; y /= 7; }
                for (int m = 1; m < (1 << n); m++) {
                    int c[6] = {0}, j = 0; for (int i = 0; i < n; i++) if (m >> i & 1) { if (f[i] == JOKER) j++; else c[f[i]]++; }
                    int sc = scorer().score(c, j); if (sc > 0) k.push_back({(uint8_t)m, (uint8_t)(sc / 50)});
                }
            }
            at[n][N] = (uint32_t)k.size();
        }
    }
};
inline const KeepTable& keep_table() {
    if (joker_alone()) { static KeepTable t1; return t1; }
    static KeepTable t0; return t0;
}
inline void warm_up() { (void)tables(); (void)keep_table(); }   // build the shared tables once, before any worker thread runs

// ---------------- game context and value of a turn ----------------
struct Context {
    int total = 0, opp = 0, target = 4000;   // banked scores and the score to reach
    double risk = 1.0;                         // >1 bolder, <1 more careful ([Options] Risk)
    double oppThreat = 0;                      // chance the opponent wins on their next turn
    int need() const { return std::max(50, target - total); }
};
// What banking `t` points is worth.
inline double bank_value(const Context& cx, int t) {
    if (t >= cx.need()) return cx.need() * 1.25;          // winning beats any partial bank
    double v = t * (1.0 - cx.oppThreat);
    return v / cx.risk;
}

// Exact value of a turn with the given dice (up to six, each with its own weights).
// V[S][t]: expected value of throwing the set of dice S with turn score 50 t, playing on optimally afterwards.
// Dice with equal weights are interchangeable, so only one of each group of equivalent sets is worked out.
struct ExactTable {
    int k = 0, n = 0;                       // dice; turn scores 0..n (n = enough, the turn ends there)
    std::vector<int> order;                 // sorted position -> index in the vector given to build()
    std::vector<int> pos;                   // index given to build() -> sorted position
    std::vector<double> V[64], bank;
    int canon[64] = {0};
    static bool same(const Die& a, const Die& b) {
        for (int c = 0; c < CATS; c++) if (fabs(a.p(c) - b.p(c)) > 1e-6) return false;
        return true;
    }
    // bank_[t] = what passing with 50 t points is worth; a bust is worth 0.
    void build(const std::vector<Die>& dice, const std::vector<double>& bank_) {
        k = (int)dice.size(); n = (int)bank_.size() - 1; bank = bank_;
        std::vector<int> type(k, -1); int types = 0;
        for (int i = 0; i < k; i++) if (type[i] < 0) { type[i] = types; for (int j = i + 1; j < k; j++) if (type[j] < 0 && same(dice[i], dice[j])) type[j] = types; types++; }
        order.clear(); pos.assign(k, 0);
        for (int t = 0; t < types; t++) for (int i = 0; i < k; i++) if (type[i] == t) { pos[i] = (int)order.size(); order.push_back(i); }
        std::vector<int> ty(k); std::vector<std::array<double, CATS>> pr(k);
        for (int i = 0; i < k; i++) { ty[i] = type[order[i]]; for (int c = 0; c < CATS; c++) pr[i][c] = dice[order[i]].p(c); }
        int full = (1 << k) - 1;
        for (int S = 0; S <= full; S++) {                        // first members of each group stand for all of them
            int cnt[6] = {0}; for (int i = 0; i < k; i++) if (S >> i & 1) cnt[ty[i]]++;
            int r = 0; for (int i = 0; i < k; i++) if (cnt[ty[i]] > 0) { cnt[ty[i]]--; r |= 1 << i; }
            canon[S] = r;
        }
        struct Out { double p; uint32_t a, b; }; struct Next { uint8_t set, pts; };
        std::vector<Out> outs[64]; std::vector<Next> nx;
        const KeepTable& kt = keep_table();
        std::vector<int> sets;
        for (int S = 1; S <= full; S++) {
            if (canon[S] != S) continue;
            sets.push_back(S); V[S].assign(n + 1, 0.0);
            int id[6], m = 0; for (int i = 0; i < k; i++) if (S >> i & 1) id[m++] = i;
            int f[6] = {0};
            for (;;) {
                // faces of identical dice in rising order only, weighted by the number of arrangements
                double p = 1; bool ok = true; int run = 1, sameFace = 1;
                for (int i = 0; i < m && ok; i++) {
                    p *= pr[id[i]][f[i]]; if (p <= 0) { ok = false; break; }
                    if (i && ty[id[i]] == ty[id[i - 1]]) {
                        if (f[i] < f[i - 1]) { ok = false; break; }
                        run++; sameFace = f[i] == f[i - 1] ? sameFace + 1 : 1; p *= (double)run / sameFace;
                    } else run = sameFace = 1;
                }
                if (ok) {
                    int x = 0; for (int i = m; i-- > 0;) x = x * 7 + f[i];
                    Out o; o.p = p; o.a = (uint32_t)nx.size();
                    for (uint32_t q = kt.at[m][x]; q < kt.at[m][x + 1]; q++) {
                        int left = S; for (int i = 0; i < m; i++) if (kt.k[q].mask >> i & 1) left &= ~(1 << id[i]);
                        uint8_t set = (uint8_t)canon[left ? left : full], pts = kt.k[q].pts; bool found = false;
                        for (size_t z = o.a; z < nx.size(); z++) if (nx[z].set == set) { nx[z].pts = std::max(nx[z].pts, pts); found = true; break; }
                        if (!found) nx.push_back({set, pts});
                    }
                    o.b = (uint32_t)nx.size(); if (o.b > o.a) outs[S].push_back(o);
                }
                int i = 0; while (i < m && ++f[i] == CATS) f[i++] = 0;
                if (i == m) break;
            }
        }
        for (int S : sets) V[S][n] = bank[n];
        for (int t = n - 1; t >= 0; t--) for (int S : sets) {      // every keep adds points, so higher scores come first
            double ev = 0;
            for (auto& o : outs[S]) {
                double best = 0;
                for (uint32_t q = o.a; q < o.b; q++) {
                    int t2 = std::min(n, t + nx[q].pts);
                    double v = std::max(bank[t2], V[nx[q].set][t2]); if (v > best) best = v;
                }
                ev += o.p * best;
            }
            V[S][t] = ev;
        }
    }
    // Value of throwing the dice `idx` (indices given to build(); empty = all of them) with `points` collected.
    double throw_value(const std::vector<int>& idx, int points) const {
        int S = 0; for (int i : idx) S |= 1 << pos[i];
        if (!S) S = (1 << k) - 1;
        return V[canon[S]][std::min(n, points / 50)];
    }
    double start() const { return V[canon[(1 << k) - 1]][0]; }
};
// Tables are reused while the context and the dice stay the same (a whole turn).
inline const ExactTable& exact_table(const Context& cx, const std::vector<Die>& dice) {
    static std::map<std::vector<long long>, ExactTable> cache;
    std::vector<long long> key = {cx.need(), llround(cx.oppThreat * 1e4), llround(cx.risk * 1e4), (long long)joker_alone()};
    for (auto& d : dice) for (int c = 0; c < CATS; c++) key.push_back(llround(d.p(c) * 1e6));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    if (cache.size() > 32) cache.clear();
    std::vector<double> bank((cx.need() + 49) / 50 + 1);
    for (size_t t = 0; t < bank.size(); t++) bank[t] = bank_value(cx, (int)t * 50);
    ExactTable& e = cache[key]; e.build(dice, bank);
    return e;
}

// Chance a player wins this turn from 0 needing `need` points with six standard-ish dice (dist d),
// playing only to reach it. Used for the opponent threat.
inline double win_this_turn(int need, const Dist& d) {
    need = std::max(50, ((need + 49) / 50) * 50);
    static std::map<std::vector<long long>, double> memo;
    std::vector<long long> key = {need}; for (double v : d) key.push_back(llround(v * 1e6));
    auto it = memo.find(key); if (it != memo.end()) return it->second;
    if (memo.size() > 4096) memo.clear();
    int n = need / 50 + 1;
    std::vector<double> W[7]; for (auto& w : W) w.assign(n, 0);
    for (int ti = n - 1; ti >= 0; ti--) {
        int t = ti * 50;
        for (int k = 1; k <= 6; k++) {
            double ev = 0;
            for (auto& o : tables().out[k]) {
                double p = o.coef; for (int c = 0; c < CATS; c++) for (int r = 0; r < o.cnt[c]; r++) p *= d[c];
                if (p <= 0) continue;
                double best = 0;
                for (auto& kp : o.keeps) {
                    int t2 = t + kp.score, k2 = k - kp.n; if (!k2) k2 = 6;
                    double v = t2 >= need ? 1.0 : W[k2][t2 / 50];
                    if (v > best) best = v;
                }
                ev += p * best;
            }
            W[k][ti] = ev;
        }
    }
    return memo[key] = W[6][0];
}

// ---------------- the decision for one throw ----------------
struct Decision {
    std::vector<int> hold;     // indices into the `table` vector: dice to set aside
    int score = 0;             // what they score (engine's count)
    bool pass = false;         // bank after setting them aside (else throw the rest)
    double value = 0, passValue = 0, throwValue = 0;
    bool bust = false;         // nothing scores
};

// table: the dice just thrown (on the table). aside: dice already set aside this turn (only their
// weights matter for hot dice). turn: points already collected this turn.
inline Decision decide(const Context& cx, const std::vector<Die>& table, const std::vector<Die>& aside, int turn) {
    Decision best; best.bust = true; best.value = -1;
    int n = (int)table.size(); if (!n) return best;
    std::vector<Die> all = table; all.insert(all.end(), aside.begin(), aside.end());
    if (all.size() > 6) return best;
    const ExactTable& ex = exact_table(cx, all);
    for (int m = 1; m < (1 << n); m++) {
        int c[6] = {0}, j = 0, k = 0;
        for (int i = 0; i < n; i++) if (m >> i & 1) { k++; if (table[i].face == JOKER) j++; else c[table[i].face]++; }
        int sc = scorer().score(c, j);
        if (sc <= 0) continue;
        int t2 = turn + sc;
        double vPass = bank_value(cx, t2), vThrow = -1;
        if (t2 < cx.need()) {
            std::vector<int> r; for (int i = 0; i < n; i++) if (!(m >> i & 1)) r.push_back(i);
            vThrow = ex.throw_value(r, t2);
        }
        double v = std::max(vPass, vThrow);
        // prefer the higher value; on (near) ties keep fewer dice aside, then more points
        bool better = best.bust || v > best.value + 1e-9 ||
            (fabs(v - best.value) <= 1e-9 && (k < (int)best.hold.size() || (k == (int)best.hold.size() && sc > best.score)));
        if (better) {
            best.bust = false; best.value = v; best.score = sc; best.pass = vPass >= vThrow;
            best.passValue = vPass; best.throwValue = vThrow;
            best.hold.clear(); for (int i = 0; i < n; i++) if (m >> i & 1) best.hold.push_back(i);
        }
    }
    return best;
}

}  // namespace dice

