// Chronological, whole-match evaluation from original FLSREP10 seats; no game or learner is launched.
#include "../native/adapter_replay_rows.hpp"
#include "opponent_replay_inputs.hpp"
#include "strategy/empirical_forward_model.hpp"
#include "strategy/forecast_blend.hpp"
#include "strategy/lookahead.hpp"
#include "strategy/opponent_model.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
namespace s = fightlab::strategy;
namespace rep = fightlab::adapter_replay;
using Json = nlohmann::json;
using Menu = std::vector<s::MoveId>;
using Counts = std::map<s::MoveId,unsigned>;
using Joint = std::tuple<std::uint64_t,s::MoveId,s::MoveId>;

constexpr unsigned response_ticks=8, outcome_ticks=24, min_matches=2;
constexpr unsigned early_ticks=16;
const Menu responses{0,1,2,3,4,5};

struct Fighter {
    int role, action, elapsed, hp, facing;
    double x, y;
};
struct Frame {
    unsigned round, tick;
    Fighter named, defender;
    std::array<bool,3> contact{};
};
Fighter fighter(const rep::Row &row, unsigned seat) {
    const auto *p=row.base.data()+8*seat;
    return {int(std::lround(p[0])),int(std::lround(p[3]*1000)),int(std::lround(p[4]*1000)),
            int(std::lround(p[5]*10000)),int(std::lround(p[7])),p[1]*1280.,p[2]*1000.};
}
bool consecutive(const Frame &a,const Frame &b) {return a.round==b.round && b.tick==a.tick+1;}
bool has(const Menu &menu,int action) {return std::binary_search(menu.begin(),menu.end(),s::MoveId(action));}
bool attack_onset(const Frame &before,const Frame &now,const Menu &legal) {
    return before.named.action!=now.named.action && now.named.elapsed<=1 && has(legal,now.named.action);
}
bool movement(int a) {return (a>=4 && a<=8) || (a>=200 && a<=212) || a==214;}
unsigned attack_group(int a) {return a<400 ? 2 : a<500 ? 3 : a<600 ? 4 : 5;}
int distance_bin(const Frame &f) {
    const double dx=std::abs(f.named.x-f.defender.x);
    return dx<160 ? 0 : dx<400 ? 1 : 2;
}
std::uint64_t context(const Frame &f) {
    // Every field comes from the preceding public frame. Keep identities outside the situation key.
    const unsigned defender_phase=f.defender.action<50 ? 0u : f.defender.action<200 ? 1u
        : f.defender.action<300 ? 2u : f.defender.action<700 ? 3u : 4u;
    return (((distance_bin(f)*2u+(f.named.y>1))*2u+(f.defender.y>1))*5u)+defender_phase;
}
std::uint64_t forward_state(const Frame &f) {
    // A response is evaluated within one matchup; airborne fighters have different available responses.
    return (((std::uint64_t(f.defender.role)*20+f.named.role)*3+distance_bin(f))*2
            +unsigned(f.defender.y>1))*2+unsigned(f.named.y>1);
}

using PayoffContext = std::array<double,13>;
PayoffContext payoff_context(const Frame &f,const Frame *previous) {
    const double distance=std::abs(f.named.x-f.defender.x);
    const double closing=previous ? (std::abs(previous->named.x-previous->defender.x)-distance)/32. : 0.;
    const int move=f.named.action;
    const bool ranged=(move>=400 && move<=432) || (move>=500 && move<=593) || (move>=600 && move<=619);
    return {1.-std::clamp(distance/400.,0.,1.),std::clamp((f.named.y-f.defender.y)/240.,-1.,1.),
            std::clamp(closing,-1.,1.),double(f.named.y>1),double(f.defender.y>1),
            double(move>=300 && move<=332),double(ranged),std::clamp(f.named.elapsed/16.,0.,1.),
            double(f.defender.action>=4 && f.defender.action<=10),std::clamp(f.defender.elapsed/16.,0.,1.),
            double(f.contact[0]),double(f.contact[1]),double(f.contact[2])};
}

struct Decision {
    s::ObservedMove observed;
    unsigned round,tick;
    bool counter_query=false;
    std::uint64_t state{};
    std::optional<s::EmpiricalTransition> transition;
};
struct Match {
    Json metadata;
    Menu legal;
    std::vector<Decision> events;
    struct Window {
        s::ObservedMove label;unsigned lead;
        unsigned round,tick;int facing;
        std::uint64_t state;
        bool defender_neutral,aligned;
        std::optional<s::EmpiricalTransition> physical;
    };
    std::vector<Window> windows;
    std::vector<PayoffContext> payoff_contexts;
    unsigned censored{};
    Json aligned_segments=Json::array();
    unsigned same_id_resets{}, late_ids{}, broken_steps{};
};

