// Exercise the public sequence search on verified original-engine branch
// outcomes. These are post-replay labels, evaluated under a fixed rival tape.
#include "strategy/sequence_search.hpp"
#include "opponent_replay_inputs.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

namespace fs=std::filesystem;
namespace s=fightlab::strategy;
using Json=nlohmann::json;
using Sequence=s::CommandSequence;
using Anchor=std::tuple<std::string,unsigned,unsigned,unsigned>;

namespace {
void require(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}
Json load(const fs::path& path) {
    std::ifstream stream(path);
    if (!stream) throw std::runtime_error("Cannot open "+path.u8string());
    return Json::parse(stream);
}
struct Totals {
    unsigned anchors{},evaluations{},replaced{},preserved{};
    long long extra_hp{};
    Json json() const {
        return {{"anchors",anchors},{"joint_evaluations",evaluations},{"strict_improvements",replaced},
                {"original_preserved",preserved},{"hp_above_hold",extra_hp}};
    }
};

void deployed_signature(const fs::path& plans,const fs::path& metadata,const fs::path& binary,const fs::path& target) {
    std::ifstream input(binary,std::ios::binary);
    const auto meta=load(metadata);
    const auto snapshot=s::CommandSequenceModel::Snapshot::read(input,meta.at("schema").get<std::string>());
    require(snapshot->match_count()==meta.at("reference_matches") && snapshot->horizon()==4,"incorrect deployed model");
    const auto frozen=load(plans);
    std::ofstream output(target);
    for (const auto& [group,roster] : frozen.at("groups").items()) {
        for (const auto& q : roster.at("queries")) {
            if (!q.at("selected").get<bool>()) continue;
            s::CommandSituation state{q.at("coarse"),q.at("detail"),q.at("history_canonical").get<Sequence>()};
            Sequence hold(4,state.recent.back());
            const auto menu=snapshot->propose(state,hold,4,[](const Sequence& commands) {
                return std::all_of(commands.begin(),commands.end(),[](auto c){return replay_inputs::Controller::legal(c);});
            });
            Json words=Json::array();
            for (const auto& c : menu.candidates) {
                Json margin=nullptr;
                if (c.advantage) margin=*c.advantage;
                words.push_back({c.commands,c.probability,c.incumbent,c.matches,c.samples,c.support_level,
                                 margin,c.value_matches,c.incumbent_value_matches,c.value_level});
            }
            output<<Json({group,q.at("sha256"),q.at("source_raw_anchor"),menu.covered_probability,words}).dump()<<'\n';
        }
    }
    if (!output) throw std::runtime_error("cannot write deployed candidate signatures");
}

void verify(const Json& query,const Json& point,unsigned horizon,Totals& totals) {
    const auto& observed=point.at("horizons").at(std::to_string(horizon));
    require(observed.at("failures").empty(),"incomplete original-engine comparisons");
    const auto hold=query.at("hold").get<Sequence>();
    const auto top=query.at("top4").get<std::vector<Sequence>>();
    std::map<Sequence,int> values;
    auto note=[&](const Sequence& command,const Json& utility) {
        const double hp=utility.get<double>();
        require(std::isfinite(hp) && std::trunc(hp)==hp && std::abs(hp)<=10000.,"invalid original HP exchange");
        const auto [it,fresh]=values.emplace(command,static_cast<int>(hp));
        require(fresh || it->second==hp,"same command has different returns at one origin");
    };
    for (const auto& [name,rec] : observed.at("comparisons").items()) {
        if (name.rfind("hold/",0)!=0) continue;
        const auto& edit=rec.at("intervention");
        const auto ids=rec.at("execution_ids").get<std::vector<std::string>>();
        require(rec.at("source_complete")==true && rec.at("source_id")==point.at("source") &&
                rec.at("match_id")==point.at("source") && rec.at("runtime_id")==point.at("runtime_id") &&
                edit.at("horizon")==horizon && edit.at("round_id")==query.at("round") &&
                point.at("anchor").at("tick")==query.at("tick") && edit.at("seat")==query.at("defender_seat") &&
                rec.at("prefix_sha256")==observed.at("factual").at("prefix_sha256") &&
                ids.size()==6 && std::set<std::string>(ids.begin(),ids.end()).size()==6,
                "misbound measured command");
        const auto baseline=edit.at("baseline_inputs").get<Sequence>();
        require(baseline==hold,"the common incumbent differs from the frozen current command");
        note(baseline,rec.at("baseline_value"));
        note(edit.at("candidate_inputs").get<Sequence>(),rec.at("candidate_value"));
    }
    require(values.size()==top.size() && values.count(hold),"incomplete evidence for the frozen menu");
    s::SequenceMenu frozen;
    for (const auto& command : top) {
        require(values.count(command),"unmeasured command in frozen menu");
        s::SequenceCandidate candidate;
        candidate.commands=command;
        candidate.incumbent=command==hold;
        frozen.candidates.push_back(std::move(candidate));
    }
    auto menu=std::make_shared<const s::SequenceMenu>(std::move(frozen));
    unsigned evaluated=0;
    const auto search=s::plan_sequence_counters(0,menu,hold,[](const auto& m,int){return m;},
        [](int){return std::vector<s::MoveId>{0};}, // The same recorded opponent input sequence throughout.
        [](int,const auto&){return std::vector<s::MoveProbability>{{0,1.0}};},
        [&](int,const Sequence& command,s::MoveId) {
            ++evaluated;
            return std::vector<s::ForwardOutcome<int>>{{1,1.,values.at(command)/10000.,true}};
        },[&](const Sequence& command){return values.count(command)!=0;},s::SearchLimits{1,top.size(),0,0.});
    const int best=std::max_element(values.begin(),values.end(),
        [](const auto& a,const auto& b){return a.second<b.second;})->second;
    const int gain=best-values.at(hold);
    require(search.depth==1 && evaluated==values.size() && values.at(search.commands)==best &&
            search.replaced==(gain>0) && (gain>0 || search.commands==hold),"search lost a measured improvement or overrode a tie");
    ++totals.anchors;
    totals.evaluations+=evaluated;
    totals.extra_hp+=gain;
    if (search.replaced) ++totals.replaced; else ++totals.preserved;
}
}

