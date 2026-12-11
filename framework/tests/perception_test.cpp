#include "perception/digital_controller.hpp"
#include "perception/geometry.hpp"
#include <iostream>
#include <stdexcept>

namespace p = fightlab::perception;

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

p::Quad box(int x, int y, int w, int h) {
    return {{{x,y},{x+w,y},{x+w,y+h},{x,y+h}}};
}

void contact_evidence() {
    std::array<p::Quad, 2> attack{box(0,0,4,4), box(8,0,2,2)};
    std::array<p::Quad, 1> hurt{box(10,2,1,1)};
    using A = p::RegionView<p::Quad,2>;
    using H = p::RegionView<p::Quad,1>;
    require(p::contact(A{0,attack}, H{-1,hurt}) == p::RegionContact::separated, "empty attack vs unknown hurt");
    require(p::contact(A{-1,attack}, H{0,hurt}) == p::RegionContact::separated, "unknown attack vs empty hurt");
    require(p::contact(A{3,attack}, H{1,hurt}) == p::RegionContact::unknown, "invalid count is unknown");
    require(p::contact(A{2,attack}, H{1,hurt}) == p::RegionContact::touching, "second box touches at a corner");
    hurt[0] = box(5,0,1,1);
    require(p::contact(A{2,attack}, H{1,hurt}) == p::RegionContact::separated, "gap in union of two boxes");
}

void rounded_geometry() {
    p::Quad triangle{{{0,0},{0,0},{6,0},{0,6}}};
    for (unsigned start = 0; start < 4; ++start) {
        double entry, exit;
        require(p::has_area(triangle), "rounding two adjacent corners preserves the area of a triangle");
        require(p::sweep_pair(triangle, box(1,1,1,1), 0,0,0,entry,exit), "contact independent of starting corner");
        std::rotate(triangle.begin(), triangle.begin()+1, triangle.end());
    }
    const auto a = box(1,1,3,3);
    double entry, exit;
    require(!p::sweep_pair(a,a,0,0,-1,entry,exit), "negative forecast horizon");
    require(!p::sweep_pair(a,a,std::numeric_limits<double>::quiet_NaN(),0,4,entry,exit), "unknown displacement");
}

void melee_spacing_and_motion() {
    std::array<p::Quad,2> attack{{{{{0,4},{4,0},{8,4},{4,8}}}, box(10,0,2,2)}};
    std::array<p::Quad,1> hurt{box(7,7,1,1)};
    using A = p::RegionView<p::Quad,2>;
    using H = p::RegionView<p::Quad,1>;
    const auto reach = p::horizontal_reach(A{1,attack},H{1,hurt});
    require(reach.contact==p::RegionContact::separated && reach.right==2. && !reach.left,
            "overlapping bounding boxes still need two units of horizontal travel");
    const auto reverse = p::horizontal_reach(H{1,hurt},A{1,attack});
    require(reverse.left==2. && !reverse.right, "swapping bodies swaps the direction of approach");
    attack[0]=box(0,0,2,2);
    hurt[0]=box(5,0,2,2);
    const auto gap = p::horizontal_reach(A{2,attack},H{1,hurt});
    require(gap.left==3. && gap.right==3., "each side of a gap has its own reachable distance");
    hurt[0]=box(10,0,2,2);
    const auto approach=[&](std::optional<p::Velocity> a, std::optional<p::Velocity> b, double horizon) {
        return p::time_to_contact(A{1,attack},H{1,hurt},a,b,horizon);
    };
    auto result=approach(p::Velocity{4,0},p::Velocity{2,0},4);
    require(result.known && result.first_tick==4., "relative speed and contact on the horizon");
    result=approach(p::Velocity{4,0},p::Velocity{4,0},20);
    require(result.known && !result.first_tick, "moving together preserves separation");
    require(!approach(p::Velocity{4,0},std::nullopt,20).known, "missing velocity is not stationary");
    hurt[0]=box(2,0,2,2);
    require(approach(std::nullopt,std::nullopt,20).first_tick==0., "current contact needs no velocity");
}

void observed_motion() {
    const p::PositionSample before{{11,2,99},7,40,60};
    auto after=before;
    after.frame.tick=100; after.x=37; after.y=64;
    auto velocity=p::consecutive_velocity(before,after);
    require(velocity && velocity->x==-3 && velocity->y==4, "measured movement in one simulation tick");
    ++after.frame.tick;
    require(!p::consecutive_velocity(before,after), "a gap in observations cannot establish current velocity");
    after.frame.tick=100; ++after.frame.round;
    require(!p::consecutive_velocity(before,after), "round boundaries break motion");
    after.frame=before.frame; ++after.frame.tick; ++after.frame.match;
    require(!p::consecutive_velocity(before,after), "different matches cannot share movement history");
    after.frame.match=before.frame.match; ++after.track;
    require(!p::consecutive_velocity(before,after), "replaced entities cannot inherit velocity");
}

template<unsigned Buttons>
void controller_round_trip() {
    using C=p::DigitalController<Buttons>;
    const auto &masks=C::legal_masks();
    int index=0;
    for (unsigned raw=0;raw<16u*C::chords;++raw) {
        const bool physical=(raw&3)!=3 && (raw&12)!=12;
        if (physical) {
            require(masks.at(index)==raw && C::action_index(raw)==index, "ascending physical-mask contract");
            ++index;
        } else require(C::action_index(raw)==-1, "illegal physical command has no model class");
    }
    require(std::size_t(index)==masks.size(), "full physical action vocabulary");
    for (unsigned held=0; held<16u*C::chords; ++held) {
        if (C::legal(held)) require(C::transition_index(held,held)==0, "hold has one common label");
        std::array<bool,C::directions*C::chords> seen{};
        for (auto next:masks) {
            const int label=C::transition_index(held,next);
            require(label>=0 && std::size_t(label)<seen.size() && !seen[label], "change labels form a permutation");
            seen[label]=true;
            require(C::apply_transition(held,label)==next, "change label decodes to the exact physical action");
        }
    }
    require(C::transition_index(3,2)==2 && C::apply_transition(3,2)==2,
            "a conflicting observed axis encodes the next direction absolutely");
    require(C::transition_index(16u*C::chords,0)<0 && C::transition_index(0,12)<0,
            "out-of-layout keys and conflicting requested axes are invalid");
    require(!C::apply_transition(0,int(masks.size())) && !C::apply_transition(0,-1), "invalid label");
}

int main() try {
    contact_evidence();
    rounded_geometry();
    melee_spacing_and_motion();
    observed_motion();
    controller_round_trip<0>();
    controller_round_trip<2>();
    controller_round_trip<6>();
    using C=p::DigitalController<6>;
    require(C::transition_index(24,36)==30 && C::apply_transition(24,30)==36,
            "reversing the horizontal axis while releasing one button and pressing another");
    std::cout << "Common perception contracts passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