// Only voluntary movement or attack onsets are coded as responses. Staying still or being
// interrupted before a new voluntary action is visible belongs to "no visible new action".
s::MoveId response(const std::vector<Frame> &frames,std::size_t start,const Menu &legal) {
    for (std::size_t i=start;i<start+response_ticks;++i) {
        const int prior=frames[i-1].defender.action, current=frames[i].defender.action;
        if (prior==current) continue;
        if (movement(current)) return 1;
        if (has(legal,current)) return attack_group(current);
        if (current>=50 && current<200) break;
    }
    return 0;
}
Match read_match(const Json &meta,const Json &repertoires,bool payoff_mode=false) {
    Match match;
    match.metadata=meta;
    int side=meta.at("seat"), role=meta.at("characters").at(side), other=meta.at("characters").at(1-side);
    match.legal=repertoires.at(std::to_string(role)).get<Menu>();
    const auto defender_moves=repertoires.at(std::to_string(other)).get<Menu>();
    std::ifstream input(fs::u8path(meta.at("seat_file").get<std::string>()),std::ios::binary);
    char magic[8];
    if (!input.read(magic,8)) throw std::runtime_error("Missing seat header");
    const bool skills=std::memcmp(magic,rep::skill_magic,8)==0;
    if ((!skills && std::memcmp(magic,rep::fighter_magic,8)) || (skills ? "FLSREP10" : "FLSREP9")!=meta.value("wire",std::string("FLSREP10")))
        throw std::runtime_error("Verified adapter seat format mismatch");
    std::vector<Frame> frames;
    std::vector<replay_inputs::Label> inputs;
    while (input.peek()!=std::char_traits<char>::eof()) {
        const auto r=rep::read(input,true,true,skills);
        Frame f{r.round,r.tick,fighter(r,0),fighter(r,1)};
        if (payoff_mode)
            f.contact={r.extension[fightlab_fusion::own_body_overlap]>0,
                       r.extension[fightlab_fusion::own_current]>0,r.extension[fightlab_fusion::enemy_current]>0};
        if (f.named.role!=role || f.defender.role!=other) throw std::runtime_error("Capture seat disagrees with original REP");
        frames.push_back(f);
        unsigned held=0;
        for (unsigned bit=0;bit<10;++bit) {
            const float v=r.base[16+bit];
            if (v!=0 && v!=1) throw std::runtime_error("Invalid original FLSREP10 held bit");
            held|=unsigned(v)<<bit;
        }
        inputs.push_back({held,replay_inputs::Controller::legal_masks().at(r.action),bool(r.valid)});
    }
    if (input.bad() || frames.size()!=meta.at("rows").get<std::size_t>() || !meta.at("terminal").get<bool>())
        throw std::runtime_error("Incomplete replay capture");
    // Query on the first acquired active frame and every 16 updates thereafter. No
    // attack, input or outcome is consulted to choose these anchors. A final short
    // window in each contiguous round segment is censored even if an attack appeared.
    replay_inputs::PairStream physical(fs::u8path(meta.at("source").get<std::string>()),meta.at("rep_payload"),
                                      meta.at("rep_input_pairs"),side);
    std::size_t previous_raw_end=0;
    for (std::size_t first=0;first<frames.size();) {
        std::size_t end=first+1;
        while (end<frames.size() && consecutive(frames[end-1],frames[end])) ++end;
        const auto alignment=physical.align(inputs,first,end);
        const bool aligned=alignment.raw_start && *alignment.raw_start>=previous_raw_end;
        Json evidence={{"round",frames[first].round},{"first_tick",frames[first].tick},{"rows",end-first},
            {"matched_occurrences_capped_at_two",alignment.occurrences},{"unique_and_ordered",aligned}};
        if (aligned) {
            previous_raw_end=*alignment.raw_start+end-first;
            evidence["raw_pair_at_first_held"]=*alignment.raw_start;
        }
        match.aligned_segments.push_back(evidence);
        for (std::size_t anchor=first;anchor<end;anchor+=early_ticks) {
            if (end-anchor<=early_ticks) {++match.censored; break;}
            s::MoveId move=0; unsigned lead=0;
            for (unsigned offset=1;offset<=early_ticks;++offset) {
                const auto j=anchor+offset;
                if (attack_onset(frames[j-1],frames[j],match.legal)) {
                    move=s::MoveId(frames[j].named.action);lead=offset;break;
                }
            }
            const auto &a=frames[anchor], &z=frames[anchor+early_ticks];
            Match::Window w{{context(a),move,anchor==first},lead,a.round,a.tick,a.defender.facing,forward_state(a),
                a.defender.action>=0 && a.defender.action<=10,aligned,{}};
            if (aligned && w.defender_neutral) {
                const auto command=replay_inputs::command4(physical,*alignment.raw_start+anchor-first,w.facing);
                if (command) {
                    const auto net=(a.named.hp-z.named.hp)-(a.defender.hp-z.defender.hp);
                    w.physical=s::EmpiricalTransition{w.state,*command,move,forward_state(z),std::clamp(net/10000.,-1.,1.),false};
                }
            }
            match.windows.push_back(w);
            if (payoff_mode) match.payoff_contexts.push_back(payoff_context(a,anchor>first ? &frames[anchor-1] : nullptr));
        }
        first=end;
    }
    std::size_t next_window=0;
    bool reset=true;
    for (std::size_t i=1;i<frames.size();++i) {
        const auto &before=frames[i-1], &now=frames[i];
        if (!consecutive(before,now)) {reset=true; next_window=i+1; ++match.broken_steps; continue;}
        if (!has(match.legal,now.named.action)) continue;
        if (before.named.action==now.named.action) {
            if (now.named.elapsed<before.named.elapsed && now.named.elapsed<=1) ++match.same_id_resets;
            continue;
        }
        if (now.named.elapsed>1) {++match.late_ids; continue;}
        Decision e{{context(before),s::MoveId(now.named.action),reset},now.round,now.tick};
        reset=false;
        // The opportunity is a named attack onset with a neutral defender on the preceding
        // frame. Eligibility and the non-overlap gate do not use the subsequent outcome.
        if (i>=next_window && before.defender.action>=0 && before.defender.action<=10) {
            e.counter_query=true;
            e.state=forward_state(before);
            next_window=i+outcome_ticks;
            const auto last=i+outcome_ticks-1;
            if (last<frames.size() && std::adjacent_find(frames.begin()+i-1,frames.begin()+last+1,
                    [](const Frame &a,const Frame &b){return !consecutive(a,b);})==frames.begin()+last+1) {
                const auto &end=frames[last];
                const auto net=(before.named.hp-end.named.hp)-(before.defender.hp-end.defender.hp);
                e.transition=s::EmpiricalTransition{e.state,response(frames,i,defender_moves),
                    e.observed.move,forward_state(end),std::clamp(net/10000.,-1.,1.),false};
            }
        }
        match.events.push_back(std::move(e));
    }
    return match;
}

