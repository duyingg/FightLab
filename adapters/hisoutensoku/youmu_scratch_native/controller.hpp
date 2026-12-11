#pragma once
#include "model.hpp"
#include <random>

namespace scratch {
struct Scene {
    int current, next, mode, submode;
    unsigned menus;
    bool local() const { return current==5 && next==5 && mode==3 && submode==1 && menus==0; }
};
struct Seats {
    uintptr_t left, right, leftKeys, rightKeys;
    int phase, character;
    bool eligible() const {
        return phase==2 && character==5 && left && right && left!=right &&
               leftKeys && rightKeys && leftKeys!=rightKeys;
    }
    bool owns(uintptr_t channel) const { return eligible() && channel==rightKeys; }
};
struct Playback {
    uintptr_t battle{}, channel{};
    unsigned tick{}, round{}, next=4;
    Chunk chunk{};
    uint16_t last{};
    std::array<int,8> counters{};
    void updateCounters() {
        auto advance = [](int old, int dir) {
            if (dir>0) return std::clamp(old,0,32766)+1;
            if (dir<0) return std::clamp(old,-32766,0)-1;
            return 0;
        };
        auto bit = [&](unsigned b) { return int((last >> b)&1); };
        counters[0] = advance(counters[0],bit(3)-bit(2));
        counters[1] = advance(counters[1],bit(1)-bit(0));
        for (unsigned i=2;i<8;++i) counters[i] = advance(counters[i],bit(i+2));
    }
    bool step(Model& model, std::mt19937& rng, const Actor& self, const Actor& opponent,
              uintptr_t manager, uintptr_t keymap, unsigned frame, unsigned currentRound) {
        if (battle != manager || channel != keymap || round != currentRound ||
            frame < tick || frame-tick > 1) *this = {};
        if (battle && frame==tick) return true;
        if (next==chunk.size()) {
            if (!model.infer(encode(self,opponent,last))) return false;
            chunk = model.sample(std::generate_canonical<double,32>(rng));
            next = 0;
        }
        last = chunk[next++];
        updateCounters();
        battle=manager;
        channel=keymap;
        tick=frame;
        round=currentRound;
        return true;
    }
};
}
