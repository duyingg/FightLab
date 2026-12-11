#include "archive_trim.hpp"
#include "common.hpp"
#include <windows.h>
#include <winioctl.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
constexpr const char *archives[] = {"th123a.dat", "th123b.dat", "th123c.dat",
    "th105/th105a.dat", "th105/th105b.dat", "th105/th105c.dat"};
constexpr uint64_t maxArchiveSize = (std::numeric_limits<uint32_t>::max)();

template<typename Integer>
Integer number(std::string_view data, size_t offset) {
    if (offset > data.size() || data.size() - offset < sizeof(Integer))
        throw std::runtime_error("Truncated archive metadata");
    Integer result;
    std::memcpy(&result, data.data() + offset, sizeof(result));
    return result;
}

template<typename Integer>
void append(std::string &data, Integer number) {
    data.append(reinterpret_cast<const char *>(&number), sizeof(number));
}

std::string read(std::istream &stream, size_t length) {
    std::string result(length, '\0');
    stream.read(result.data(), static_cast<std::streamsize>(length));
    return result;
}

void cipher_index(std::string &index) {
    std::mt19937 generator(static_cast<uint32_t>(index.size() + 6));
    uint8_t key = 0xc5, delta = 0x83;
    for (auto &value : index) {
        value ^= char((generator() ^ key) & 255);
        key += delta;
        delta += 0x53;
    }
}

uint8_t payload_key(uint32_t offset) { return uint8_t((offset >> 1) | 0x23); }

struct Entry {
    uint32_t offset, length;
    std::string name, normalized;
};

std::vector<Entry> read_index(std::istream &stream, uint64_t file_size) {
    const auto header = read(stream, 6);
    const auto count = number<uint16_t>(header, 0);
    const auto bytes = number<uint32_t>(header, 2);
    if (bytes + 6ull > file_size || bytes > count * 264u)
        throw std::runtime_error("Invalid archive index size");
    auto index = read(stream, bytes);
    cipher_index(index);
    std::set<std::string> names;
    std::vector<Entry> result;
    size_t cursor = 0;
    for (uint16_t i = 0; i < count; ++i) {
        const auto offset = number<uint32_t>(index, cursor);
        const auto length = number<uint32_t>(index, cursor + 4);
        const auto name_size = number<uint8_t>(index, cursor + 8);
        cursor += 9;
        if (!name_size || cursor + name_size > index.size() || offset < bytes + 6ull || offset + uint64_t(length) > file_size)
            throw std::runtime_error("Invalid archive entry");
        auto name = index.substr(cursor, name_size);
        auto normalized = name;
        for (auto &c : normalized) {
            if (c == '\\') c = '/';
            else if ('A' <= c && c <= 'Z') c += 'a' - 'A';
        }
        if (!names.insert(normalized).second) throw std::runtime_error("Duplicate archive entry");
        result.push_back({offset, length, std::move(name), std::move(normalized)});
        cursor += name_size;
    }
    if (cursor != index.size()) throw std::runtime_error("Invalid archive index length");
    return result;
}

bool ends_with(std::string_view value, std::string_view suffix) {
    return value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix;
}

#ifdef FIGHTLAB_TRIM_STARTUP_UI
bool startup_menu_dependency(std::string_view name) {
    // Stock initializes these shared layouts before any scene update. Their
    // referenced bitmaps are retained only as blank texture placeholders.
    constexpr std::string_view paths[]{
        "data/menu/menuprofile.dat", "data/menu/menuprofileedit.dat", "data/menu/menuwindow.dat",
        "data/menu/door_l.cv2", "data/menu/door_r.cv2", "data/menu/cursor.cv2", "data/menu/cursor3.cv2",
        "data/menu/cursor4.cv2", "data/menu/profile_list_seat.cv2", "data/menu/chr_profile1.cv2",
        "data/menu/chr_profile2.cv2", "data/menu/editing_profile.cv2", "data/menu/21_base.cv2",
        "data/menu/22a_yes.cv2", "data/menu/22b_yes.cv2", "data/menu/23a_no.cv2", "data/menu/23b_no.cv2"
    };
    return std::find(std::begin(paths), std::end(paths), name) != std::end(paths);
}
#endif

bool removed(std::string_view name, bool replay) {
    constexpr std::string_view unused_scenes[]{"data/scenario/", "data/scene/staffroll/",
#ifdef FIGHTLAB_TRIM_STARTUP_UI
        "data/scene/opening/", "data/scene/title/", "data/scene/select/", "data/guide/"};
#else
        "data/scene/select/", "data/menu/select/", "data/menu/connect/", "data/menu/replay/",
        "data/menu/musicroom/", "data/menu/practice/", "data/menu/config/", "data/menu/continue/",
        "data/guide/"};
#endif
    const auto starts_with = [name](std::string_view prefix) { return name.substr(0, prefix.size()) == prefix; };
    return std::any_of(std::begin(unused_scenes), std::end(unused_scenes), starts_with) ||
