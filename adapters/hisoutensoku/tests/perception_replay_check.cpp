// Offline framework acceptance on original-engine FLSREP10 captures.
#include "perception/digital_controller.hpp"
#include "perception/geometry.hpp"
#include "../native/adapter_replay_rows.hpp"
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace p = fightlab::perception;
namespace f = fightlab_fusion;
namespace rep = fightlab::adapter_replay;
using Controller = p::DigitalController<6>;

struct Regions {
    int count = -1;
    std::array<p::Quad,5> shapes{};
    p::RegionView<p::Quad,5> view() const { return {count, shapes}; }
};

Regions read_regions(const rep::Row &row, unsigned side, bool attack) {
    Regions regions;
    const auto *body = row.extension.data()+f::own_body+side*f::body_stride;
    if (!body[attack ? f::attack_known : f::hurt_known]) return regions;
    regions.count = int(std::lround(5*body[attack ? f::attack_count : f::hurt_count]));
    if (!regions.view().known()) throw std::runtime_error("invalid recorded region count");
    const auto *corners = body+(attack ? f::attack_regions : f::hurt_regions);
    const float x=row.base[1]*1280.f, y=row.base[2]*1000.f;
    for (int i=0; i<regions.count; ++i) for (auto &point:regions.shapes[i]) {
        point[0]=int(std::lround(double(*corners++)*1280.+x));
        point[1]=int(std::lround(double(*corners++)*1000.+y));
    }
    return regions;
}

// Independent oracle: at a fixed height each convex region cuts a closed
// horizontal interval. The ends vary linearly between vertex heights.
struct Interval {
    double low=std::numeric_limits<double>::infinity(), high=-std::numeric_limits<double>::infinity();
    void include(double v) { low=std::min(low,v); high=std::max(high,v); }
};
Interval slice_at(const p::Quad &q, int y) {
    Interval span;
    for (unsigned i=0; i<4; ++i) {
        const auto &a=q[i], &b=q[(i+1)%4];
        if (y<std::min(a[1],b[1]) || y>std::max(a[1],b[1])) continue;
        if (a[1]==b[1]) { span.include(a[0]); span.include(b[0]); }
        else span.include(a[0]+double(y-a[1])*(b[0]-a[0])/(b[1]-a[1]));
    }
    return span;
}
bool nonzero_area(const p::Quad &q) {
    std::int64_t twice_area=0;
    for (unsigned i=0; i<4; ++i) {
        const auto &a=q[i], &b=q[(i+1)%4];
        twice_area+=std::int64_t(a[0])*b[1]-std::int64_t(b[0])*a[1];
    }
    return twice_area!=0;
}
p::HorizontalReach reference_reach(const Regions &a, const Regions &b) {
    p::HorizontalReach result{p::RegionContact::separated,{},{}};
    if (a.count==0 || b.count==0) return result;
    if (a.count<0 || b.count<0) return {p::RegionContact::unknown,{},{}};
    for (int i=0; i<a.count; ++i) for (int j=0; j<b.count; ++j) {
        const auto &first=a.shapes[i], &second=b.shapes[j];
        if (!nonzero_area(first) || !nonzero_area(second)) continue;
        Interval travel;
        for (const auto *shape:{&first,&second}) for (const auto &corner:*shape) {
            const auto u=slice_at(first,corner[1]), v=slice_at(second,corner[1]);
            if (u.low>u.high || v.low>v.high) continue;
            travel.include(v.low-u.high); travel.include(v.high-u.low);
        }
        if (travel.low>travel.high) continue;
        if (travel.low<=0 && travel.high>=0) return {p::RegionContact::touching,0.,0.};
        if (travel.low>0 && (!result.right || travel.low<*result.right)) result.right=travel.low;
        if (travel.high<0 && (!result.left || -travel.high<*result.left)) result.left=-travel.high;
    }
    return result;
}
bool equal_distance(std::optional<double> a, std::optional<double> b) {
    return a && b ? std::abs(*a-*b)<1e-7 : a==b;
}

struct Classification {
    std::uint64_t true_positive{}, false_positive{}, false_negative{}, true_negative{};
    void observe(bool forecast, bool measured) {
        if (forecast && measured) ++true_positive;
        else if (forecast) ++false_positive;
        else if (measured) ++false_negative;
        else ++true_negative;
    }
};
struct Lookahead {
    bool moving, fixed;
    bool complete=true, touched=false;
    unsigned ticks=0;
};
constexpr unsigned forecast_ticks=8;
struct Counts {
    std::uint64_t files{}, rows{}, measured_inputs{}, changed_inputs{}, conflicting_held{};
    std::uint64_t queries{}, active_pairs{}, restored_separation{}, historical_conflicts{}, current_contacts{};
    std::uint64_t bounding_box_false_contacts{}, moving_forecasts{}, moving_vs_static_changed{};
    Classification moving_window, fixed_window;
};

