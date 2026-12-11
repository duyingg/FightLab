#pragma once
#include <cstdint>

struct ArchiveIoCounts {
    std::uint64_t files, reads, bytes, seeks;
};

using ReadArchiveIoCounts = void (*)(ArchiveIoCounts *);
