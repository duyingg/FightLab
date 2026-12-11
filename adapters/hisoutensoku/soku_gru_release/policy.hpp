#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include "../soku_live/sure_v4/controllers.hpp"

namespace gru {
constexpr unsigned inputs = 26, actions = 1024;
using Observation = std::array<float, inputs>;
constexpr char fingerprint[] = "815ec066f56aa2607d4832703ab0434ca5833b7eaa307e3a7f3427f8e7073311";
constexpr bool legal(unsigned mask) { return soku_sure_stock::Controller::legal_direction(mask); }
struct Header {
    char magic[8]; uint32_t inputs, actions, hidden, character, selection;
    unsigned char contract[32], modelDigest[32], torchWeights[32];
};
static_assert(sizeof(Header) == 124);
inline uint32_t nextRandom(uint32_t &state) {
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return state;
}
inline bool digestMatches(const unsigned char *data, size_t bytes) {
    if (bytes < 32 || bytes - 32 > UINT32_MAX) return false;
    BCRYPT_ALG_HANDLE algo{};
    if (BCryptOpenAlgorithmProvider(&algo, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    unsigned char digest[32]{};
    const auto size = static_cast<ULONG>(bytes - sizeof(digest));
    const auto status = BCryptHash(algo, nullptr, 0, const_cast<unsigned char *>(data), size, digest, sizeof(digest));
    BCryptCloseAlgorithmProvider(algo, 0);
    return status >= 0 && std::memcmp(digest, data + size, sizeof(digest)) == 0;
}
inline bool digestMatches(const std::vector<unsigned char> &data) { return digestMatches(data.data(), data.size()); }
struct Layer {
    unsigned rows{}, cols{};
    const float *weights{}, *bias{};
    void apply_prefix(const float *in, float *out, unsigned used) const {
        for (unsigned row = 0; row < rows; ++row) {
            const auto *weightsRow = weights + static_cast<size_t>(row) * cols;
            float dot = 0.f;
            for (unsigned col = 0; col < used; ++col) dot += weightsRow[col] * in[col];
            out[row] = dot + bias[row];
        }
    }
    void apply(const float *in,float *out) const { apply_prefix(in,out,cols); }
};
struct Model {
    Header spec{};
    std::vector<float> parameters, hidden, encoded, encoded2, inputGates, hiddenGates;
    std::array<float, actions> logits{};
    Layer encoder0, encoder2, inputMatrix, hiddenMatrix, actor, critic;
    float value = 0.f;

    bool load(const std::filesystem::path &path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return false;
        const auto end = file.tellg();
        if (end < std::streamoff(sizeof(Header)+32) || uint64_t(end) > UINT32_MAX) return false;
        file.seekg(0);
        if (!file.read(reinterpret_cast<char *>(&spec), sizeof(spec)) ||
            std::memcmp(spec.magic, "FLGRU01", 8) || spec.inputs != inputs || spec.actions != actions ||
            !spec.hidden || spec.hidden > 32767 || spec.character >= 20 || spec.selection > 1) return false;
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < 32; ++i) if (hex[spec.contract[i] >> 4] != fingerprint[2*i] ||
                hex[spec.contract[i] & 15] != fingerprint[2*i+1]) return false;
        const uint64_t h = spec.hidden;
        const uint64_t count = (inputs+1)*h + (h+1)*h + 6*h*(h+1) + (actions+1)*(h+1);
        if (uint64_t(end) != sizeof(Header) + count*sizeof(float) + 32) return false;
        file.seekg(0);
        std::vector<unsigned char> data(static_cast<size_t>(end));
        if (!file.read(reinterpret_cast<char *>(data.data()), data.size()) || !digestMatches(data)) return false;
        parameters.resize(static_cast<size_t>(count));
        std::memcpy(parameters.data(), data.data()+sizeof(Header), parameters.size()*sizeof(float));
        for (float item : parameters) if (!std::isfinite(item)) return false;
        const float *cursor = parameters.data();
        auto layer = [&](unsigned rows, unsigned cols) {
            Layer item{rows, cols, cursor, cursor + size_t(rows)*cols};
            cursor = item.bias + rows;
            return item;
        };
        encoder0 = layer(spec.hidden, inputs); encoder2 = layer(spec.hidden, spec.hidden);
        inputMatrix = layer(3*spec.hidden, spec.hidden); hiddenMatrix = layer(3*spec.hidden, spec.hidden);
        actor = layer(actions, spec.hidden); critic = layer(1, spec.hidden);
        hidden.assign(spec.hidden, 0.f); encoded.resize(spec.hidden); encoded2.resize(spec.hidden);
        inputGates.resize(3*spec.hidden); hiddenGates.resize(3*spec.hidden);
        return true;
    }
    void reset() { std::fill(hidden.begin(), hidden.end(), 0.f); }

    unsigned step(const Observation &observation, uint32_t quantile) {
        encoder0.apply(observation.data(), encoded.data());
        for (auto &x : encoded) x = std::tanh(x);
        encoder2.apply(encoded.data(), encoded2.data());
        for (auto &x : encoded2) x = std::tanh(x);
        inputMatrix.apply(encoded2.data(), inputGates.data());
        hiddenMatrix.apply(hidden.data(), hiddenGates.data());
        const unsigned h = spec.hidden;
        const auto sigmoid = [](float n) { return 1.f/(1.f + std::exp(-n)); };
        for (unsigned i = 0; i < h; ++i) {
            const float r = sigmoid(inputGates[i] + hiddenGates[i]);
            const float z = sigmoid(inputGates[i+h] + hiddenGates[i+h]);
            const float n = std::tanh(inputGates[i+2*h] + r * hiddenGates[i+2*h]);
            hidden[i] = n + z*(hidden[i] - n);
        }
        actor.apply(hidden.data(), logits.data());
        critic.apply(hidden.data(), &value);
        unsigned best = 0;
        for (unsigned i = 1; i < actions; ++i) if (legal(i) && logits[i] > logits[best]) best = i;
        if (!spec.selection) return best;
        std::array<double, actions> probabilities{};
        double total = 0.;
        for (unsigned i = 0; i < actions; ++i) if (legal(i)) {
            probabilities[i] = std::exp(double(logits[i]) - logits[best]);
            total += probabilities[i];
        }
        const double threshold = quantile * (total / 4294967296.0);
        double cumulative = 0.;
        for (unsigned i = 0; i < actions; ++i) if (legal(i)) {
            cumulative += probabilities[i];
            if (cumulative > threshold) return i;
        }
        return best;
    }
};
}