struct Score {
    unsigned n{}, top1{}, top5{};
    double loss{};
    void add(std::vector<s::MoveProbability> p,s::MoveId actual) {
        std::sort(p.begin(),p.end(),[](auto a,auto b){
            return a.probability==b.probability ? a.move<b.move : a.probability>b.probability;
        });
        const auto it=std::find_if(p.begin(),p.end(),[&](auto m){return m.move==actual;});
        if (it==p.end() || !(it->probability>0)) throw std::runtime_error("Uncovered attack label");
        double sum=0.; for (auto m:p) sum+=m.probability;
        if (std::abs(sum-1.)>1e-8) throw std::runtime_error("Forecast mass is not one");
        ++n; top1+=it==p.begin(); top5+=it-p.begin()<5; loss-=std::log(it->probability);
    }
    Json json() const {return {{"n",n},{"top1",top1},{"top5",top5},{"nll_sum",loss}};}
};

struct EarlyScore {
    Score classes;
    unsigned attacked{}, correct_attack{}, alarms{}, true_alarms{}, exact_alarms{};
    std::array<unsigned,early_ticks+1> lead{}, correct_lead{}, alarm_exact_lead{};
    void add(const std::vector<s::MoveProbability> &p, const Match::Window &window) {
        const auto actual=window.label.move;
        classes.add(p,actual);
        auto ranked=p;
        std::sort(ranked.begin(),ranked.end(),[](auto a,auto b){
            return a.probability==b.probability ? a.move<b.move : a.probability>b.probability;
        });
        const auto none=std::find_if(p.begin(),p.end(),[](auto x){return x.move==0;});
        const auto attack=std::find_if(ranked.begin(),ranked.end(),[](auto x){return x.move!=0;});
        if (none==p.end() || attack==ranked.end()) throw std::runtime_error("Expected both timing outcomes");
        const bool alarm=1.-none->probability>=0.5;
        alarms+=alarm;
        if (!actual) return;
        ++attacked;++lead.at(window.lead);
        if (ranked.front().move==actual) {++correct_attack;++correct_lead.at(window.lead);}
        if (alarm) {
            ++true_alarms;
            if (attack->move==actual) {++exact_alarms;++alarm_exact_lead.at(window.lead);}
        }
    }
    Json json() const {
        return {{"classes",classes.json()},{"actual_attack",attacked},{"exact_nonempty",correct_attack},
            {"alarms",alarms},{"true_alarms",true_alarms},{"alarm_exact_attack",exact_alarms},
            {"actual_lead_histogram",lead},{"exact_lead_histogram",correct_lead},{"alarm_exact_lead_histogram",alarm_exact_lead}};
    }
};

