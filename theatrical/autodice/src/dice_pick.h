// dice_pick.h -- which six dice to bring to the table (Theatrical AutoDice; no game access here).
// Copyright (C) 2026 Flubbermunchkin -- GNU GPL v3 (see LICENSE.txt).
//
// A set is worth the points it banks per turn when played as well as possible (ExactTable), not counting
// what goes beyond CAP: a game ends at a target, so 8000 points in one turn are no better than enough.
// Offline this ranks sets like "turns needed to win" does (rank correlation 0.998).
// Dice work as a team (three of a kind, straights), so the six best single dice are often not the best six.
// Trying every set is not needed either: start from a few sensible sets, swap the one die that helps most,
// and stop when no swap helps.  A few dozen sets instead of up to millions; tools/dicesim checks the result
// against trying them all.
#pragma once
#include "dice_engine.h"
#include <numeric>
#include <string>

namespace dice {

constexpr int CAP = 2000;                       // most games go to 1500-2000 points

struct Kind { std::string name; Die die; int count = 0; };      // a kind of die and how many Henry has
struct Pick {
    std::vector<int> n;                         // how many of each kind
    double value = 0;                           // points per turn
    int tried = 0;                              // sets worked out
};

inline double set_value(const std::vector<Die>& six) {
    std::vector<double> bank(CAP / 50 + 1); for (size_t t = 0; t < bank.size(); t++) bank[t] = t * 50.0;
    ExactTable e; e.build(six, bank); return e.start();
}

class Picker {
    std::vector<Kind> g; std::vector<std::vector<int>> members;  // kinds with equal weights count as one
    std::map<std::vector<int>, double> memo;
public:
    double value(const std::vector<int>& n) {
        auto it = memo.find(n); if (it != memo.end()) return it->second;
        std::vector<Die> six; for (size_t i = 0; i < n.size(); i++) six.insert(six.end(), n[i], g[i].die);
        return memo[n] = set_value(six);
    }
    // The best swap of one die, again and again, until none helps.
    std::vector<int> climb(std::vector<int> s) {
        for (;;) {
            std::vector<int> best = s; double bv = value(s);
            for (size_t a = 0; a < g.size(); a++) if (s[a]) for (size_t b = 0; b < g.size(); b++) {
                if (a == b || s[b] >= g[b].count) continue;
                std::vector<int> t = s; t[a]--; t[b]++; double v = value(t);
                if (v > bv + 1e-6) { bv = v; best = t; }
            }
            if (best == s) return s;
            s = best;
        }
    }
    // Fill up to six dice in the given order of preference.
    std::vector<int> fill(std::vector<int> s, const std::vector<int>& order) const {
        int left = 6 - std::accumulate(s.begin(), s.end(), 0);
        for (int i : order) { int c = std::min(left, g[i].count - s[i]); s[i] += c; left -= c; }
        return s;
    }
    Pick best(const std::vector<Kind>& kinds) {
        g.clear(); members.clear(); memo.clear();
        for (int i = 0; i < (int)kinds.size(); i++) {
            if (kinds[i].count <= 0) continue;
            size_t j = 0; while (j < g.size() && !ExactTable::same(g[j].die, kinds[i].die)) j++;
            if (j == g.size()) { g.push_back(kinds[i]); members.push_back({i}); } else { g[j].count += kinds[i].count; members[j].push_back(i); }
        }
        Pick p; p.n.assign(kinds.size(), 0);
        int total = 0; for (auto& k : g) total += k.count;
        if (total < 6) return p;
        // How good is each kind by itself (six of it)?
        std::vector<double> solo(g.size()); for (size_t i = 0; i < g.size(); i++) solo[i] = set_value(std::vector<Die>(6, g[i].die));
        std::vector<int> order(g.size()); std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) { return solo[a] > solo[b]; });
        // Starts: the strongest dice; and as many as possible of each kind Henry has several of, plus the strongest.
        std::vector<std::vector<int>> starts = {fill(std::vector<int>(g.size(), 0), order)};
        for (size_t i = 0; i < g.size(); i++) if (g[i].count >= 3) { std::vector<int> s(g.size(), 0); s[i] = std::min(6, g[i].count); starts.push_back(fill(s, order)); }
        std::sort(starts.begin() + 1, starts.end(), [&](const std::vector<int>& a, const std::vector<int>& b) { return value(a) > value(b); });
        if (starts.size() > 6) starts.resize(6);
        std::vector<int> bestS; double bv = -1;
        for (auto& s : starts) { s = climb(s); if (value(s) > bv) { bv = value(s); bestS = s; } }
        for (size_t i = 0; i < g.size(); i++) { int left = bestS[i]; for (int m : members[i]) { int c = std::min(left, kinds[m].count); p.n[m] += c; left -= c; } }
        p.value = bv; p.tried = (int)(memo.size() + g.size());
        return p;
    }
};

}  // namespace dice
