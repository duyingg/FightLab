#pragma once
#include <filesystem>

std::filesystem::path prepare_training_archives(const std::filesystem::path &original,
                                                const std::filesystem::path &scratch, bool replay = false);