#ifdef FIGHTLAB_TRIM_STARTUP_UI
        (starts_with("data/menu/") && !starts_with("data/menu/battle/") && !starts_with("data/menu/result/") &&
         !starts_with("data/menu/gear/") && !startup_menu_dependency(name)) ||
        name == "data/menu/battle/pausestory.dat" || name == "data/menu/battle/pausepractice.dat" ||
#endif
        (!replay && starts_with("data/background/") && !starts_with("data/background/bg00/")) ||
        (starts_with("data/bgm/") && (ends_with(name, ".ogg") || ends_with(name, ".sfl"))) ||
#ifdef FIGHTLAB_OFFLINE_IMPORTS
        // The offline bootstrap returns a zero handle before the stock effect loader reads the archive.
        ends_with(name, ".cv3") ||
#endif
        ends_with(name, ".psd") || name == "data/infoeffect/thumbs.db" || name == "thactclub.exe";
}

std::string decode_header(std::istream &stream, const Entry &entry, size_t bytes) {
    if (bytes > entry.length) throw std::runtime_error("Truncated resource header");
    stream.seekg(entry.offset);
    auto header = read(stream, bytes);
    for (auto &c : header) c ^= char(payload_key(entry.offset));
    return header;
}

struct Placeholder {
    std::string header;
    uint32_t blank_bytes{};
    bool sparse_pixels{};
};

Placeholder placeholder(std::istream &stream, const Entry &entry) {
    if (ends_with(entry.normalized, ".cv2")) {
        auto header = decode_header(stream, entry, 17);
        const auto bpp = number<uint8_t>(header, 0);
        const auto width = number<uint32_t>(header, 1), height = number<uint32_t>(header, 5);
        const auto pitch = number<uint32_t>(header, 9), alt_size = number<uint32_t>(header, 13);
        const auto stride = uint64_t(pitch) * (bpp == 24 ? 4 : bpp / 8);
        const auto rest = entry.length - 17;
        if ((bpp != 8 && bpp != 24 && bpp != 32) || !width || width > pitch || !height ||
            alt_size || !stride || height > rest / stride)
            throw std::runtime_error("Unsupported texture: " + entry.name);
        return {std::move(header), rest, true};
    }
    if (ends_with(entry.normalized, ".pal")) {
        auto header = decode_header(stream, entry, 1);
        if (!((header[0] == 16 && entry.length == 513) || (header[0] == 32 && entry.length == 1025)))
            throw std::runtime_error("Unsupported palette: " + entry.name);
        return {std::move(header), entry.length - 1};
    }
#ifndef FIGHTLAB_OFFLINE_IMPORTS
    if (ends_with(entry.normalized, ".cv3")) {
        auto header = decode_header(stream, entry, 22);
        const auto format = number<uint16_t>(header, 0), channels = number<uint16_t>(header, 2);
        const auto rate = number<uint32_t>(header, 4);
        const auto align = number<uint16_t>(header, 12), bits = number<uint16_t>(header, 14);
        if (format != 1 || (channels != 1 && channels != 2) || !rate || (bits != 8 && bits != 16) ||
            align != channels * bits / 8)
            throw std::runtime_error("Unsupported PCM format: " + entry.name);
        header.resize(18);
        append(header, uint32_t(align));
        header.append(align, char(bits == 8 ? 128 : 0));
        return {std::move(header), 0};
    }
#endif
    return {};
}

void write_payload(std::istream &source, std::ostream &target, const Entry &entry, uint32_t offset,
                   const Placeholder &body, std::vector<char> &buffer) {
    const auto key = payload_key(offset);
    if (!body.header.empty()) {
        for (char value : body.header) target.put(value ^ char(key));
        if (body.sparse_pixels) {
            // The archive decoder expands these zero file bytes to a uniform
            // placeholder. The original dimensions, stride and size stay intact.
            target.seekp(body.blank_bytes, std::ios::cur);
            return;
        }
        std::fill_n(buffer.data(), (std::min<size_t>)(body.blank_bytes, buffer.size()), char(key));
    } else {
        source.seekg(entry.offset);
    }
    const char transform = char(payload_key(entry.offset) ^ key);
    for (uint32_t remaining = body.header.empty() ? entry.length : body.blank_bytes; remaining;) {
        const auto chunk = (std::min<size_t>)(remaining, buffer.size());
        if (body.header.empty()) {
            source.read(buffer.data(), chunk);
            for (size_t i = 0; i < chunk; ++i) buffer[i] ^= transform;
        }
        target.write(buffer.data(), chunk);
        remaining -= uint32_t(chunk);
    }
}

void create_sparse_output(const fs::path &output) {
    const HANDLE file = CreateFileW(output.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create a private training archive");
    DWORD transferred;
    // Filesystems without sparse support still supply the same zero-filled gaps.
    DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &transferred, nullptr);
    CloseHandle(file);
}

