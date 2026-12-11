// Offline 60 Hz timing acceptance. The CSV supplies recorded output masks and
// observed states. The worker receives only the current immutable model state.
#include "strategy/frame_ponder.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
using namespace fightlab::strategy;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr std::array<int, 6> slack_us{0, 450, 1800, 0, 3900, 900};
constexpr auto reserve = 100us;

void require(bool test, const char* message) {
    if (!test) throw std::runtime_error(message);
}
double micros(Clock::duration duration) {
    return std::chrono::duration<double, std::micro>(duration).count();
}
constexpr double one_frame_us = 1000000.0 / 60.;
bool legal_mask(MoveId move) {
    return move < 1024 && (move & 3u) != 3u && (move & 12u) != 12u;
}
class FrameTimer {
#ifdef _WIN32
    HANDLE timer_ = CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE);
#endif
public:
    ~FrameTimer() {
#ifdef _WIN32
        if (timer_) CloseHandle(timer_);
#endif
    }
    const char* name() const {
#ifdef _WIN32
        if (timer_) return "windows-high-resolution-waitable-timer";
#endif
        return "standard-sleep-until";
    }
    void wait_until(Clock::time_point target) const {
#ifdef _WIN32
        if (timer_) {
            using TimerUnit = std::chrono::duration<long long,std::ratio<1,10000000>>;
            for (;;) {
                const auto remaining=std::chrono::duration_cast<TimerUnit>(target-Clock::now()).count();
                if (remaining<=0) return;
                LARGE_INTEGER delay{};
                delay.QuadPart=-remaining;
                if (!SetWaitableTimer(timer_,&delay,0,nullptr,nullptr,FALSE) ||
                    WaitForSingleObject(timer_,INFINITE)!=WAIT_OBJECT_0)
                    throw std::runtime_error("frame waitable timer failed");
            }
        }
#endif
        std::this_thread::sleep_until(target);
    }
};
double process_cpu() {
#ifdef _WIN32
    FILETIME created, exited, system, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &system, &user))
        throw std::runtime_error("GetProcessTimes failed");
    auto seconds = [](FILETIME t) { return (t.dwHighDateTime * 4294967296. + t.dwLowDateTime) * 1e-7; };
    return seconds(system) + seconds(user);
#else
    return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
#endif
}

