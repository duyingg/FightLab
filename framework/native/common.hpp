#pragma once
#include <filesystem>
#include <string>
#include <string_view>
namespace fightlab {
class Sha256 {
    void *algorithm_ = nullptr, *handle_ = nullptr;
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256 &) = delete;
    Sha256 &operator=(const Sha256 &) = delete;
    void append(const void *data, size_t size);
    std::string finish();
};
std::string sha256_file(const std::filesystem::path &file);
std::string sha256(std::string_view bytes);
std::filesystem::path workspace_root();
std::filesystem::path native_runtime_file(const std::filesystem::path &relative);
std::filesystem::path local_training_path(const std::filesystem::path &requested);
}