p::Quad bounds(const p::Quad &q) {
    int x1=q[0][0], x2=x1, y1=q[0][1], y2=y1;
    for (auto v:q) {
        x1=std::min(x1,v[0]); x2=std::max(x2,v[0]); y1=std::min(y1,v[1]); y2=std::max(y2,v[1]);
    }
    return {{{x1,y1},{x2,y1},{x2,y2},{x1,y2}}};
}
void check_file(const std::filesystem::path &file, Counts &c) {
    std::ifstream in(file,std::ios::binary);
    char magic[8];
    if (!in.read(magic,8) || std::memcmp(magic,rep::skill_magic,8)) throw std::runtime_error("expected FLSREP10");
    std::array<p::PositionSample,2> previous{};
    std::array<std::deque<Lookahead>,2> windows;
    bool have_previous=false;
    ++c.files;
    while (in.peek()!=std::char_traits<char>::eof()) {
        const auto row=rep::read(in,true,true,true);
        ++c.rows;
        if (row.valid) {
            unsigned held=0;
            for (unsigned bit=0;bit<10;++bit) {
                float value=row.base[16+bit];
                if (value!=0 && value!=1) throw std::runtime_error("non-binary held input");
                if (value==1) held|=1u<<bit;
            }
            const auto target=Controller::legal_masks().at(row.action);
            const bool unambiguous=Controller::legal(held);
            if (!unambiguous) ++c.conflicting_held;
            int label=Controller::transition_index(held,target);
            if (Controller::apply_transition(held,label)!=target || (unambiguous && ((label==0)!=(held==target))))
                throw std::runtime_error("physical input round-trip mismatch");
            ++c.measured_inputs;
            if (held!=target) ++c.changed_inputs;
        }
        std::array<std::optional<p::Velocity>,2> velocities;
        for (unsigned s=0;s<2;++s) {
            p::PositionSample now{{c.files,row.round,row.tick},s,row.base[8*s+1]*1280.f,row.base[8*s+2]*1000.f};
            if (have_previous) velocities[s]=p::consecutive_velocity(previous[s],now);
            previous[s]=now;
        }
        have_previous=true;
        for (unsigned s=0;s<2;++s) {
            auto a=read_regions(row,s,true), b=read_regions(row,1-s,false);
            auto actual=p::horizontal_reach(a.view(),b.view());
            auto expected=reference_reach(a,b);
            if (actual.contact!=expected.contact || !equal_distance(actual.left,expected.left) ||
                !equal_distance(actual.right,expected.right) || actual.contact!=p::contact(a.view(),b.view()))
                throw std::runtime_error("geometry mismatch at tick "+std::to_string(row.tick)+" side "+std::to_string(s));
            ++c.queries;
            const float archived=row.extension[f::own_body_overlap+s];
            if (archived==-1 && actual.contact==p::RegionContact::separated) ++c.restored_separation;
            if (archived>=0 && archived!=static_cast<float>(actual.contact)) ++c.historical_conflicts;
            if (actual.contact==p::RegionContact::touching) ++c.current_contacts;
            // Only past, contiguous frames supplied these predictions. Score a
            // window only after all eight following contact states are known.
            auto &pending=windows[s];
            if (!velocities[s] || !velocities[1-s]) pending.clear();
            for (auto &w:pending) {
                ++w.ticks;
                w.complete &= actual.contact!=p::RegionContact::unknown;
                w.touched |= actual.contact==p::RegionContact::touching;
            }
            if (!pending.empty() && pending.front().ticks==forecast_ticks) {
                const auto &w=pending.front();
                if (w.complete) {
                    c.moving_window.observe(w.moving,w.touched);
                    c.fixed_window.observe(w.fixed,w.touched);
                }
                pending.pop_front();
            }
            if (a.count<=0 || b.count<=0) continue;
            ++c.active_pairs;
            if (velocities[s] && velocities[1-s]) {
                const auto moving=p::time_to_contact(a.view(),b.view(),velocities[s],velocities[1-s],forecast_ticks);
                const auto fixed=p::time_to_contact(a.view(),b.view(),velocities[s],p::Velocity{0,0},forecast_ticks);
                ++c.moving_forecasts;
                if (!equal_distance(moving.first_tick,fixed.first_tick)) ++c.moving_vs_static_changed;
                if (actual.contact==p::RegionContact::separated && moving.known && fixed.known)
                    pending.push_back({moving.first_tick.has_value(),fixed.first_tick.has_value()});
            }
            for (int i=0;i<a.count;++i) a.shapes[i]=bounds(a.shapes[i]);
            for (int i=0;i<b.count;++i) b.shapes[i]=bounds(b.shapes[i]);
            if (actual.contact==p::RegionContact::separated && p::contact(a.view(),b.view())==p::RegionContact::touching)
                ++c.bounding_box_false_contacts;
        }
    }
    if (in.bad()) throw std::runtime_error("failed while reading replay");
}
int main(int argc,char **argv) try {
    if (argc<2) throw std::runtime_error("pass one or more FLSREP10 seat files");
    Counts c;
    for (int i=1;i<argc;++i) check_file(std::filesystem::u8path(argv[i]),c);
    std::cout<<"{\"files\":"<<c.files<<",\"rows\":"<<c.rows<<",\"valid_input_roundtrips\":"<<c.measured_inputs
             <<",\"changed_inputs\":"<<c.changed_inputs<<",\"conflicting_held_inputs_roundtripped\":"<<c.conflicting_held
             <<",\"geometry_queries\":"<<c.queries<<",\"nonempty_pairs\":"<<c.active_pairs
             <<",\"confirmed_contacts\":"<<c.current_contacts<<",\"resolved_unknown_as_separated\":"<<c.restored_separation
             <<",\"conflicts_with_known_archived_contact\":"<<c.historical_conflicts
             <<",\"bounding_box_false_contacts\":"<<c.bounding_box_false_contacts
             <<",\"two_body_forecasts\":"<<c.moving_forecasts<<",\"forecast_differs_from_static_target\":"<<c.moving_vs_static_changed;
    const auto print=[&](const char *name,const Classification &v) {
        std::cout<<",\""<<name<<"\":{\"tp\":"<<v.true_positive<<",\"fp\":"<<v.false_positive
                 <<",\"fn\":"<<v.false_negative<<",\"tn\":"<<v.true_negative<<"}";
    };
    print("observed_next_8_moving",c.moving_window);
    print("observed_next_8_static",c.fixed_window);
    std::cout<<"}\n";
    return 0;
} catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