void strip_archive(const fs::path &original, const fs::path &output, bool replay) {
    std::ifstream source(original, std::ios::binary);
    source.exceptions(std::ios::failbit | std::ios::badbit);
    auto entries = read_index(source, fs::file_size(original));
    entries.erase(std::remove_if(entries.begin(), entries.end(), [replay](const Entry &entry) {
        return removed(entry.normalized, replay);
    }), entries.end());

    uint32_t index_size = 0;
    for (const auto &entry : entries) index_size += 9 + uint32_t(entry.name.size());
    std::string header, index;
    append(header, uint16_t(entries.size()));
    append(header, index_size);
    create_sparse_output(output);
    std::ofstream target(output, std::ios::binary | std::ios::in);
    target.exceptions(std::ios::failbit | std::ios::badbit);
    target.write(header.data(), header.size());
    target.seekp(header.size() + index_size);

    std::map<std::pair<std::string, uint32_t>, uint32_t> generated;
    std::vector<char> buffer(1024 * 1024);
    for (const auto &entry : entries) {
        const auto body = placeholder(source, entry);
        const auto size = body.header.empty() ? entry.length : uint32_t(body.header.size()) + body.blank_bytes;
        const auto position = uint64_t(target.tellp());
        if (position + size > maxArchiveSize) throw std::runtime_error("Private archive exceeds the supported size");
        auto offset = uint32_t(position);
        if (body.header.empty()) {
            write_payload(source, target, entry, offset, body, buffer);
        } else {
            auto [item, inserted] = generated.emplace(std::make_pair(body.header, body.blank_bytes), offset);
            offset = item->second;
            if (inserted) write_payload(source, target, entry, offset, body, buffer);
        }
        append(index, offset);
        append(index, size);
        append(index, uint8_t(entry.name.size()));
        index += entry.name;
    }
    const auto archive_end = static_cast<uintmax_t>(target.tellp());
    cipher_index(index);
    target.seekp(header.size());
    target.write(index.data(), index.size());
    target.close();
    if (fs::file_size(output) != archive_end) fs::resize_file(output, archive_end);
}

std::string version(const fs::path &original, bool replay) {
#ifdef FIGHTLAB_TRIM_STARTUP_UI
    auto tag = std::string("trim-v5|") + original.u8string();
#else
    auto tag = std::string("trim-v3|") + original.u8string();
#endif
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    tag += "|no-effect-files";
#endif
    if (replay) tag += "|all-stock-stages";
    for (const auto name : archives) {
        const auto path = original / name;
        tag += '|';
        tag += std::to_string(fs::file_size(path));
        tag += ':';
        tag += std::to_string(fs::last_write_time(path).time_since_epoch().count());
    }
    return fightlab::sha256(tag);
}

class CacheLock {
  public:
    explicit CacheLock(const std::string &key) {
        const auto name = std::wstring(L"Local\\FightLabGame.Archive.") + std::wstring(key.begin(), key.end());
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!handle_) throw std::runtime_error("Cannot open the training archive cache lock");
        const auto state = WaitForSingleObject(handle_, INFINITE);
        if (state != WAIT_OBJECT_0 && state != WAIT_ABANDONED) {
            CloseHandle(handle_);
            throw std::runtime_error("Cannot acquire the training archive cache lock");
        }
    }
    ~CacheLock() { ReleaseMutex(handle_); CloseHandle(handle_); }
    CacheLock(const CacheLock &) = delete;
    CacheLock &operator=(const CacheLock &) = delete;
  private:
    HANDLE handle_{};
};

class StagedArchives {
  public:
    explicit StagedArchives(const fs::path &path) : path(path) {
        if (!fs::create_directory(path)) throw std::runtime_error("Training archive staging already exists");
    }
    ~StagedArchives() {
        std::error_code ignored;
        for (const auto archive : archives) fs::remove(path / archive, ignored);
        fs::remove(path / "th105", ignored);
        fs::remove(path, ignored);
    }
    const fs::path path;
};
}

fs::path prepare_training_archives(const fs::path &original, const fs::path &scratch, bool replay) {
    const auto key = version(original, replay);
    const auto cache = scratch / "training-archives";
    const auto ready = cache / key;
    if (!fs::exists(ready)) {
        CacheLock lock(key);
        if (!fs::exists(ready)) {
            fs::create_directories(cache);
            const auto id = std::to_string(GetCurrentProcessId()) + '-' + std::to_string(GetTickCount64());
            const StagedArchives staging(cache / ("staging-" + id));
            fs::create_directory(staging.path / "th105");
            for (const auto name : archives) strip_archive(original / name, staging.path / name, replay);
            if (version(original, replay) != key) throw std::runtime_error("Original archives changed during preparation");
            fs::rename(staging.path, ready);
        }
    }
    for (const auto name : archives)
        if (!fs::is_regular_file(ready / name) || fs::file_size(ready / name) < 6)
            throw std::runtime_error("Invalid private training archive cache");
    return ready;
}