struct Frame {
    unsigned round, tick;
    MoveId output, enemy_held;
    int self_animation, enemy_animation, self_hp, enemy_hp, self_x_bin, enemy_x_bin;
};
std::vector<Frame> read_frames(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::string line;
    std::getline(input, line);
    require(line == "round,tick,p2_output,p1_held,p2_animation,p1_animation,p2_hp,p1_hp,p2_x_bin,p1_x_bin",
            "unexpected frame fixture columns");
    std::vector<Frame> result;
    while (std::getline(input, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream fields(line);
        Frame f{};
        require(bool(fields >> f.round >> f.tick >> f.output >> f.enemy_held >> f.self_animation
                     >> f.enemy_animation >> f.self_hp >> f.enemy_hp >> f.self_x_bin >> f.enemy_x_bin),
                "invalid capture row");
        require(legal_mask(f.output) && f.enemy_held < 1024, "invalid recorded physical input");
        require(result.empty() || (result.back().round == f.round && f.tick == result.back().tick + 1),
                "input must be one continuous original round");
        result.push_back(f);
    }
    require(result.size() >= 18, "capture too short");
    return result;
}

struct State {
    unsigned round, tick;
    MoveId prior_own, prior_enemy, enemy;
    int self_animation, enemy_animation, self_hp, enemy_hp, self_x, enemy_x;
};
State observed(const Frame& row, const Frame* last) {
    return {row.round, row.tick, last ? last->output : 0u,
            last ? last->enemy_held : row.enemy_held, row.enemy_held,
            row.self_animation, row.enemy_animation, row.self_hp, row.enemy_hp, row.self_x_bin, row.enemy_x_bin};
}
PonderKey key(const State& state) {
    std::string id = "p2";
    for (int field : {int(state.prior_own), int(state.prior_enemy), int(state.enemy),
                      state.self_animation, state.enemy_animation, state.self_hp, state.enemy_hp,
                      state.self_x, state.enemy_x}) {
        id += '/' + std::to_string(field);
    }
    return {1, state.round, state.tick, 1, 1, 1, std::move(id)};
}
State project(State current, MoveId own, MoveId enemy, unsigned cadence) {
    current.tick += cadence;
    current.prior_own = own;
    current.prior_enemy = cadence == 1 ? current.enemy : enemy;
    current.enemy = enemy;
    return current;
}
std::vector<MoveId> ours(const State&) { return {0,1,2,4,8,16,32,64}; }
std::vector<MoveId> theirs(const State& state) { return {state.enemy, state.enemy ? 0u : 1u}; }
std::vector<MoveProbability> forecast(const State& s, const std::vector<MoveId>& legal) {
    std::vector<MoveProbability> result;
    for (auto move : legal) result.push_back({move, move == s.enemy ? .85 : .15});
    return result;
}

// Probe the public API while the evaluator is guaranteed to be inside a
// blocked adapter step. The safety timeout makes an accidental join observable.
double blocked_evaluator_probe(const State& origin) {
    std::atomic<bool> entered{false}, release{false}, timed_out{false};
    FramePonder session;
    auto blocked = [&](const State& s, MoveId own, MoveId enemy) {
        entered.store(true);
        const auto limit = Clock::now() + 300ms;
        while (!release.load() && Clock::now() < limit) std::this_thread::sleep_for(100us);
        if (!release.load()) timed_out.store(true);
        return std::vector<ForwardOutcome<State>>{{project(s,own,enemy,1),1,0,false}};
    };
    auto snapshot = std::make_shared<const State>(origin);
    auto ticket = session.after_submit(snapshot, 0, ours, theirs, forecast, blocked, key);
    session.grant(ticket, Clock::now() + 1s);
    const auto limit = Clock::now() + 2s;
    while (!entered.load() && Clock::now() < limit) std::this_thread::sleep_for(100us);
    require(entered.load(), "worker failed to start rendezvous");
    auto start = Clock::now();
    require(!session.poll(ticket,key(origin)), "blocked evaluator published a plan");
    const auto fallback = session.next_decision(ticket,key(origin),0,legal_mask);
    require(!fallback.pondered && fallback.move == 0, "blocked evaluator changed the baseline decision");
    session.withdraw(ticket);
    const auto next = session.after_submit(snapshot, 0, ours, theirs, forecast, blocked, key);
    session.cancel(next);
    const auto elapsed = Clock::now() - start;
    release.store(true);
    const double elapsed_us = micros(elapsed);
    if (timed_out.load() || elapsed_us >= one_frame_us)
        throw std::runtime_error("blocked evaluator foreground probe took " + std::to_string(elapsed_us) +
                                 " us, required strictly under " + std::to_string(one_frame_us) + " us");
    return elapsed_us;
}

struct Activity {
    explicit Activity(std::size_t size) : work(size), foreign(size) {
        for (auto& count : work) count.store(0);
        for (auto& count : foreign) count.store(0);
    }
    std::atomic<std::size_t> displayed{0};
    std::vector<std::atomic<unsigned>> work, foreign;
};

// The timing load evaluates uncertainty about exact positions within the
// available bins. This bounded surrogate is deliberately separate from the
// game engine; no recorded future state or output mask enters its forecasts.
std::vector<ForwardOutcome<State>> advance(const State& s, MoveId own, MoveId enemy,
                                          IdleWorker::Work& work, Activity& activity, std::size_t job,
                                          unsigned cadence) {
    double score = 0;
    const int drive = int(bool(own&2)) - int(bool(own&1)) - int(bool(enemy&2)) + int(bool(enemy&1));
    for (unsigned offset = 0; offset < 96; ++offset) {
        if (offset % 16 == 0) {
            if (!work.checkpoint()) return {};
            const auto frame = activity.displayed.load();
            ++activity.work[frame];
            if (frame / cadence != job) ++activity.foreign[frame];
        }
        double distance = 160. * (s.enemy_x-s.self_x) + (double(offset)-47.5)*2.;
        double velocity = (double(offset%9)-4.)*.35;
        for (unsigned i = 0; i < cadence; ++i) {
            velocity = .8*velocity + .5*drive;
            distance += velocity;
        }
        const double reach = std::exp(-std::abs(distance)/96.);
        score += (double(s.self_hp)-s.enemy_hp)/10000. +
                 (int(bool(own&0x3f0))-int(bool(enemy&0x3f0)))*reach;
    }
    return {{project(s,own,enemy,cadence),1,std::tanh(score/96.),false}};
}

struct Record {
    double lateness{}, sent_late{}, api{}, grant{};
    unsigned sent{}, model_ready{}, hit{}, stale_rejected{}, depth{}, invalid_key_rejections{};
};
struct ShadowReceipt {
    unsigned tick;
    MoveId original;
    FrameDecision submitted;
};
struct Stats {
    unsigned opportunities{}, ready{}, hits{}, stale{}, not_ready{}, revision_checks{}, spans{}, max_slices{};
    std::uint64_t grants{}, checkpoints{}, overruns{};
    double max_overrun{}, cpu{}, seconds{}, blocked_us{};
};

void run(const std::vector<Frame>& frames, const std::filesystem::path& output, unsigned cadence) {
    std::vector<Record> trace(frames.size());
    // A second local receiver accepts the actual return value of next_decision.
    // It cannot mutate the recorded actuator tape or the next observed state.
    std::vector<ShadowReceipt> shadow_receipts;
    shadow_receipts.reserve((frames.size()+cadence-1)/cadence);
    auto submit_shadow = [&](unsigned tick, MoveId original, const FrameDecision& decision) {
        require(legal_mask(decision.move), "shadow receiver was sent an illegal physical input");
        require(decision.pondered ? decision.depth > 0 : decision.move == original,
                "shadow receiver observed an invalid cached decision or fallback");
        shadow_receipts.push_back({tick,original,decision});
    };
    Activity activity(frames.size());
    FrameTimer timer;
    Stats stats;
    stats.blocked_us = blocked_evaluator_probe(observed(frames.front(), nullptr));
    FramePonder session;
    FramePonder::Ticket ticket{};
    PonderKey predicted{};
    MoveId prior_commit{};
    auto counters = [&] {
        const auto state = session.status(ticket);
        require(bool(state), "lost active ticket");
        if (state->error) std::rethrow_exception(state->error);
        stats.grants += state->grants;
        stats.checkpoints += state->checkpoints;
        stats.overruns += state->overruns;
        stats.max_overrun = (std::max)(stats.max_overrun, micros(state->max_overrun));
    };
    const auto frame_time = [](std::size_t i) {
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(i)/60.));
    };
    const auto cpu_start = process_cpu();
    const auto start = Clock::now();
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto scheduled = start + frame_time(i);
        timer.wait_until(scheduled);
        const auto actual_start = Clock::now();
        auto& record = trace[i];
        record.lateness = micros(actual_start-scheduled);
        const auto& frame = frames[i];
        record.sent = frame.output; // local actuator sink; no planner result can rewrite this action
        record.sent_late = micros(Clock::now()-scheduled);
        activity.displayed.store(i);
        const auto api_start = Clock::now();
        if (i % cadence == 0) {
            const State current = observed(frame, i ? &frames[i-1] : nullptr);
            const auto actual_key = key(current);
            const auto selected = session.next_decision(ticket,actual_key,frame.output,legal_mask);
            require(!selected.pondered || (ticket && actual_key == predicted),
                    "shadow receiver would reuse a mismatched state");
            submit_shadow(frame.tick,frame.output,selected);
            if (ticket) {
                ++stats.opportunities;
                const auto prepared = session.poll(ticket, predicted);
                const auto usable = session.poll(ticket, actual_key);
                record.model_ready = bool(prepared);
                if (prepared) ++stats.ready;
                if (usable) {
                    require(actual_key == predicted && usable->key == actual_key && usable->committed == prior_commit
                            && usable->plan.choice && usable->plan.depth >= 1, "mismatched or incomplete hit");
                    record.hit = 1;
                    record.depth = usable->plan.depth;
                    ++stats.hits;
                    auto changed_state = actual_key;
                    changed_state.state_identity += "/other";
                    auto changed_policy = actual_key;
                    ++changed_policy.policy_revision;
                    require(!session.poll(ticket, changed_state) && !session.poll(ticket, changed_policy),
                            "a stale decision or policy reused the plan");
                    record.invalid_key_rejections = 2;
                    stats.revision_checks += 2;
                } else if (prepared && !(actual_key == predicted)) {
                    record.stale_rejected = 1;
                    ++stats.stale;
                } else ++stats.not_ready;
                counters();
            }
            const auto job = i/cadence;
            ticket = session.after_submit(std::make_shared<const State>(current), record.sent, ours, theirs, forecast,
                [&activity,job,cadence](const State& s, MoveId own, MoveId enemy, IdleWorker::Work& work) {
                    return advance(s,own,enemy,work,activity,job,cadence);
                }, key, PonderLimits{SearchLimits{5,100000,2,0},1});
            prior_commit = record.sent;
            predicted = key(project(current, prior_commit, current.enemy,cadence));
        }
        const auto now = Clock::now();
        const auto budget = std::chrono::microseconds(slack_us[i%slack_us.size()]);
        const auto until = (std::min)(now+budget, start+frame_time(i+1));
        if (until > now + reserve) {
            record.grant = micros(until-now-reserve);
            session.grant(ticket,until,reserve);
        } else session.withdraw(ticket);
        record.api = micros(Clock::now()-api_start);
    }
    timer.wait_until(start+frame_time(frames.size()));
    session.withdraw(ticket);
    counters();
    session.cancel(ticket);
    stats.seconds = std::chrono::duration<double>(Clock::now()-start).count();
    stats.cpu = process_cpu()-cpu_start;
    std::ofstream csv(output);
    csv << "round,tick,original,sent,slot_us,effective_us,start_late_us,sent_late_us,foreground_api_us,work_blocks,foreign_blocks,"
           "ready,hit,stale_rejected,depth,invalid_key_rejections,shadow_submitted,shadow_move,shadow_source,shadow_depth\n";
    csv << std::fixed << std::setprecision(3);
    unsigned slices = 0, zero_work = 0, foreign = 0;
    unsigned used_cached = 0, used_original = 0, changed_shadow_moves = 0, zero_slot_fallbacks = 0;
    unsigned missed_submissions = 0;
    for (std::size_t i=0;i<frames.size();++i) {
        const auto& f=frames[i];
        const auto& row=trace[i];
        const unsigned blocks=activity.work[i].load(), late=activity.foreign[i].load();
        require(row.sent == f.output, "foreground output sequence changed");
        if (row.sent_late >= one_frame_us) ++missed_submissions;
        foreign += late;
        if (!row.grant) zero_work += blocks;
        if (blocks) ++slices;
        if ((i+1)%cadence == 0 || i+1 == frames.size()) {
            if (slices>1) ++stats.spans;
            stats.max_slices=(std::max)(stats.max_slices,slices);
            slices=0;
        }
        csv << f.round<<','<<f.tick<<','<<f.output<<','<<row.sent<<','<<slack_us[i%slack_us.size()]<<','
            <<row.grant<<','<<row.lateness<<','<<row.sent_late<<','<<row.api<<','<<blocks<<','<<late<<','<<row.model_ready<<','
            <<row.hit<<','<<row.stale_rejected<<','<<row.depth<<','<<row.invalid_key_rejections;
        if (i % cadence == 0) {
            const auto& receipt = shadow_receipts.at(i/cadence);
            require(receipt.tick == f.tick && receipt.original == f.output, "shadow receipt has wrong tick or baseline");
            if (receipt.submitted.pondered) ++used_cached; else ++used_original;
            if (receipt.submitted.move != receipt.original) ++changed_shadow_moves;
            if (cadence == 1 && i && trace[i-1].grant == 0.) {
                require(!receipt.submitted.pondered && receipt.submitted.move == receipt.original,
                        "next-frame decision used a result from an unfunded generation");
                ++zero_slot_fallbacks;
            }
            csv << ",1," << receipt.submitted.move << ',' << (receipt.submitted.pondered ? "cached" : "original")
                << ',' << receipt.submitted.depth << '\n';
        } else csv << ",0,,,\n";
    }
    csv.close();
    require(bool(csv), "cannot write timing trace");
    const auto quantiles = [&trace](double Record::*field) {
        std::vector<double> values;
        for (const auto& row:trace) values.push_back(row.*field);
        std::sort(values.begin(),values.end());
        const auto rank=[&](std::size_t percentile) { return values[(percentile*values.size()+99)/100-1]; };
        std::ostringstream text;
        text<<std::fixed<<std::setprecision(3)<<"{\"p50\":"<<rank(50)<<",\"p95\":"<<rank(95)
            <<",\"p99\":"<<rank(99)<<",\"max\":"<<values.back()<<"}";
        return text.str();
    };
    std::cout << std::fixed << std::setprecision(3) << "{\"frames\":"<<frames.size()<<",\"timer\":\""
        <<timer.name()<<"\",\"decision_cadence\":"<<cadence<<",\"foreground_api_us\":"<<quantiles(&Record::api)
        <<",\"frame_start_late_us\":"<<quantiles(&Record::lateness)<<",\"wall_s\":"<<stats.seconds
        <<",\"original_sent_late_us\":"<<quantiles(&Record::sent_late)<<",\"missed_submit_deadlines\":"<<missed_submissions
        <<",\"process_cpu_s\":"<<stats.cpu<<",\"blocked_api_us\":"<<stats.blocked_us
        <<",\"blocked_api_limit_us\":"<<one_frame_us<<",\"shadow_submissions\":"<<shadow_receipts.size()
        <<",\"used_cached\":"<<used_cached<<",\"used_original\":"<<used_original
        <<",\"changed_shadow_moves\":"<<changed_shadow_moves<<",\"zero_slot_fallbacks\":"<<zero_slot_fallbacks
        <<",\"opportunities\":"<<stats.opportunities<<",\"ready\":"<<stats.ready<<",\"hits\":"<<stats.hits
        <<",\"stale_rejected\":"<<stats.stale<<",\"not_ready\":"<<stats.not_ready
        <<",\"invalid_key_rejections\":"<<stats.revision_checks<<",\"jobs_across_slices\":"<<stats.spans
        <<",\"max_active_slices\":"<<stats.max_slices<<",\"grants\":"<<stats.grants<<",\"checkpoints\":"<<stats.checkpoints
        <<",\"overruns\":"<<stats.overruns<<",\"max_overrun_us\":"<<stats.max_overrun
        <<",\"zero_grant_blocks\":"<<zero_work<<",\"foreign_blocks\":"<<foreign<<"}\n";
    require(!missed_submissions && !zero_work && !foreign, "original submission deadline or idle-window violation");
    require(cadence == 1 || (stats.hits && stats.stale && stats.spans && stats.revision_checks),
            "required readiness, invalidation or budget invariants not demonstrated");
    require(used_original && used_cached + used_original == shadow_receipts.size() &&
            (cadence == 1 ? zero_slot_fallbacks > 0 : (used_cached && changed_shadow_moves)),
            "shadow receiver did not observe both cached substitutions and original fallbacks");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc!=3 && argc!=4) throw std::invalid_argument("usage: ponder-timing FRAMES.csv TRACE.csv [6|1]");
    const std::string cadence = argc==4 ? argv[3] : "6";
    if (cadence!="1" && cadence!="6") throw std::invalid_argument("decision cadence must be 1 or 6 frames");
    run(read_frames(argv[1]), argv[2], cadence=="1" ? 1u : 6u);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
