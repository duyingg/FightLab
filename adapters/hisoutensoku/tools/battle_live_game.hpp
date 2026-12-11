#pragma once

#include "../native/packaged_game.hpp"
#include "../soku_competitive/legacy_family.hpp"
#include "../soku_competitive/cognition_family.hpp"
#include "../soku_live/sure_v4/controllers.hpp"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <condition_variable>

namespace fightlab::hisoutensoku::live {
namespace fs = std::filesystem;

// The original worker owns one native step at a time. Keep its verified
// Match::step transport on one thread so apply can return after send and the
// game can still advance while the framework uses a real idle interval.
class InteractiveGame {
    using Time=std::chrono::steady_clock;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<Frame> next_;
    std::optional<std::uint16_t> requested_;
    std::exception_ptr failure_;
    bool stopping_{}, paced_{};
    std::uint64_t requests_{},sent_{};
    std::uint16_t second_input_{};
    Time::time_point submitted_{},arrived_{},shown_{},release_{};
    double predicted_us_=100.;
    HANDLE precision_timer_{CreateWaitableTimerExW(nullptr,nullptr,0x00000002,TIMER_ALL_ACCESS)};
    void publish(const Frame &frame) {
        std::lock_guard<std::mutex> held(mutex_);
        next_=frame;
        arrived_=Time::now();
        if(sent_) {
            const double us=std::chrono::duration<double,std::micro>(arrived_-submitted_).count();
            native_total_us+=us; native_max_us=std::max(native_max_us,us);
            predicted_us_=.8*predicted_us_+.2*us;
        }
        changed_.notify_all();
    }
    void run(packaged::Config cfg,int opponent,std::uint32_t seed) noexcept {
        try {
            packaged::Match match(cfg,5,opponent,seed);
            host_pid=match.host_pid();
            publish(match.frame());
            while(!match.frame().terminal){
                std::unique_lock<std::mutex> held(mutex_);
                changed_.wait(held,[&]{return stopping_ || requested_.has_value();});
                if(stopping_)break;
                const auto mask=*requested_,second=second_input_;requested_.reset();
                held.unlock();
                const auto &f=match.step(mask,second,[&]{
                    std::lock_guard<std::mutex> guard(mutex_);
                    submitted_=Time::now(); ++sent_; changed_.notify_all();
                });
                publish(f);
            }
        } catch(...) {
            std::lock_guard<std::mutex> held(mutex_);failure_=std::current_exception();changed_.notify_all();
        }
    }
public:
    DWORD host_pid{};
    double native_total_us{},native_max_us{},paced_wait_us{};
    double current_native_us{},current_interval_us{},current_pacing_wait_us{};
    std::vector<double> paced_intervals_us;
    std::size_t fast_grants{},paced_grants{},paced_samples{};
private:
    const char* protocol_;
    std::thread thread_;
public:
    InteractiveGame(packaged::Config cfg,int opponent,std::uint32_t seed)
        : protocol_(cfg.duel?"FLDUEL1":cfg.fusion?"FLGAME4":cfg.combat?"FLGAME3":"FLGAME2"),
          thread_([this,cfg=std::move(cfg),opponent,seed]{run(cfg,opponent,seed);}) {}
    const char* protocol() const {return protocol_;}
    ~InteractiveGame(){
        {std::lock_guard<std::mutex> held(mutex_);stopping_=true;changed_.notify_all();}
        thread_.join();
        if(precision_timer_)CloseHandle(precision_timer_);
    }
    Frame observe(){
        std::unique_lock<std::mutex> held(mutex_);
        changed_.wait(held,[&]{return failure_ || next_.has_value();});
        if(failure_)std::rethrow_exception(failure_);
        Frame f=std::move(*next_);next_.reset();
        const auto target=release_;const bool pace=paced_;
        current_native_us=sent_?std::chrono::duration<double,std::micro>(arrived_-submitted_).count():0.;
        current_pacing_wait_us=0.;
        held.unlock();
        if(pace) {
            const auto start=Time::now();
            if(target>start) {
                if(!precision_timer_)throw std::runtime_error("High-resolution Windows timer is unavailable for 60 Hz pacing");
                LARGE_INTEGER until{};
                until.QuadPart=-std::max<std::int64_t>(1,std::chrono::duration_cast<std::chrono::nanoseconds>(target-start).count()/100);
                if(!SetWaitableTimer(precision_timer_,&until,0,nullptr,nullptr,FALSE) ||
                   WaitForSingleObject(precision_timer_,5000)!=WAIT_OBJECT_0)throw std::runtime_error("60 Hz presentation clock failed");
                current_pacing_wait_us=std::chrono::duration<double,std::micro>(Time::now()-start).count();
                paced_wait_us+=current_pacing_wait_us;
            }
            ++paced_samples;
        }
        const auto now=Time::now();
        current_interval_us=shown_==Time::time_point{}?0.:std::chrono::duration<double,std::micro>(now-shown_).count();
        if(pace)paced_intervals_us.push_back(current_interval_us);
        shown_=now;
        return f;
    }
    void submit(std::uint16_t mask,bool pace){
        std::unique_lock<std::mutex> held(mutex_);
        if(next_ || requested_ || sent_!=requests_)throw std::logic_error("More than one outstanding game step");
        const auto last_release=release_;
        release_=(pace && paced_ ? last_release:shown_)+std::chrono::nanoseconds(16666667);
        paced_=pace;
        requested_=mask;++requests_;changed_.notify_all();
        changed_.wait(held,[&]{return failure_ || sent_==requests_;});
        if(failure_)std::rethrow_exception(failure_);
    }
    void set_duel_opponent_input(std::uint16_t mask){
        std::lock_guard<std::mutex> held(mutex_);
        second_input_=mask;
    }
    std::optional<Time::time_point> idle_deadline(){
        std::lock_guard<std::mutex> held(mutex_);
        const auto now=Time::now();
        if(paced_ && release_>now) {++paced_grants;return release_;}
        if(next_ || !sent_)return {};
        const auto end=submitted_+std::chrono::microseconds(std::int64_t(std::clamp(predicted_us_,10.,2000.)));
        if(end<=now)return {};
        ++fast_grants;return end;
    }
};

class PlayerPolicy {
    std::shared_ptr<const competitive::LegacyGeneration> family_;
    std::shared_ptr<const competitive::CognitionFamily> cognition_;
    competitive::LegacySeat context_;
public:
    PlayerPolicy(const fs::path &file, std::uint32_t seed):
        family_(std::make_shared<const competitive::LegacyGeneration>(std::vector<fs::path>{file})),
        context_(*family_,"hisoutensoku",family_->only_role(),0,seed) {}
    PlayerPolicy(std::shared_ptr<const competitive::LegacyGeneration> generation,unsigned role,unsigned seat,std::uint32_t seed):
        family_(std::move(generation)),context_(*family_,"hisoutensoku",role,seat,seed) {}
    const competitive::Model& actor() const noexcept {return context_.actor();}
    PlayerPolicy(std::shared_ptr<const competitive::CognitionFamily> generation,unsigned role,unsigned seat,std::uint32_t seed):
        cognition_(std::move(generation)),context_(cognition_->actor(role),seat,seed) {}
    const std::string& generation_id() const noexcept {return cognition_?cognition_->generation_id():family_->id();}
    const competitive::CognitionFamily* cognition() const noexcept {return cognition_.get();}
    std::uint16_t action(const Frame &f) {
        const auto seat=context_.seat();
        if(f.terminal)throw std::invalid_argument("Inference requested after terminal observation");
        return static_cast<std::uint16_t>(context_.step({f.obs[seat],f.round,
            f.fusion_measured?&f.fusion_features[seat]:nullptr,&f.object_list}));
    }
};

// Keep the exact public base observations and both physical readbacks for every
// execution. A terminal record has neither a proposed nor a submitted action.
class FrameFile {
    std::ofstream out_;
public:
    explicit FrameFile(const fs::path &path) : out_(path,std::ios::binary) {
        out_.exceptions(std::ios::badbit|std::ios::failbit);
        out_.write("FLBSTEP1",8);
    }
    void write(const Frame &f, std::uint16_t actor, std::uint16_t submitted) {
        fightlab_game_wire::Base wire{};
        wire.update=f.update;wire.index=f.index;wire.tick=f.tick;wire.round=f.round;wire.terminal=f.terminal;
        for (int i=0;i<2;++i) {
            std::copy(f.obs[i].begin(),f.obs[i].end(),wire.observations[i]);
            wire.hp_lost[i]=f.hp_lost[i];wire.applied[i]=f.applied[i];wire.score[i]=std::uint16_t(f.score[i]);
        }
        out_.write(reinterpret_cast<const char*>(&wire),sizeof(wire));
        const std::array<std::uint8_t,4> proof{std::uint8_t(f.stock_seat),std::uint8_t(f.stock_difficulty),
                                             std::uint8_t(f.stock_input_type),std::uint8_t(f.fusion_measured)};
        const std::array<std::uint16_t,2> actions{actor,submitted};
        out_.write(reinterpret_cast<const char*>(proof.data()),sizeof(proof));
        out_.write(reinterpret_cast<const char*>(actions.data()),sizeof(actions));
    }
};
} // namespace fightlab::hisoutensoku::live
