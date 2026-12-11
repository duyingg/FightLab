#include "controller.hpp"
#include <iostream>

int main(int argc,char** argv) {
    using namespace scratch;
    if (argc!=2) return 1;
    Model model;
    if (!model.load(argv[1])) return 2;
    Scene good{5,5,3,1,0};
    if (!good.local()) return 3;
    for (Scene denied : {Scene{4,5,3,1,0},{5,4,3,1,0},{5,5,2,1,0},{5,5,3,0,0},{5,5,3,1,1}})
        if (denied.local()) return 3;
    Seats eligible{1,2,3,4,2,5};
    if (!eligible.owns(4) || eligible.owns(3) || eligible.owns(0)) return 4;
    for (auto denied : {Seats{0,2,3,4,2,5},{1,0,3,4,2,5},{1,1,3,4,2,5},{1,2,0,4,2,5},
                        {1,2,3,0,2,5},{1,2,4,4,2,5},{1,2,3,4,1,5},{1,2,3,4,2,6}})
        if (denied.owns(4)) return 4;
    Actor a{640,250,-1,5000,750,200,5,513}, b{320,0,1,10000,1000,60,2,0};
    auto x=encode(a,b,528);
    if (x[0]!=.5f || x[1]!=.25f || x[2]!=-1 || x[3]!=.5f || x[4]!=.75f || x[5]!=1 ||
        x[8]!=1 || x[17]!=1 || x[24]!=.25f || x[29]!=.5f || x[52]!=1 || x[57]!=1) return 5;
    Playback state;
    std::mt19937 rng(17);
    for (unsigned t=0;t<16;++t) {
        if (!state.step(model,rng,a,b,1,2,t,0) || state.next!=1+t%4) return 6;
        if (!state.step(model,rng,a,b,1,2,t,0) || state.next!=1+t%4) return 6;
    }
    if (!state.step(model,rng,a,b,1,2,16,1) || state.next!=1) return 6;
    std::cout.precision(9);
    while (std::cin >> x[0]) {
        for (size_t j=1;j<x.size();++j) if (!(std::cin >> x[j])) return 7;
        if (!model.infer(x)) return 8;
        for (float v : model.logits) std::cout << v << ' ';
        double uniform;
        if (!(std::cin >> uniform)) return 7;
        for (auto mask : model.sample(uniform)) std::cout << mask << ' ';
        std::cout << '\n';
    }
    return 0;
}
