#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace fightlab::strategy {

struct InputDelay {
    std::chrono::milliseconds press{}, release{};
    unsigned updates_per_second=60;
};

// Sample the desired digital buttons after update N for the game's N+1 poll.
// Each edge must remain requested until its delivery poll. A reversed pending
// edge therefore cancels without a pulse; other buttons keep their original age.
class DigitalInputDelay {
    using Mask=std::uint32_t;
    using Tick=std::uint64_t;
    Tick press_,release_,round_{},tick_{};
    Mask desired_{},output_{};
    std::array<Tick,std::numeric_limits<Mask>::digits> changed_{};
    bool sampled_{};

    static Tick wait_updates(std::chrono::milliseconds delay,unsigned hz) {
        if(!hz || delay.count()<0 || static_cast<Tick>(delay.count())>(std::numeric_limits<Tick>::max)()/hz)
            throw std::invalid_argument("invalid digital input delay or update rate");
        const Tick numerator=static_cast<Tick>(delay.count())*hz;
        const Tick polls=numerator/1000+(numerator%1000!=0);
        return polls?polls-1:0; // The normal transport already consumes one update.
    }
public:
    explicit DigitalInputDelay(InputDelay timing={})
        :press_(wait_updates(timing.press,timing.updates_per_second)),
         release_(wait_updates(timing.release,timing.updates_per_second)) {}
    void reset() noexcept {sampled_=false;desired_=output_=0;}
    Mask sample(Tick round,Tick tick,Mask desired) {
        if(!press_ && !release_)return desired;
        if(sampled_ && round==round_ && tick==tick_) {
            if(desired!=desired_)throw std::logic_error("conflicting button samples at one update");
            return output_;
        }
        if(sampled_ && (round!=round_ || tick<tick_ || tick-tick_!=1))reset();
        const Mask edges=desired^desired_;
        Mask pending=desired^output_;
        for(unsigned bit=0;pending;++bit,pending>>=1) {
            if(!(pending&1))continue;
            const Mask key=Mask{1}<<bit;
            if(edges&key)changed_[bit]=tick;
            const Tick wait=(desired&key)?press_:release_;
            if(tick-changed_[bit]>=wait)output_^=key;
        }
        desired_=desired;round_=round;tick_=tick;sampled_=true;
        return output_;
    }
};
}