struct PhysicalScores {
    unsigned neutral{},queries{},unaligned{},outside_menu{},none_supported{},no_common_attack{},issued{},any_two{};
    unsigned factual{},factual_attack{},observed_nonempty{},single_attack{},any_shared{};
    unsigned facing_left{},facing_right{};
    double error{},zero_error{},attack_error{},attack_zero_error{},chosen_mass{},attack_mass{},highest_mass=-1.;
    Json example=nullptr;
    Json shared_diagnostic=nullptr;
    double diagnostic_mass=-1.;
    Json json() const {
        return {{"neutral_windows",neutral},{"queries",queries},{"unaligned",unaligned},{"observed_command_outside_menu",outside_menu},
            {"no_supported_choice",none_supported},{"choice_without_shared_attack",no_common_attack},{"issued",issued},
            {"any_two_commands_with_shared_attack",any_two},{"chosen_mass_sum",chosen_mass},{"shared_attack_mass_sum",attack_mass},
            {"at_least_one_command_supports_a_nonempty_attack",single_attack},{"chosen_has_comparison_including_no_attack",any_shared},
            {"on_menu_observed_nonempty",observed_nonempty},{"all_outcomes_comparison_example",shared_diagnostic},
            {"factual_supported",factual},{"factual_nonempty_supported",factual_attack},{"absolute_error_sum",error},
            {"zero_change_error_sum",zero_error},{"nonempty_absolute_error_sum",attack_error},{"nonempty_zero_error_sum",attack_zero_error},
            {"facing_left",facing_left},{"facing_right",facing_right},{"best_example",example}};
    }
};
void score_physical(PhysicalScores &result,const s::EmpiricalForwardModel &forward,const std::map<Joint,std::set<std::string>> &support,
                    const Match &m,const Match::Window &w,const Menu &legal,const std::vector<s::MoveProbability> &forecast) {
    if (!w.defender_neutral) return;
    ++result.neutral;
    if (!w.aligned) {++result.unaligned;return;}
    if (w.facing!=1 && w.facing!=-1) throw std::runtime_error("Cannot orient a held-out physical command");
    ++result.queries;
    if (w.facing==-1) ++result.facing_left; else ++result.facing_right;
    if (!w.physical) ++result.outside_menu;
    else {
        const auto &t=*w.physical;
        result.observed_nonempty+=bool(t.opponent_move);
        auto seen=forward.predict(t.state,t.self_move,t.opponent_move,min_matches);
        if (!seen.outcomes.empty()) {
            double estimate=0.;for (const auto &o:seen.outcomes) estimate+=o.probability*o.value;
            ++result.factual;result.factual_attack+=bool(t.opponent_move);
            result.error+=std::abs(estimate-t.value);result.zero_error+=std::abs(t.value);
            if (t.opponent_move) {result.attack_error+=std::abs(estimate-t.value);result.attack_zero_error+=std::abs(t.value);}
        }
    }
    const auto plan=s::plan_counters(w.state,[](auto){return replay_inputs::commands();},[&](auto){return legal;},
        [&](auto,const auto &){return forecast;},[&](auto state,auto ours,auto theirs){
            return forward.predict(state,ours,theirs,min_matches).outcomes;
        },s::SearchLimits{1,4096,0,0.});
    if (!plan.choice) {++result.none_supported;return;}
    const bool has_attack=std::any_of(plan.candidates.begin(),plan.candidates.end(),[](const auto &c){
        return std::any_of(c.branches.begin(),c.branches.end(),[](const auto &b){return b.opponent.move && b.result.coverage>=1.-1e-12;});
    });
    result.single_attack+=has_attack;
    // Keep the full plan for the choice and its missing-mass bounds. Remove only
    // "no new attack" from a copy to measure shared support on actual attacks.
    auto attacks=plan;
    for (auto &c:attacks.candidates) c.branches.erase(std::remove_if(c.branches.begin(),c.branches.end(),
        [](const auto &b){return b.opponent.move==0;}),c.branches.end());
    bool any=false;
    s::MoveId alternate=0;
    std::optional<s::ResponseComparison> shared_attacks;
    std::optional<s::ResponseComparison> all_shared;
    s::MoveId all_alt=0;
    for (std::size_t i=0;i<attacks.candidates.size();++i) {
        for (std::size_t j=0;j<i;++j) {
            auto a=attacks.candidates[i].move, b=attacks.candidates[j].move;
            if (b==*plan.choice) std::swap(a,b);
            if (a==*plan.choice) {
                const auto full=s::compare_responses(plan,a,b);
                if (full && (!all_shared || full->opponent_mass>all_shared->opponent_mass)) {all_shared=full;all_alt=b;}
            }
            const auto pair=s::compare_responses(attacks,a,b);
            if (!pair) continue;
            any=true;
            if (a==*plan.choice && (!shared_attacks || pair->opponent_mass>shared_attacks->opponent_mass)) {
                shared_attacks=pair;alternate=b;
            }
        }
    }
    result.any_two+=any;
    if (all_shared) {
        ++result.any_shared;
        if (all_shared->opponent_mass>result.diagnostic_mass) {
            result.diagnostic_mass=all_shared->opponent_mass;
            Json bounds=Json::array(),branches=Json::array();
            for (const auto &c:plan.candidates) if (c.move==*plan.choice || c.move==all_alt) {
                bounds.push_back({{"canonical_mask",c.move},{"absolute_mask",replay_inputs::orient(c.move,w.facing)},
                    {"global_lower",c.result.lower},{"global_upper",c.result.upper},{"covered_mass",c.result.coverage}});
                for (const auto &b:c.branches) if (b.result.coverage>=1.-1e-12) {
                    auto data=forward.predict(w.state,c.move,b.opponent.move,min_matches);
                    branches.push_back({{"mask",c.move},{"attack",b.opponent.move},{"probability",b.opponent.probability},
                        {"support",data.matches},{"samples",data.samples},{"rep_ids",support.at({w.state,c.move,b.opponent.move})}});
                }
            }
            auto on_attack=s::compare_responses(attacks,*plan.choice,all_alt);
            result.shared_diagnostic={{"sha256",m.metadata.at("sha256")},{"round",w.round},{"tick",w.tick},
                {"defender_seat",1-m.metadata.at("seat").get<int>()},{"facing",w.facing},{"state",w.state},
                {"chosen",*plan.choice},{"alternative",all_alt},{"all_common_mass",all_shared->opponent_mass},
                {"conditional_lower_hp",all_shared->lower_margin*10000},{"conditional_upper_hp",all_shared->upper_margin*10000},
                {"common_nonempty_mass",on_attack ? on_attack->opponent_mass : 0.},{"candidate_bounds",bounds},{"supported_branches",branches}};
        }
    }
    if (!shared_attacks) {++result.no_common_attack;return;}
    ++result.issued;
    auto chosen=std::find_if(plan.candidates.begin(),plan.candidates.end(),[&](const auto &c){return c.move==*plan.choice;});
    result.chosen_mass+=chosen->result.coverage;result.attack_mass+=shared_attacks->opponent_mass;
    if (shared_attacks->opponent_mass<=result.highest_mass) return;
    result.highest_mass=shared_attacks->opponent_mass;
    const auto common=s::compare_responses(plan,*plan.choice,alternate).value();
    const auto second=std::find_if(plan.candidates.begin(),plan.candidates.end(),[&](const auto &c){return c.move==alternate;});
    Json branches=Json::array();
    for (std::size_t i=0;i<chosen->branches.size();++i) {
        const auto &b=chosen->branches[i], &other=second->branches[i];
        if (!b.opponent.move || b.result.coverage<1.-1e-12 || other.result.coverage<1.-1e-12) continue;
        Json evidence=Json::array();
        for (auto mask:{*plan.choice,alternate}) {
            const auto p=forward.predict(w.state,mask,b.opponent.move,min_matches);
            const auto &reps=support.at({w.state,mask,b.opponent.move});
            if (p.matches!=reps.size() || reps.count(m.metadata.at("sha256").get<std::string>())) throw std::runtime_error("REP overlap");
            double value=0.;for (const auto &o:p.outcomes) value+=o.probability*o.value;
            evidence.push_back({{"canonical_mask",mask},{"absolute_mask",replay_inputs::orient(mask,w.facing)},
                {"samples",p.samples},{"matches",p.matches},{"rep_ids",reps},{"mean_hp",value*10000}});
        }
        branches.push_back({{"attack",b.opponent.move},{"probability",b.opponent.probability},{"commands",evidence}});
    }
    Json candidates=Json::array();
    for (const auto &c:plan.candidates)candidates.push_back({{"mask",c.move},{"lower",c.result.lower},{"upper",c.result.upper},{"mass",c.result.coverage}});
    auto comparison=[](const auto &v){return Json{{"mass",v.opponent_mass},{"lower_hp",v.lower_margin*10000},{"upper_hp",v.upper_margin*10000}};};
    result.example={{"sha256",m.metadata.at("sha256")},{"player",m.metadata.at("player")},{"state",w.state},{"round",w.round},{"tick",w.tick},
        {"defender_seat",1-m.metadata.at("seat").get<int>()},{"facing",w.facing},{"chosen",*plan.choice},{"alternate",alternate},
        {"actual_attack",w.label.move},{"actual_attack_lead",w.lead},{"candidates",candidates},{"shared_nonempty",comparison(*shared_attacks)},
        {"all_shared_including_no_attack",comparison(common)},{"shared_attacks",branches}};
    if (w.physical) {
        result.example["actual_canonical_mask"]=w.physical->self_move;
        result.example["actual_absolute_mask"]=replay_inputs::orient(w.physical->self_move,w.facing);
        result.example["actual_hp"]=w.physical->value*10000;
    }
}

