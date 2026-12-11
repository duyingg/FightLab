#include "common.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>

namespace fightlab {
Sha256::Sha256() {
    if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("SHA-256 provider unavailable");
    if (BCryptCreateHash(algorithm_, &handle_, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm_, 0);
        throw std::runtime_error("SHA-256 initialization failed");
    }
}
Sha256::~Sha256() {
    BCryptDestroyHash(handle_);
    BCryptCloseAlgorithmProvider(algorithm_, 0);
}
void Sha256::append(const void *s, size_t n) {
    auto p = static_cast<const unsigned char *>(s);
    while (n) {
        const auto count = static_cast<ULONG>((std::min)(n, size_t(UINT32_MAX)));
        if (BCryptHashData(handle_, const_cast<unsigned char *>(p), count, 0) < 0)
            throw std::runtime_error("SHA-256 update failed");
        p += count;
        n -= count;
    }
}
std::string Sha256::finish() {
    std::array<unsigned char, 32> value{};
    if (BCryptFinishHash(handle_, value.data(), 32, 0) < 0)
        throw std::runtime_error("SHA-256 finalization failed");
    std::string result;
    for (auto b : value) {
        result += "0123456789abcdef"[b >> 4];
        result += "0123456789abcdef"[b & 15];
    }
    return result;
}
std::string sha256_file(const std::filesystem::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read " + file.u8string());
    Sha256 h;
    std::array<char, 65536> block;
    while (in) {
        in.read(block.data(), block.size());
        h.append(block.data(), static_cast<size_t>(in.gcount()));
    }
    if (!in.eof())
        throw std::runtime_error("Incomplete read of " + file.u8string());
    return h.finish();
}
std::string sha256(std::string_view bytes) {
    Sha256 h;
    h.append(bytes.data(), bytes.size());
    return h.finish();
}
std::filesystem::path workspace_root() {
    if (auto p = _wgetenv(L"FIGHTLAB_ROOT"))
        return std::filesystem::absolute(p);
    return std::filesystem::absolute(std::filesystem::current_path());
}
std::filesystem::path native_runtime_file(const std::filesystem::path &relative) {
    const auto original=workspace_root()/"workspace/competitive-native"/relative;
    if (std::filesystem::is_regular_file(original)) return original;
    const auto configured=_wgetenv(L"FIGHTLAB_RECONSTRUCTED_RUNTIME");
    if (configured && *configured) {
        const auto separate=std::filesystem::path(configured)/relative;
        if (std::filesystem::is_regular_file(separate)) return std::filesystem::absolute(separate);
    }
    return original;
}
std::filesystem::path local_training_path(const std::filesystem::path &requested) {
    auto root=requested.root_name().wstring();
    if(root!=L"E:" && root!=L"e:")return requested;
    if(!requested.is_absolute())throw std::runtime_error("Select an absolute training output directory");
    return workspace_root()/"workspace"/"removable-E"/requested.lexically_normal().relative_path();
}
} // namespace fightlab
