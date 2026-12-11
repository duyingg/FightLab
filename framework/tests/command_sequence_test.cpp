#include "strategy/command_sequence.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace s = fightlab::strategy;
using Sequence = s::CommandSequence;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
const s::SequenceCandidate& find(const s::SequenceMenu& menu, const Sequence& sequence) {
    for (const auto& candidate : menu.candidates) if (candidate.commands == sequence) return candidate;
    throw std::runtime_error("missing complete command sequence");
}
template<class F> void invalid(F operation) {
    try { operation(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid model input accepted");
}

void weighted_proposals_and_original_command() {
    s::CommandSequenceModel model(4,4.,2);
    const s::CommandSituation near{1,2,{7}};
    const Sequence held(4,7), tap{7,9,0,7}, original{7,0,17,0};
    auto first = model.freeze();
    auto cold = first->propose(near,original,2);
    require(cold.candidates.size()==2 && cold.behavioral().commands==held &&
            cold.by_value().commands==original && find(cold,original).incumbent,"cold start or incumbent");
    std::vector<s::SequenceObservation> long_game(12,{near,tap,.6});
    require(!model.observe_match("partial",false,long_game),"incomplete match counted");
    model.observe_match("long",true,long_game);
    model.observe_match("short",true,{{near,held,-.3}});
    auto two = model.freeze();
    // Two levels apply here. At each level the two complete matches are
    // equally weighted despite their 12:1 window counts.
    auto menu = two->propose(near,original,0);
    require(std::abs(find(menu,tap).probability-5./18.)<1e-12,"long match dominated distribution");
    require(std::abs(menu.covered_probability-1.)<1e-12 && find(menu,tap).matches==1 &&
            find(menu,tap).samples==12 && !find(menu,tap).advantage,"wrong support or fabricated value");
    require(two==model.freeze() && first->match_count()==0 && two->match_count()==2,"snapshot changed in place");
    require(!model.observe_match("long",true,long_game),"duplicate match counted");
    auto conflict=long_game;
    conflict[0].commands=held;
    invalid([&]{model.observe_match("long",true,conflict);});
    require(two==model.freeze(),"rejected match changed revision");
    const auto restricted=two->propose(near,original,2,[&](const Sequence& x){return x!=held;});
    require(restricted.candidates.size()==2 && std::abs(restricted.covered_probability-5./18.)<1e-12,
            "illegal or discarded probability was reassigned");
    require(two->propose(near,original,1).behavioral().commands==original,"one slot dropped incumbent");
    invalid([&]{two->propose(near,original,2,[](const Sequence&){return false;});});
}

void observe_timing_then_rank_at_common_support() {
    s::CommandSequenceModel model(4,4.,2);
    const s::CommandSituation moving{12,44,{0,0,0,0,1,3,5,7}}, stationary{12,44,{7,7,7,7,7,7,7,7}};
    const Sequence hold(4,7), counter{7,9,0,7}, other{7,9,7,0};
    for (int i=0;i<5;++i) model.observe_match(std::to_string(i),true,
        {{moving,counter,.8},{moving,hold,.1},{stationary,other,.5},{stationary,hold,.4}});
    const auto frozen=model.freeze();
    auto near=frozen->propose(moving,hold,4);
    auto still=frozen->propose(stationary,hold,4);
    require(find(near,counter).probability>find(near,other).probability &&
            find(still,other).probability>find(still,counter).probability,"history failed to change ranking");
    const auto& best=near.by_value();
    require(best.commands==counter && best.value_level==5 && best.value_matches==5 &&
            best.incumbent_value_matches==5 && std::abs(*best.advantage-.7*5./9.)<1e-12,
            "value choice must compare two complete sequences in the same supported context");
    const auto no_original_evidence=frozen->propose(moving,Sequence{2,4,8,16},3);
    require(no_original_evidence.by_value().incumbent,"unscored original should not be overruled by a value estimate");
    const auto narrow=frozen->propose(moving,hold,2);
    require(narrow.candidates.size()==2 && find(narrow,counter).commands==counter,"top four-frame sequence lost");
    auto bad=std::vector<s::SequenceObservation>{{moving,counter,.1},{stationary,hold,std::numeric_limits<double>::quiet_NaN()}};
    invalid([&]{model.observe_match("bad",true,bad);});
    invalid([&]{model.observe_match("bad",true,{{moving,{2},.1}});});
    require(frozen==model.freeze(),"partial invalid batch entered the bank");
    model.observe_match("bad",true,{{moving,hold,std::nullopt}});
    require(frozen->match_count()==5 && model.freeze()->match_count()==6,"old snapshot held a writer");
}

void exact_top_k_and_deployed_model() {
    const std::string schema="fixture:physical:4:trade16";
    s::CommandSequenceModel model(4,4.,2,schema);
    const s::CommandSituation target{1,3,{0,1,2,3,4,5,6,7}};
    const Sequence incumbent{17,0,9,0};
    for (unsigned game=0;game<18;++game) {
        std::vector<s::SequenceObservation> rows;
        for (unsigned i=0;i<128;++i) {
            auto context=target;
            context.coarse=(i%5==1) ? 16 : 1;
            context.detail=(i%7==2) ? 21 : 3;
            if (i%4==1) context.recent[4]=9;
            if (i%3==1) context.recent[1]=19;
            rows.push_back({context,{7,(i+game)%11,i%8,i%3},(int(i%5)-2)*.125});
        }
        rows.push_back({target,incumbent,0.});
        model.observe_match(std::to_string(game),true,rows);
    }
    const auto current=model.freeze();
    std::ostringstream encoded(std::ios::binary);
    current->write(encoded);
    auto bytes=encoded.str();
    std::istringstream input(bytes,std::ios::binary);
    const auto restored=s::CommandSequenceModel::Snapshot::read(input,schema);
    require(restored->match_count()==18 && restored->horizon()==4 && restored->schema()==schema,"checkpoint contract");
    const auto legal=[](const Sequence& commands){return commands[1]!=3;};
    const auto all=current->propose(target,incumbent,0,legal);
    const auto disk=restored->propose(target,incumbent,0,legal);
    require(all.candidates.size()==disk.candidates.size() && all.covered_probability==disk.covered_probability,
            "checkpoint changed legal coverage");
    for (std::size_t i=0;i<all.candidates.size();++i) {
        const auto& a=all.candidates[i];
        const auto& b=disk.candidates[i];
        require(a.commands==b.commands && a.probability==b.probability && a.advantage==b.advantage &&
                a.samples==b.samples && a.matches==b.matches && a.value_level==b.value_level,
                "checkpoint changed a complete proposal or its evidence");
    }
    for (unsigned n=1;n<=12;++n) {
        const auto limited=restored->propose(target,incumbent,n,legal);
        require(limited.candidates.size()==n && find(limited,incumbent).incumbent,"limited menu lost incumbent");
        unsigned examined=0;
        for (const auto& word : all.candidates) {
            if (word.incumbent || examined==n-1) continue;
            require(find(limited,word.commands).probability==word.probability,"limited and exhaustive ranks differ");
            ++examined;
        }
    }
    unsigned checkpoints=0;
    auto cooperative=current->propose(target,incumbent,0,legal,[&]{++checkpoints;});
    require(checkpoints>2 && cooperative.candidates.size()==all.candidates.size(),"large menu didn't yield");
    auto reject=[&](const std::string& damaged, const std::string& expected){
        std::istringstream stream(damaged,std::ios::binary);
        try { (void)s::CommandSequenceModel::Snapshot::read(stream,expected); }
        catch (const std::exception&) {return;}
        throw std::runtime_error("incompatible or damaged snapshot accepted");
    };
    reject(bytes,"wrong context");
    reject(bytes.substr(0,bytes.size()-1),schema);
    reject(bytes+"extra",schema);
    bytes[bytes.size()/2]^=1;
    reject(bytes,schema);
}

int main() try {
    weighted_proposals_and_original_command();
    observe_timing_then_rank_at_common_support();
    exact_top_k_and_deployed_model();
    std::cout<<"Command sequence contracts passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