Json reference_commands(const std::vector<Match> &matches) {
    std::map<Joint,std::set<std::string>> joints;
    unsigned neutral=0,on_menu=0,nonempty=0;
    for (const auto &m:matches) if (m.metadata.at("split")=="reference") {
        for (const auto &w:m.windows) {
            neutral+=w.defender_neutral;
            if (!w.physical) continue;
            ++on_menu;
            const auto &t=*w.physical;
            if (!t.opponent_move) continue;
            ++nonempty;
            joints[{t.state,t.self_move,t.opponent_move}].insert(m.metadata.at("sha256").get<std::string>());
        }
    }
    std::map<std::pair<std::uint64_t,s::MoveId>,std::set<s::MoveId>> supported;
    unsigned replicated=0,max_matches=0;
    for (const auto &[joint,ids]:joints) {
        max_matches=std::max(max_matches,unsigned(ids.size()));
        if (ids.size()<min_matches) continue;
        ++replicated;
        const auto &[state,self,opp]=joint;
        supported[{state,opp}].insert(self);
    }
    unsigned paired=0;for (const auto &[key,menus]:supported) paired+=menus.size()>=2;
    return {{"neutral_windows",neutral},{"on_menu_constant_commands",on_menu},{"nonempty_first_attacks",nonempty},
        {"distinct_nonempty_state_command_attack",joints.size()},{"joint_with_two_or_more_reps",replicated},
        {"max_independent_reps_per_nonempty_joint",max_matches},{"state_attack_with_two_replicated_commands",paired}};
}

