#include "battle_game_policy.hpp"
#include <map>
#include <numeric>
#include <tuple>

namespace fightlab::strategy {
namespace {
std::uint64_t mix(std::uint64_t x){
    x=(x^(x>>30))*0xbf58476d1ce4e5b9ULL;
    x=(x^(x>>27))*0x94d049bb133111ebULL;
    return x^(x>>31);
}
void weights(const std::vector<double>& regrets,std::vector<double>& p){
    const double sum=std::accumulate(regrets.begin(),regrets.end(),0.);
    for(std::size_t i=0;i<p.size();++i)p[i]=sum>0.?regrets[i]/sum:1./p.size();
}
}
std::uint64_t battle_draw_seed(std::uint64_t match,std::uint64_t round,std::uint64_t tick){
    return mix(mix(match+0x9e3779b97f4a7c15ULL)^mix(round+1)^mix(tick+2));
}
BattleStrategy battle_objectives(const BattlePercept& p,double error){
    const bool hp_known=battle_knows(p.self_known&p.foe_known,BattleField::hp);
    const double lead=hp_known?std::clamp(p.self_hp-p.foe_hp,-1.,1.):0.;
    const auto resource=battle_knows(p.self_known,BattleField::resource)?p.self_resource:.5;
    const double danger=std::clamp(error,0.,1.);
    return {.35+.20*lead, .20+.35*danger+.10*lead, .04+.08*(1.-resource),
            .035*(.5+.5*(hp_known?p.self_hp:.5)),.0125+.0125*danger};
}
bool operator==(const BattleStrategy& a,const BattleStrategy& b) noexcept {
    return std::tie(a.downside,a.robustness,a.resource_value,a.information_value,a.disclosure_cost)==
           std::tie(b.downside,b.robustness,b.resource_value,b.information_value,b.disclosure_cost);
}
void BattleStrategyController::reset() noexcept {previous_.reset();state_={};tick_=round_=0;}
const BattleStrategicState& BattleStrategyController::observe(const BattlePercept& p,std::uint64_t round,
        std::uint64_t tick,unsigned window,double error,bool emergency){
    if(!window || !std::isfinite(error))throw std::invalid_argument("invalid strategic observation");
    if(previous_ && round==round_ && tick==tick_)return state_;
    const bool continuous=previous_ && round==round_ && tick>tick_;
    if(!continuous)reset();
    const double elapsed=continuous?static_cast<double>(tick-tick_):window;
    const double alpha=1.-std::exp(-elapsed/(12.*window));
    auto smooth=[&](double& old,double sample){old+=alpha*(sample-old);};
    if(continuous){
        if(auto exchange=measured_battle_exchange(*previous_,p))smooth(state_.health_trend,*exchange*window/elapsed);
        if(battle_knows(p.self_known&previous_->self_known,BattleField::resource))
            smooth(state_.resource_trend,(p.self_resource-previous_->self_resource)*window/elapsed);
        smooth(state_.decision_interval,elapsed);
    }else state_.decision_interval=elapsed;
    auto target=battle_objectives(p,error);
    // Allocate resources against the recent exchange rate over several future decisions.
    target.resource_value=std::clamp(target.resource_value-2.*state_.resource_trend,0.,.5);
    target.robustness=std::clamp(target.robustness-2.*state_.health_trend,0.,1.);
    target.information_value*=std::clamp(state_.decision_interval/window,.25,1.);
    if(continuous && !emergency){
        const auto& old=state_.objectives;
        auto adjust=[&](double before,double now){return before+alpha*(now-before);};
        target={adjust(old.downside,target.downside),adjust(old.robustness,target.robustness),
                adjust(old.resource_value,target.resource_value),adjust(old.information_value,target.information_value),
                adjust(old.disclosure_cost,target.disclosure_cost)};
    }
    state_.objectives=target;++state_.observations;previous_=p;round_=round;tick_=tick;return state_;
}
BattleGamePolicy solve_battle_game(const std::vector<BattleGameAction>& actions,MoveId incumbent,
        const BattleStrategy& goals,const std::vector<MoveId>& recent,std::uint64_t seed,
        const std::function<void()>& check){
    BattleGamePolicy result;result.choice=incumbent;result.objectives=goals;
    std::size_t work=0;
    auto checkpoint=[&]{if(check && (++work&63u)==0)check();};
    // Columns are replies assigned probability by at least one candidate. Missing joint evidence
    // retains the worst legal utility in the adversarial component.
    std::map<MoveId,std::size_t> columns;
    for(const auto& action:actions){
        for(const auto& p:action.response.replies){
            checkpoint();
            if(p.probability>0. || action.response.planning_only_mass>0.)columns.try_emplace(p.move,columns.size());
        }
        for(const auto& p:action.payoffs){
            checkpoint();if(p.probability>0.)columns.try_emplace(p.reply,columns.size());
        }
    }
    if(columns.empty())return result;
    std::vector<std::vector<double>> matrix;
    std::vector<bool> robust_without_baseline;
    bool incumbent_supported=false;
    for(const auto& action:actions){
        if(check)check();
        std::vector<double> row(columns.size(),-1.);
        double expected=0.,mass=0.,coverage=0.;bool nonnegative_lower=true;
        for(const auto& p:action.payoffs){
            checkpoint();
            if(p.probability<=0.)continue;
            const double utility=(p.lower+p.upper)*.5-goals.downside*(p.upper-p.lower)*.5;
            expected+=p.probability*utility;mass+=p.probability;
            coverage+=p.probability*p.coverage*std::clamp(1.-(p.upper-p.lower)*.5,0.,1.);
            row[columns.at(p.reply)]=utility;
            nonnegative_lower=nonnegative_lower && p.coverage>=1.-1e-10 && p.lower>=0.;
        }
        if(coverage<=0.)continue;
        expected-=goals.downside*std::max(0.,1.-mass);
        const auto count=std::count(recent.begin(),recent.end(),action.command);
        const double frequency=recent.empty()?0.:static_cast<double>(count)/recent.size();
        const double incentive=goals.information_value*action.response.information_gain
                              -goals.disclosure_cost*frequency;
        const double worst=*std::min_element(row.begin(),row.end());
        const double robust=goals.robustness+(1.-goals.robustness)*action.response.planning_only_mass;
        for(auto& cell:row){checkpoint();cell=(1.-robust)*expected+robust*cell+incentive;}
        result.mixture.push_back({action.command,0.,expected,worst,coverage});
        matrix.push_back(std::move(row));
        incumbent_supported|=action.command==incumbent;
        robust_without_baseline.push_back(nonnegative_lower && worst>=0. && mass>=1.-1e-10);
    }
    if(matrix.empty())return result;
    // Strict dominance is independent of the opponent's mixed strategy.
    std::vector<std::size_t> viable;
    for(std::size_t i=0;i<matrix.size();++i){
        if(!incumbent_supported && !robust_without_baseline[i])continue;
        bool dominated=false;
        for(std::size_t j=0;j<matrix.size() && !dominated;++j){
            if(i==j || (!incumbent_supported && !robust_without_baseline[j]))continue;
            bool better=false,never_worse=true;
            for(std::size_t k=0;k<columns.size();++k){
                checkpoint();
                better|=matrix[j][k]>matrix[i][k]+1e-12;
                never_worse&=matrix[j][k]+1e-12>=matrix[i][k];
            }
            dominated=better && never_worse;
        }
        if(!dominated)viable.push_back(i);
    }
    if(viable.empty()){result.mixture.clear();return result;}
    if(viable.size()==1){
        auto& only=result.mixture[viable.front()];only.probability=1.;result.choice=only.command;
        return result;
    }
    const auto n=viable.size(),m=columns.size();
    std::vector<double> ours(n),theirs(m),our_regrets(n),their_regrets(m),row_value(n),col_value(m),average(n);
    constexpr unsigned iterations=48;
    for(unsigned t=1;t<=iterations;++t){
        if(check)check();
        weights(our_regrets,ours);weights(their_regrets,theirs);
        std::fill(row_value.begin(),row_value.end(),0.);std::fill(col_value.begin(),col_value.end(),0.);
        for(std::size_t i=0;i<n;++i)for(std::size_t j=0;j<m;++j){
            checkpoint();
            const auto v=matrix[viable[i]][j];row_value[i]+=theirs[j]*v;col_value[j]+=ours[i]*v;
        }
        const double mean=std::inner_product(ours.begin(),ours.end(),row_value.begin(),0.);
        for(std::size_t i=0;i<n;++i){
            our_regrets[i]=std::max(0.,our_regrets[i]+row_value[i]-mean);
            average[i]+=t*ours[i];
        }
        for(std::size_t j=0;j<m;++j)their_regrets[j]=std::max(0.,their_regrets[j]+mean-col_value[j]);
    }
    double draw=static_cast<double>(mix(seed+0x9e3779b97f4a7c15ULL)>>11)*0x1.0p-53;
    const double total=std::accumulate(average.begin(),average.end(),0.);
    result.choice=result.mixture[viable.back()].command;
    bool picked=false;
    for(std::size_t i=0;i<n;++i){
        auto& w=result.mixture[viable[i]];w.probability=average[i]/total;
        if(!picked && draw<w.probability){result.choice=w.command;picked=true;}
        draw-=w.probability;
    }
    return result;
}
} // namespace fightlab::strategy
