#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace scratch {
using Input = std::array<float,64>;
using Chunk = std::array<uint16_t,4>;
struct Actor {
    float x, y;
    int dir, hp, spirit;
    uint32_t frame;
    int character;
    uint16_t action;
};
inline Input encode(const Actor& self, const Actor& opponent, uint16_t previous) {
    Input x{};
    size_t i = 0;
    for (const auto* p : {&self, &opponent}) {
        x[i++] = p->x / 1280.f;
        x[i++] = p->y / 1000.f;
        x[i++] = static_cast<float>(p->dir);
        x[i++] = p->hp / 10000.f;
        x[i++] = p->spirit / 1000.f;
        x[i++] = std::min(p->frame,120u) / 120.f;
        x[i++] = p->character / 31.f;
        x[i++] = p->action / 1024.f;
        for (int b = 0; b < 16; ++b) x[i++] = float((p->action >> b) & 1);
    }
    for (int b = 0; b < 16; ++b) x[i++] = float((previous >> b) & 1);
    return x;
}

class Model {
    std::vector<Chunk> chunks;
    std::vector<float> w1,b1,w2,b2,hidden;
    template<class T>
    static bool read(std::ifstream& f, std::vector<T>& dst, size_t count) {
        dst.resize(count);
        return bool(f.read(reinterpret_cast<char*>(dst.data()), sizeof(T)*count));
    }
public:
    std::vector<float> logits;
    bool load(const std::filesystem::path& path) {
        std::ifstream f(path,std::ios::binary);
        std::array<char,8> magic{};
        std::array<uint32_t,4> header{};
        if (!f.read(magic.data(),8) || std::string_view(magic.data(),8) != "YMKCH001" ||
            !f.read(reinterpret_cast<char*>(header.data()),16)) return false;
        const auto [input,h,k,length] = header;
        if (input != 64 || length != 4 || !h || h > 1024 || !k || k > 8192) return false;
        const size_t required = 24 + k*sizeof(Chunk) + sizeof(float)*(64*h+h+h*k+k);
        if (std::filesystem::file_size(path) != required) return false;
        if (!read(f,chunks,k) || !read(f,w1,64*h) || !read(f,b1,h) ||
            !read(f,w2,h*k) || !read(f,b2,k)) return false;
        for (const auto& chunk : chunks)
            for (auto mask : chunk)
                if (mask > 1023) return false;
        for (const auto* weights : {&w1,&b1,&w2,&b2})
            for (auto value : *weights) if (!std::isfinite(value)) return false;
        hidden.resize(h);
        logits.resize(k);
        return true;
    }
    bool infer(const Input& x) {
        for (size_t i=0; i<hidden.size(); ++i) {
            float v = b1[i];
            for (size_t j=0; j<x.size(); ++j) v += x[j]*w1[i*x.size()+j];
            if (!std::isfinite(v)) return false;
            hidden[i] = std::max(v,0.f);
        }
        for (size_t i=0; i<logits.size(); ++i) {
            float v = b2[i];
            for (size_t j=0; j<hidden.size(); ++j) v += hidden[j]*w2[i*hidden.size()+j];
            if (!std::isfinite(v)) return false;
            logits[i] = v;
        }
        return true;
    }
    Chunk sample(double uniform) const {
        const double maximum = *std::max_element(logits.begin(),logits.end());
        double total = 0;
        for (float v : logits) total += std::exp(v-maximum);
        double threshold = uniform*total;
        for (size_t i=0; i<chunks.size(); ++i) {
            threshold -= std::exp(logits[i]-maximum);
            if (threshold < 0) return chunks[i];
        }
        return chunks.back();
    }
};
}
