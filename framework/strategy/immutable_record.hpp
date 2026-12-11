#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace fightlab::strategy::detail {
std::uint64_t record_checksum(std::string_view bytes);
std::string read_immutable_record(const std::filesystem::path& path);
bool publish_immutable_record(const std::filesystem::path& path,const std::string& bytes);
}