Json evaluate_early(const std::vector<Match> &matches,bool calibrate) {
    std::map<std::string,s::OpponentModel> models;
    std::map<std::string,Counts> frequencies;
    std::map<std::string,s::ForecastBlend> blends;
    s::EmpiricalForwardModel forward;
    std::map<Joint,std::set<std::string>> support;
    Json results=Json::array();
    for (const auto &m:matches) {
        const std::string player=m.metadata.at("player"), key=m.metadata.at("sha256");
        auto &model=models.try_emplace(player,s::OpponentKey{"hisoutensoku","1.10a-first-attack-16-active-v1",player}).first->second;
        auto &counts=frequencies[player];
        auto &blend=blends[player];
        Menu legal=m.legal;legal.insert(legal.begin(),0);
        std::vector<s::MoveProbability> frequency;
        double denominator=0.; for (auto move:legal) denominator+=1.+counts[move];
        for (auto move:legal) frequency.push_back({move,(1.+counts[move])/denominator});
        if (m.metadata.at("split")=="reference") {
            std::vector<s::ObservedMove> labels;
            std::vector<s::EmpiricalTransition> physical;
            std::vector<s::BlendObservation> component_scores;
            Menu recent;
            for (const auto &w:m.windows) {
                if (calibrate) {
                    if (w.label.sequence_start) recent.clear();
                    const auto p=model.predict(w.label.context,recent,legal);
                    const auto it=std::find_if(p.begin(),p.end(),[&](auto x){return x.move==w.label.move;});
                    const auto marginal=std::find_if(frequency.begin(),frequency.end(),[&](auto x){return x.move==w.label.move;});
                    if (it==p.end() || marginal==frequency.end()) throw std::runtime_error("Forecast omitted a measured label");
                    component_scores.push_back({it->probability,marginal->probability});
                    recent.push_back(w.label.move);if (recent.size()>2) recent.erase(recent.begin());
                }
                labels.push_back(w.label);
                if (w.physical) physical.push_back(*w.physical);
            }
            if (calibrate) blend.observe_match(key,true,component_scores);
            if (!model.commit_match(key,labels,true)) throw std::runtime_error("Duplicate early reference");
            for (const auto &label:labels) ++counts[label.move];
            if (!physical.empty()) {
                if (!forward.observe_match(key,true,physical)) throw std::runtime_error("Duplicate physical command evidence");
                for (const auto &t:physical)support[{t.state,t.self_move,t.opponent_move}].insert(key);
            }
            continue;
        }
        EarlyScore learned, baseline, calibrated;
        PhysicalScores physical;
        Menu recent;
        for (const auto &w:m.windows) {
            if (w.label.sequence_start) recent.clear();
            const auto p=model.predict(w.label.context,recent,legal);
            learned.add(p,w);
            baseline.add(frequency,w);
            if (calibrate) calibrated.add(blend.predict(legal,p,frequency),w);
            score_physical(physical,forward,support,m,w,legal,p);
            // This label becomes observable at or before the following query.
            recent.push_back(w.label.move);
            if (recent.size()>2) recent.erase(recent.begin());
        }
        results.push_back({{"player",player},{"sha256",key},{"when",m.metadata.at("when")},{"prior_player_matches",model.match_count()},
            {"legal_including_no_attack",legal.size()},{"censored",m.censored},{"model",learned.json()},{"frequency",baseline.json()},
            {"executable_commands",physical.json()}});
        if (calibrate) {
            results.back()["calibrated"]=calibrated.json();
            results.back()["context_weight"]=blend.context_weight();
            results.back()["calibration_reference_matches"]=blend.match_count();
            if (blend.match_count()!=model.match_count()) throw std::runtime_error("Calibration leakage or missing reference");
        }
    }
    return results;
}
struct CounterScores {
    unsigned queries{}, no_support{}, no_overlap{}, issued{}, factual{}, agreed{}, outcomes{};
    double coverage_sum{}, absolute_error{}, baseline_error{};
    Json best=nullptr;
    double best_mass=-1.;
    Json json() const {return {{"queries",queries},{"no_supported_choice",no_support},{"no_common_support",no_overlap},
        {"issued",issued},{"chosen_mass_sum",coverage_sum},{"observed_windows",outcomes},
        {"factual_pairs_supported",factual},{"actual_response_equal_to_choice",agreed},{"factual_absolute_error_sum",absolute_error},
        {"zero_change_absolute_error_sum",baseline_error},{"example",best}};}
};
const s::CounterCandidate &candidate(const s::CounterPlan &p,s::MoveId m) {
    return *std::find_if(p.candidates.begin(),p.candidates.end(),[&](const auto &c){return c.move==m;});
}
void score_counter(CounterScores &out,const s::EmpiricalForwardModel &forward,
                   const std::map<Joint,std::set<std::string>> &ids,const Match &match,const Decision &e,
                   std::uint64_t state,const std::vector<s::MoveProbability> &forecast) {
    ++out.queries;
    if (e.transition) {
        ++out.outcomes;
        const auto &t=*e.transition;
        const auto known=forward.predict(state,t.self_move,t.opponent_move,min_matches);
        if (!known.outcomes.empty()) {
            double value=0.; for (const auto &o:known.outcomes) value+=o.probability*o.value;
            ++out.factual; out.absolute_error+=std::abs(value-t.value); out.baseline_error+=std::abs(t.value);
        }
    }
    const auto plan=s::plan_counters(state,[](auto){return responses;},[&](auto){return match.legal;},
        [&](auto,const auto &){return forecast;},[&](auto at,auto ours,auto theirs){
            return forward.predict(at,ours,theirs,min_matches).outcomes;
        },s::SearchLimits{1,4096,0,0.});
    if (!plan.choice) {++out.no_support; return;}
    const auto &chosen=candidate(plan,*plan.choice);
    double best_overlap=0.;
    s::MoveId alternate=0, branch=0;
    for (const auto &other:plan.candidates) {
        if (other.move==chosen.move) continue;
        double overlap=0., highest=0.; s::MoveId shared=0;
        for (std::size_t i=0;i<chosen.branches.size();++i) {
            const auto &b=chosen.branches[i], &c=other.branches[i];
            if (b.opponent.move!=c.opponent.move) throw std::runtime_error("Planner branch mismatch");
            if (b.result.coverage>0 && c.result.coverage>0) {
                overlap+=b.opponent.probability;
                if (b.opponent.probability>highest) {highest=b.opponent.probability;shared=b.opponent.move;}
            }
        }
        if (overlap>best_overlap) {best_overlap=overlap;alternate=other.move;branch=shared;}
    }
    if (!(best_overlap>0)) {++out.no_overlap; return;}
    ++out.issued; out.coverage_sum+=chosen.result.coverage;
    if (e.transition && e.transition->self_move==chosen.move) ++out.agreed;
    if (best_overlap<=out.best_mass) return;
    out.best_mass=best_overlap;
    Json candidates=Json::array();
    for (const auto &c:plan.candidates) candidates.push_back({{"move",c.move},{"lower",c.result.lower},
        {"upper",c.result.upper},{"mass",c.result.coverage}});
    Json proof=Json::array();
    for (auto move:{chosen.move,alternate}) {
        const auto data=forward.predict(state,move,branch,min_matches);
        const auto &support=ids.at({state,move,branch});
        if (data.matches!=support.size() || support.count(match.metadata.at("sha256").get<std::string>()))
            throw std::runtime_error("Independent match support mismatch");
        double v=0.;for (const auto &o:data.outcomes)v+=o.probability*o.value;
        proof.push_back({{"response",move},{"matches",data.matches},{"samples",data.samples},{"mean_value",v},{"rep_ids",support}});
    }
    out.best={{"sha256",match.metadata.at("sha256")},{"player",match.metadata.at("player")},{"round",e.round},
        {"tick",e.tick},{"state",state},{"choice",chosen.move},{"common_mass",best_overlap},{"shared_attack",branch},
        {"chosen_coverage",chosen.result.coverage},{"actual_attack",e.observed.move},{"candidates",candidates},{"common_evidence",proof}};
    auto ranked=forecast;
    std::sort(ranked.begin(),ranked.end(),[](auto a,auto b){
        return a.probability==b.probability ? a.move<b.move : a.probability>b.probability;
    });
    for (std::size_t i=0;i<std::min<std::size_t>(5,ranked.size());++i)
        out.best["prediction_top5"].push_back({{"move",ranked[i].move},{"probability",ranked[i].probability}});
    if (e.transition) {out.best["actual_response"]=e.transition->self_move;out.best["observed_value"]=e.transition->value;}
}

