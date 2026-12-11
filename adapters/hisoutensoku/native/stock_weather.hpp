#pragma once
#include <algorithm>
#include <cstdint>

namespace fightlab::weather {
enum Id { Sunny, MistyRain, Cloudy, BlueSky, Hail, SpringHaze, HeavyFog, Snow, SunShower,
          Sprinkle, Tempest, MountainVapor, RiverMist, Typhoon, Calm, DiamondDust, DustStorm,
          ScorchingSun, Monsoon, Aurora, Twilight, Clear };

// Meter units are tenths of the displayed reading. Source: stock schema 18
// weather_meter, WISION's 1.10 measurements and bulletaction/pages/89.
struct State {
    int forecast{}, displayed{Clear}, effect{Clear}, meter{}, elapsed{};
    int calmOwner{-1}, calmHeal{8}, riverPhase{};
    bool sword{};
    void newForecast(uint32_t roll) {
        *this = {};
        forecast = int(roll % 20);
    }
    void shift() { if (displayed == Clear) forecast = (forecast + 1) % 20; }
    void activate(uint32_t roll, bool forced) {
        displayed = forecast;
        effect = displayed == Aurora ? int(roll % 19) : displayed;
        const bool shortWeather = effect == SpringHaze || effect == Tempest;
        const bool mediumWeather = effect == RiverMist || effect == SunShower || effect == Typhoon;
        meter = forced ? 999 : shortWeather ? 499 : mediumWeather ? 749 : 999;
        elapsed = riverPhase = 0;
        calmOwner = -1;
        calmHeal = 8;
        sword = false;
    }
    void advance() {
        ++elapsed;
        if (displayed == Clear) ++meter;
        else if (!(elapsed & 1)) meter -= sword ? 7 : 1;
    }
    void orb(bool large = false) { meter += (displayed == Clear ? 1 : -1) * (large ? 40 : 5); }
    void reducePercent(int percent) { if (displayed != Clear) meter = std::max(0, meter * (100-percent) / 100); }
    void calmContact(int owner) {
        if (effect != Calm || calmOwner == owner) return;
        if (calmOwner >= 0) calmHeal = std::min(20, calmHeal + 3);
        calmOwner = owner;
        reducePercent(10);
    }
};
}