int main(int argc,char** argv) try {
    if (argc==6 && std::string(argv[1])=="--deployed-signature") {
        deployed_signature(fs::u8path(argv[2]),fs::u8path(argv[3]),fs::u8path(argv[4]),fs::u8path(argv[5]));
        return 0;
    }
    if (argc!=4) throw std::runtime_error("usage: fightlab-sequence-branch-plan-check plans.json outcomes-directory receipt.json");
    const auto frozen=load(fs::u8path(argv[1]));
    std::map<Anchor,Json> points;
    for (const auto& file : fs::directory_iterator(fs::u8path(argv[2]))) {
        if (!file.is_regular_file() || file.path().extension()!=".json") continue;
        auto p=load(file.path());
        const auto& a=p.at("anchor");
        const Anchor key{p.at("source"),a.at("round"),a.at("raw_held_pair"),a.at("defender_seat")};
        require(points.emplace(key,std::move(p)).second,"duplicate engine anchor");
    }
    Json receipt={{"fixed_opponent_tape",true},{"post_replay_oracle",true}};
    for (const auto& [group,roster] : frozen.at("groups").items()) {
        std::map<unsigned,Totals> totals;
        for (const auto& q : roster.at("queries")) {
            if (!q.at("selected").get<bool>()) continue;
            const auto& p=points.at(Anchor{q.at("sha256"),q.at("round"),q.at("source_raw_anchor"),q.at("defender_seat")});
            for (unsigned horizon : {16,32,64}) verify(q,p,horizon,totals[horizon]);
        }
        for (const auto& [horizon,observed] : totals)
            receipt["groups"][group][std::to_string(horizon)]=observed.json();
    }
    std::ofstream output(fs::u8path(argv[3]));
    output<<receipt.dump(2)<<'\n';
    if (!output) throw std::runtime_error("cannot write public plan verification");
    std::cout<<receipt.dump()<<'\n';
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
