#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "policy.hpp"

int wmain(int argc, wchar_t **argv) {
    if (argc != 4) return 2;
    gru::Model model;
    if (!model.load(argv[1])) return 3;
    std::ifstream input(argv[2], std::ios::binary);
    std::ofstream output(argv[3], std::ios::binary);
    if (!input || !output) return 4;
    while (input.peek() != EOF) {
        uint32_t reset{}, quantile{};
        gru::Observation obs{};
        if (!input.read(reinterpret_cast<char *>(&reset), 4) || reset > 1 ||
            !input.read(reinterpret_cast<char *>(&quantile), 4) ||
            !input.read(reinterpret_cast<char *>(obs.data()), sizeof(obs))) return 5;
        if (reset) model.reset();
        const uint32_t action = model.step(obs, quantile);
        output.write(reinterpret_cast<const char *>(&action), 4);
        output.write(reinterpret_cast<const char *>(&model.value), 4);
        output.write(reinterpret_cast<const char *>(model.logits.data()), sizeof(model.logits));
        output.write(reinterpret_cast<const char *>(model.hidden.data()), model.hidden.size()*sizeof(float));
        if (!output) return 6;
    }
    return 0;
}
