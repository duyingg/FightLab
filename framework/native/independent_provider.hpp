#pragma once
#include "common.hpp"
#include "independent_kernel.h"
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace fightlab::independent {
static_assert(sizeof(FightLabKernelFrameV1) == 232, "Kernel ABI frame layout changed");

struct ModuleClose {
    void operator()(HMODULE dll) const { FreeLibrary(dll); }
};

struct Kernel {
    std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleClose> module;
    FightLabKernelV1 api{};
    int (*query_stats)(void *, FightLabKernelStatsV1 *, uint32_t){};
    int (*query_stats_v2)(void *, FightLabKernelStatsV2 *, uint32_t){};
    int (*query_coverage)(void *, FightLabKernelCoverageV1 *, uint32_t){};
    std::string sha256;

    explicit Kernel(const std::filesystem::path &path) {
        if (!std::filesystem::is_regular_file(path))
            throw std::runtime_error("Independent kernel DLL is missing");
        sha256 = sha256_file(path);
        module.reset(LoadLibraryExW(std::filesystem::absolute(path).c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
        if (!module)
            throw std::runtime_error("Cannot load independent kernel DLL or its dependencies");
        const auto query = reinterpret_cast<FightLabKernelQuery>(GetProcAddress(module.get(), "fightlab_kernel_query"));
        if (!query || query(FIGHTLAB_KERNEL_ABI_V1, sizeof(api), &api) != 1 ||
            api.abi_version != FIGHTLAB_KERNEL_ABI_V1 || !api.create || !api.step || !api.destroy)
            throw std::runtime_error("Independent kernel ABI is incompatible");
        if (!api.ruleset[0] || std::find(std::begin(api.ruleset), std::end(api.ruleset), '\0') == std::end(api.ruleset))
            throw std::runtime_error("Independent kernel has no valid ruleset identifier");
        if (!(api.flags & FIGHTLAB_KERNEL_CONCURRENT_MATCHES))
            throw std::runtime_error("Independent kernel must support concurrent isolated matches");
        query_stats = reinterpret_cast<decltype(query_stats)>(GetProcAddress(module.get(), "fightlab_kernel_stats_v1"));
        query_stats_v2 = reinterpret_cast<decltype(query_stats_v2)>(GetProcAddress(module.get(), "fightlab_kernel_stats_v2"));
        query_coverage = reinterpret_cast<decltype(query_coverage)>(GetProcAddress(module.get(), "fightlab_kernel_coverage_v1"));
        if (sha256_file(path) != sha256)
            throw std::runtime_error("Independent kernel DLL changed while loading");
    }
};

using Match = std::unique_ptr<void, decltype(FightLabKernelV1::destroy)>;
} // namespace fightlab::independent