Json evaluate(const std::vector<Match> &matches,bool fixed,const fs::path &profiles={}) {
    std::map<std::string,s::OpponentModel> models;
    std::map<std::string,Counts> frequencies;
    std::map<std::string,std::string> last_reference;
    std::map<Joint,std::set<std::string>> support;
    s::EmpiricalForwardModel forward;
    Json results=Json::array();
    for (const auto &m:matches) {
        const std::string player=m.metadata.at("player"), key=m.metadata.at("sha256");
        const s::OpponentKey identity{"hisoutensoku","1.10a-observed-attack-v1",player};
        auto &model=models.try_emplace(player,identity).first->second;
        const bool score=!fixed || m.metadata.at("split")=="holdout";
        const bool commit=!fixed || m.metadata.at("split")=="reference";
        std::optional<s::OpponentModel> restored;
        if (fixed && score && !profiles.empty() && model.match_count()) {
            const auto directory=profiles/fs::u8path(player)/last_reference.at(player);
            model.save(directory);
            restored.emplace(s::OpponentModel::load(directory,identity));
            if (restored->match_count()!=model.match_count()) throw std::runtime_error("Restored match count differs");
        }
        auto &counts=frequencies[player];
        std::vector<s::MoveProbability> frequency,uniform;
        double sum=0.;for (auto move:m.legal)sum+=1.+counts[move];
        for (auto move:m.legal) {
            frequency.push_back({move,(1.+counts[move])/sum});
            uniform.push_back({move,1./m.legal.size()});
        }
        Menu recent;
        Score learned,raw,cold;
        CounterScores counters;
        std::vector<s::ObservedMove> observations;
        std::vector<s::EmpiricalTransition> transitions;
        for (std::size_t i=0;i<m.events.size();++i) {
            const auto &e=m.events[i];
            if (e.observed.sequence_start) recent.clear();
            if (score) {
                const auto p=model.predict(e.observed.context,recent,m.legal);
                if (restored) {
                    const auto disk=restored->predict(e.observed.context,recent,m.legal);
                    if (disk.size()!=p.size() || !std::equal(p.begin(),p.end(),disk.begin(),[](auto a,auto b){
                        return a.move==b.move && a.probability==b.probability;
                    })) throw std::runtime_error("Reloaded forecast differs from chronological in-memory model");
                }
                learned.add(p,e.observed.move); raw.add(frequency,e.observed.move); cold.add(uniform,e.observed.move);
                if (e.counter_query) score_counter(counters,forward,support,m,e,e.state,p);
            }
            recent.push_back(e.observed.move);
            if (recent.size()>2) recent.erase(recent.begin());
            observations.push_back(e.observed);
            if (e.transition) transitions.push_back(*e.transition);
        }
        if (score) results.push_back({{"player",player},{"sha256",key},{"when",m.metadata.at("when")},{"split",m.metadata.at("split")},
            {"prior_player_matches",model.match_count()},{"prior_forward_matches",forward.match_count()},{"legal_moves",m.legal.size()},
            {"model",learned.json()},{"frequency",raw.json()},{"uniform",cold.json()},{"counter",counters.json()},
            {"reloaded_forecasts_compared",restored ? observations.size() : 0},
            {"ambiguous_same_id_resets",m.same_id_resets},{"late_changes_excluded",m.late_ids},{"continuity_breaks",m.broken_steps}});
        if (commit) {
            if (!model.commit_match(key,observations,true)) throw std::runtime_error("Duplicate opponent match");
            last_reference[player]=key;
            for (const auto &o:observations) ++counts[o.move];
            if (!transitions.empty()) {
                if (!forward.observe_match(key,true,transitions)) throw std::runtime_error("Duplicate forward match");
                for (const auto &t:transitions) support[{t.state,t.self_move,t.opponent_move}].insert(key);
            }
        }
    }
    return results;
}
#include "opponent_replay_payoff.hpp"

int main(int argc,char **argv) try {
    const bool payoff_mode=argc>1 && std::string(argv[1])=="--payoff";
    if ((argc!=3 && argc!=4) || (payoff_mode && argc!=4))
        throw std::runtime_error("usage: fightlab-opponent-replay-check [--payoff] inputs.json results.json | inputs.json results.json profile-directory");
    const auto args=Json::parse(std::ifstream(fs::u8path(argv[payoff_mode ? 2 : 1])));
    std::vector<Match> matches;
    std::set<std::string> keys; std::string previous;
    for (const auto &game:args.at("games")) {
        const std::string key=game.at("sha256"), time=game.at("when");
        const auto order_time=payoff_mode ? time.substr(0,16) : time;
        if (!keys.insert(key).second || previous>order_time) throw std::runtime_error("Repeated or nonchronological REP");
        previous=order_time;matches.push_back(read_match(game,args.at("role_moves"),payoff_mode));
    }
    if (payoff_mode) {
        // REP filenames can have minute precision. Score every holdout in a
        // recorded minute before committing any reference from that minute.
        for (auto first=matches.begin(); first!=matches.end();) {
            const auto minute=first->metadata.at("when").get_ref<const std::string&>().substr(0,16);
            const auto end=std::find_if(first+1,matches.end(),[&](const Match& m) {
                return m.metadata.at("when").get_ref<const std::string&>().compare(0,16,minute)!=0;
            });
            std::stable_partition(first,end,[](const Match& m) {return m.metadata.at("split")!="reference";});
            first=end;
        }
        const auto report=exchange_value::evaluate(matches);
        std::ofstream out(fs::u8path(argv[3]));
        out<<report.dump(2)<<'\n';
        if (!out) throw std::runtime_error("Cannot write exchange value evaluation");
        std::cout<<matches.size()<<" complete matches evaluated for 16-frame exchange value\n";
        return 0;
    }
    Json result={{"response_ticks",response_ticks},{"value_ticks",outcome_ticks},{"minimum_distinct_matches",min_matches},
        {"fixed_holdout",evaluate(matches,true,argc==4 ? fs::u8path(argv[3]) : fs::path{})},{"walk_forward",evaluate(matches,false)},
        {"early_window_ticks",early_ticks},{"early_fixed_holdout",evaluate_early(matches,args.value("cohort",std::string{})=="confirmation")},
        {"physical_reference_inventory",reference_commands(matches)}};
    for (const auto &m:matches) result["original_input_alignment"].push_back({{"sha256",m.metadata.at("sha256")},
        {"player",m.metadata.at("player")},{"known_seat",m.metadata.at("seat")},{"rows",m.metadata.at("rows")},{"segments",m.aligned_segments}});
    std::ofstream out(fs::u8path(argv[2]));out<<result.dump(2)<<'\n';
    if (!out) throw std::runtime_error("Cannot write replay evaluation");
    std::cout<<matches.size()<<" verified complete matches, "<<result.at("fixed_holdout").size()<<" fixed held-out matches\n";
    return 0;
} catch(const std::exception &e) {std::cerr<<e.what()<<'\n';return 1;}
