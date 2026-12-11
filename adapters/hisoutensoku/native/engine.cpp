#ifndef FIGHTLAB_GAME_ONLY
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <windows.h>
#include <bcrypt.h>
#include "engine.hpp"
#include "../../../framework/native/common.hpp"
#include "../../../framework/native/slots.hpp"
#include "../soku_live/battle_reward_mailbox.hpp"
#include "../soku_live/object_list_mailbox.hpp"
#include "../soku_live/stock_match.hpp"
#include "../soku_live/frame_ipc.hpp"
#include "../soku_live/fusion_base.hpp"
#include "../soku_gru_release/cognition_bundle.hpp"
#ifdef FIGHTLAB_GAME_ONLY
#include "../soku_live/worker_protocol.hpp"
#endif
#ifdef FIGHTLAB_MEMORY_JOURNAL
#include "../soku_live/runtime_journal.hpp"
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
namespace fightlab {
namespace {
constexpr char game_hash[] = "f0db93660ceb8635a1921e0ba4686fcfbd5c492311dee6ef7061b7bada16731e";
constexpr DWORD startup_timeout_ms = 120000, frame_timeout_ms = 20000;
void require(bool pass, const char *why) {
    if (!pass)
        throw std::runtime_error(why);
}
void wincheck(bool pass, const char *why) {
    if (!pass)
        throw std::system_error(int(GetLastError()), std::system_category(), why);
}
fs::path setting(const wchar_t *key, const fs::path &fallback) {
    auto value = _wgetenv(key);
    return fs::absolute(value && *value ? fs::path(value) : fallback);
}
std::string nonce() {
    std::array<unsigned char, 16> bits{};
    require(BCryptGenRandom(nullptr, bits.data(), ULONG(bits.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0,
            "RNG failed");
    std::string s;
    for (auto n : bits) {
        s += "0123456789abcdef"[n >> 4];
        s += "0123456789abcdef"[n & 15];
    }
    return s;
}
#ifndef FIGHTLAB_GAME_ONLY
struct Winsock {
    Winsock() {
        WSADATA w;
        require(WSAStartup(MAKEWORD(2, 2), &w) == 0, "Winsock startup failed");
    }
    ~Winsock() { WSACleanup(); }
};
struct Socket {
    SOCKET v = INVALID_SOCKET;
    ~Socket() {
        if (v != INVALID_SOCKET)
            closesocket(v);
    }
    void timeout(DWORD ms) {
        require(setsockopt(v, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms)) == 0 &&
                    setsockopt(v, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms)) == 0,
                "Configure game channel timeout");
    }
    int partial(char *buf, int bytes, bool writing, bool starting) {
        int n = writing ? send(v, buf, bytes, 0) : recv(v, buf, bytes, 0);
        if (n <= 0) {
            const int error = n ? WSAGetLastError() : 0;
            if (error == WSAETIMEDOUT)
                throw EngineTimeout(starting);
            throw std::runtime_error("Interrupted stock game transport, WSA " + std::to_string(error));
        }
        return n;
    }
    void transfer(void *buf, int bytes, bool writing = false, bool starting = false) {
        char *p = static_cast<char *>(buf);
        while (bytes) {
            int n = partial(p, bytes, writing, starting);
            p += n;
            bytes -= n;
        }
    }
};
#endif
struct Handle {
    HANDLE v = nullptr;
    ~Handle() {
        if (v && v != INVALID_HANDLE_VALUE)
            CloseHandle(v);
    }
};
#ifndef FIGHTLAB_GAME_ONLY
// LINK embeds the producer's original DLL name in its PE32 export directory.
// League artifacts retain that directory after the file is renamed to its digest.
// SEC_IMAGE_NO_EXECUTE lets Windows validate/map RVAs without loading a game DLL.
std::string bridge_export_name(const fs::path &bridge) {
    Handle file{CreateFileW(bridge.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    if (file.v==INVALID_HANDLE_VALUE) {
        file.v=nullptr;
        throw std::runtime_error("Cannot open direct game bridge metadata");
    }
    Handle image{CreateFileMappingW(file.v,nullptr,PAGE_READONLY|SEC_IMAGE_NO_EXECUTE,0,0,nullptr)};
    wincheck(image.v!=nullptr,"Map direct game bridge metadata");
    struct View {
        const uint8_t *base;
        ~View() { if (base) UnmapViewOfFile(base); }
    } view{static_cast<const uint8_t *>(MapViewOfFile(image.v,FILE_MAP_READ,0,0,0))};
    wincheck(view.base!=nullptr,"Read direct game bridge metadata");
    const auto *dos=reinterpret_cast<const IMAGE_DOS_HEADER *>(view.base);
    require(dos->e_magic==IMAGE_DOS_SIGNATURE && dos->e_lfanew>0,"Invalid bridge DOS header");
    const auto *pe=reinterpret_cast<const IMAGE_NT_HEADERS32 *>(view.base+dos->e_lfanew);
    require(pe->Signature==IMAGE_NT_SIGNATURE && pe->FileHeader.Machine==IMAGE_FILE_MACHINE_I386 &&
            pe->OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
            pe->OptionalHeader.NumberOfRvaAndSizes>IMAGE_DIRECTORY_ENTRY_EXPORT,"Expected a Win32 bridge DLL");
    const auto size=pe->OptionalHeader.SizeOfImage;
    const auto directory=pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    require(directory.VirtualAddress && directory.Size>=sizeof(IMAGE_EXPORT_DIRECTORY) &&
            directory.VirtualAddress<size && directory.Size<=size-directory.VirtualAddress,"Invalid bridge exports");
    const auto *exports=reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(view.base+directory.VirtualAddress);
    const size_t end=size_t(directory.VirtualAddress)+directory.Size;
    require(exports->Name>=directory.VirtualAddress && exports->Name<end,"Invalid bridge export name");
    const char *name=reinterpret_cast<const char *>(view.base+exports->Name);
    const auto length=strnlen(name,end-exports->Name);
    require(length && length<end-exports->Name,"Unterminated bridge export name");
    return {name,length};
}
#endif
struct StartupPermit {
    HANDLE semaphore{};
    explicit StartupPermit(bool training) {
        if (!training) return;
        // Only cold boots share this permit. Active matches retain their independent machine slots.
        static const LONG limit = [] {
            const auto *setting = _wgetenv(L"FIGHTLAB_STARTUP_LIMIT");
            if (!setting || !*setting)
                return std::clamp<LONG>(static_cast<LONG>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)),
                                        1L, static_cast<LONG>(MachineSlot::maximum));
            wchar_t *end = nullptr;
            const auto value = std::wcstol(setting, &end, 10);
            require(end != setting && !*end && value >= 1 && value <= MachineSlot::maximum,
                    "FIGHTLAB_STARTUP_LIMIT must be 1..32");
            return value;
        }();
        static Handle pool{CreateSemaphoreW(nullptr, limit, limit, nullptr)};
        wincheck(pool.v != nullptr, "Create training startup gate");
        wincheck(WaitForSingleObject(pool.v, INFINITE) == WAIT_OBJECT_0, "Reserve training startup permit");
        semaphore = pool.v;
    }
    ~StartupPermit() {
        if (semaphore) ReleaseSemaphore(semaphore, 1, nullptr);
    }
};
struct Desktop {
    HDESK v = nullptr;
    ~Desktop() {
        if (v)
            CloseDesktop(v);
    }
};
struct GameDir {
    fs::path path;
    ~GameDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};
struct Order {
    bool operator()(const std::wstring &a, const std::wstring &b) const {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    }
};
std::vector<wchar_t> environment(const std::map<std::wstring, std::wstring> &overrides) {
    std::map<std::wstring, std::wstring, Order> vars;
    auto *original = GetEnvironmentStringsW();
    wincheck(original != nullptr, "Environment block");
    for (auto p = original; *p; p += wcslen(p) + 1) {
        std::wstring s(p);
        auto pos = s.find(L'=', 1);
        if (pos != s.npos)
            vars[s.substr(0, pos)] = s.substr(pos + 1);
    }
    FreeEnvironmentStringsW(original);
    vars.erase(L"SOKU_ENGINE_REPLAY");
    vars.erase(L"FIGHTLAB_STOCK_LUNATIC");
    vars.erase(L"FIGHTLAB_FRAME_IPC");
    vars.erase(L"FIGHTLAB_PERSISTENT_WORKER");
    vars.erase(L"FIGHTLAB_REPLAY_CAPTURE");
    vars.erase(L"SOKU_PRACTICE_TRACE");
    vars.erase(L"FIGHTLAB_PROJECTILES");
    vars.erase(L"FIGHTLAB_DENSE_PROJECTILES");
    vars.erase(L"FIGHTLAB_COMBAT_FEATURES");
    vars.erase(L"FIGHTLAB_REWARD_EVENTS");
    vars.erase(L"FIGHTLAB_TACTICAL_EVENTS");
    for (const auto &kv : overrides)
        vars[kv.first] = kv.second;
    std::vector<wchar_t> out;
    for (const auto &[k, v] : vars) {
        auto line = k + L"=" + v;
        out.insert(out.end(), line.begin(), line.end());
        out.push_back(0);
    }
    out.push_back(0);
    return out;
}
bool link_private_copy(const fs::path &src, const fs::path &target, const fs::path &cache,
                       const std::string &key, const std::string *image_hash = nullptr) {
    const auto shared = cache / key;
    if (!fs::exists(shared)) {
        // A cold 32-worker start used to copy the same gigabyte archive 32 times.
        const auto name = L"Local\\FightLab.Asset." + std::wstring(key.begin(), key.end());
        Handle writer{CreateMutexW(nullptr, FALSE, name.c_str())};
        wincheck(writer.v != nullptr, "Open private asset cache lock");
        const auto wait = WaitForSingleObject(writer.v, INFINITE);
        wincheck(wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED, "Lock private asset cache");
        try {
            if (!fs::exists(shared)) {
                const auto tmp = cache / nonce();
                try {
                    fs::copy_file(src, tmp);
                    if (image_hash)
                        require(sha256_file(tmp) == *image_hash, "Game image changed during staging");
                    fs::rename(tmp, shared);
                } catch (...) {
                    std::error_code ignored;
                    fs::remove(tmp, ignored);
                    throw;
                }
            }
        } catch (...) {
            ReleaseMutex(writer.v);
            throw;
        }
        ReleaseMutex(writer.v);
    }
    require(fs::file_size(shared) == fs::file_size(src), "Corrupt stock asset cache");
    std::error_code ec;
    fs::create_hard_link(shared, target, ec);
    if (ec)
        fs::copy_file(shared, target);
    return !ec;
}
void copy_archive(const fs::path &src, const fs::path &target, const fs::path &cache) {
    const auto key = sha256(src.u8string() + ":" + std::to_string(fs::file_size(src)) + ":" +
                            std::to_string(fs::last_write_time(src).time_since_epoch().count()));
    link_private_copy(src, target, cache, key);
}
void link_prepared_archive(const fs::path &src, const fs::path &target) {
    std::error_code error;
    fs::create_hard_link(src, target, error);
    if (error) fs::copy_file(src, target);
}
bool same_file(const BY_HANDLE_FILE_INFORMATION &a, const BY_HANDLE_FILE_INFORMATION &b) {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow;
}
std::string source_image_hash(const fs::path &src) {
    // The short read lease prevents a writer or rename during the version check and hash.
    Handle file{CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (file.v == INVALID_HANDLE_VALUE) return sha256_file(src);
    FILE_BASIC_INFO times{};
    BY_HANDLE_FILE_INFORMATION identity{};
    if (!GetFileInformationByHandle(file.v, &identity) ||
        !GetFileInformationByHandleEx(file.v, FileBasicInfo, &times, sizeof(times)) ||
        !times.ChangeTime.QuadPart || !(identity.nFileIndexHigh || identity.nFileIndexLow))
        return sha256_file(src);
    struct Version {
        BY_HANDLE_FILE_INFORMATION identity{};
        FILE_BASIC_INFO times{};
        std::string hash;
    };
    static std::mutex mutex;
    static std::map<fs::path, Version> versions;
    std::lock_guard<std::mutex> lock(mutex);
    auto &version = versions[src];
    if (version.hash.empty() || !same_file(identity, version.identity) ||
        times.ChangeTime.QuadPart != version.times.ChangeTime.QuadPart ||
        times.CreationTime.QuadPart != version.times.CreationTime.QuadPart ||
        times.LastWriteTime.QuadPart != version.times.LastWriteTime.QuadPart ||
        identity.nFileSizeHigh != version.identity.nFileSizeHigh ||
        identity.nFileSizeLow != version.identity.nFileSizeLow)
        version = {identity, times, sha256_file(src)};
    return version.hash;
}
void verify_private_image(const fs::path &target, const fs::path &shared, const std::string &digest) {
    // All match-local links refer to this same verified private file. Keep its contents
    // read-only until the host exits while allowing session links to be created and removed.
    Handle opened{CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr)};
    wincheck(opened.v != INVALID_HANDLE_VALUE, "Open staged game image");
    BY_HANDLE_FILE_INFORMATION identity{};
    wincheck(GetFileInformationByHandle(opened.v, &identity) != 0, "Identify staged game image");
    struct Pinned {
        Handle file;
        BY_HANDLE_FILE_INFORMATION identity{};
    };
    static std::mutex mutex;
    static std::map<fs::path, Pinned> images;
    std::lock_guard<std::mutex> lock(mutex);
    auto &image = images[shared];
    if (image.file.v && (identity.nFileIndexHigh || identity.nFileIndexLow) &&
        same_file(identity, image.identity)) return;
    require(sha256_file(target) == digest, "Private game image hash mismatch");
    std::swap(image.file.v, opened.v);
    image.identity = identity;
}
void stage_image(const fs::path &src, const fs::path &target, const fs::path &cache,
                 const char *expected = nullptr) {
    const auto digest = source_image_hash(src);
    require(!expected || digest == expected, "Stock 1.10a game build mismatch");
    const auto key = "image-" + digest;
    if (link_private_copy(src, target, cache, key, &digest))
        verify_private_image(target, cache / key, digest);
    else
        require(sha256_file(target) == digest, "Private game image hash mismatch");
}
#ifdef FIGHTLAB_GAME_ONLY
void stage_prepared_image(const fs::path &src, const fs::path &target, const char *expected) {
    link_prepared_archive(src, target);
    verify_private_image(target, src, expected);
}
#endif
#if defined(FIGHTLAB_CPU_RESOURCES) && !defined(FIGHTLAB_PACKED_STOCK_SHA256)
void stage_cpu_game(const fs::path &src, const fs::path &target) {
    // These on-disk import names belong to the pinned original 1.10a image.
    // Patch only the new private copy, never an archive cache link or installation.
    fs::copy_file(src, target);
    require(sha256_file(target) == game_hash, "Stock 1.10a game build mismatch");
    std::fstream image(target, std::ios::in | std::ios::out | std::ios::binary);
    image.exceptions(std::ios::failbit | std::ios::badbit);
    const auto redirect = [&image](std::streamoff offset, std::string_view name) {
        std::string original(name.size(), '\0');
        image.seekg(offset);
        image.read(original.data(), std::streamsize(original.size()));
        require(original == name, "Unexpected private game import name");
        std::string replacement = "flrt.dll";
        replacement.resize(name.size(), '\0');
        image.seekp(offset);
        image.write(replacement.data(), std::streamsize(replacement.size()));
    };
    redirect(0x4815d6, std::string_view("d3dx9_33.dll", 13));
    redirect(0x4815f6, std::string_view("d3d9.dll", 9));
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    redirect(0x48151c, std::string_view("WINMM.dll", 10));
    redirect(0x481600, std::string_view("WS2_32.dll", 11));
    constexpr char private_hash[] = "4d2c9aa61fab30470de4708cbac2ab349f0d4c07552c67238686e8c2c8f5d81e";
#else
    constexpr char private_hash[] = "50c74b9184ffd53c59b44c359ce0f0a7c9bc18ffbe0f3ada5bcfeca0f6217789";
#endif
    image.close();
    require(sha256_file(target) == private_hash, "Private CPU game image hash mismatch");
}
#endif
#pragma pack(push, 1)
struct Fighter {
    uint32_t character;
    float x, y;
    uint32_t move, move_frame;
    int32_t hp, spirit, direction;
    uint32_t held;
};
struct State {
    char magic[4];
    uint32_t seq, tick, phase, round;
    uint16_t applied[2], wins[2];
    Fighter fighters[2];
};
struct Stamped {
    uint64_t update, observed, applied_update, accepted, readback;
    State state;
};
struct Command {
    char magic[4];
    uint32_t seq;
    uint16_t keys[2];
};
struct Reply {
    char tag[4];
    Stamped stamped;
    fightlab_stock::Evidence proof;
};
#pragma pack(pop)
static_assert(sizeof(Stamped) == 140 && sizeof(Command) == 12);
static_assert(sizeof(Reply) == 160);
bool legal(uint16_t a) { return a < 1024 && (a & 3) != 3 && (a & 12) != 12; }
fightlab_fusion::FighterBase observe(const Fighter &f) {
    return fightlab_fusion::fighter_base(f.character,f.x,f.y,f.move,f.move_frame,f.hp,f.spirit,f.direction);
}
} // namespace

struct Engine::Impl {
    MachineSlot reservation;
#ifndef FIGHTLAB_GAME_ONLY
    Winsock network;
#endif
    GameDir session;
    Desktop desktop;
    Handle job, process;
#ifndef FIGHTLAB_GAME_ONLY
    Socket channel;
#endif
    fightlab_ipc::FrameMailbox mailbox;
    battle_reward::Mailbox reward_mailbox;
    battle_reward::TacticalMailbox tactical_mailbox;
    soku_list::Mailbox object_mailbox;
    soku_list::PolicyRowsMailbox policy_rows;
#ifdef FIGHTLAB_MEMORY_JOURNAL
    fightlab_ipc::RuntimeJournal memory_journal;
#endif
    bool use_mailbox = false;
    bool expect_fusion = false;
    bool expect_player_cognition = false;
    bool expect_god = false;
    const bool expect_rewards;
    const bool expect_tactical;
#ifdef FIGHTLAB_GAME_ONLY
    bool persistent_worker = false;
#endif
    std::array<Frame, 2> frames{};
    unsigned active_frame{};
    StartupTiming startup;
    std::array<int, 2> roles;
    int stock_seat;
    bool replay{};
    Impl(int a, int b, int stock, bool rewards, bool tactical)
        : expect_rewards(rewards || tactical), expect_tactical(tactical), roles{a, b}, stock_seat(stock) {}
    ~Impl() {
        if (process.v && WaitForSingleObject(process.v, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process.v, 0);
            WaitForSingleObject(process.v, 5000);
        }
    }
    void start(uint32_t seed, const fs::path &actor, const fs::path &bridge, uint64_t enqueued,
               const fs::path &session_parent, const EngineFiles *files,const fs::path &god_scripts) {
        const auto preparing = Engine::qpc();
        const double ticks = static_cast<double>(Engine::frequency());
        startup.queue_seconds = (preparing - enqueued) / ticks;
        require(roles[0] >= 0 && roles[1] >= 0 && roles[0] < 20 && roles[1] < 20, "Role outside stock roster");
        require(stock_seat == -1 || stock_seat == fightlab_stock::p2, "Stock VS COM supports only P2 CPU");
        require(stock_seat < 0 || actor.empty(), "Production P2 probe conflicts with stock P2 CPU");
        require(actor.empty() || bridge.empty(), "Production P2 probe requires its dedicated bridge");
        auto root = workspace_root(), product = root / "workspace/competitive-native";
        auto exe = files ? files->original_exe :
            setting(L"FIGHTLAB_SOKU_EXE", fs::u8path(u8"D:/ChatGPT/12.3东方非想天则/th123/th123.exe"));
        auto bootstrap = files ? files->bootstrap :
            setting(L"FIGHTLAB_SOKU_PACKAGE", L"D:/ChatGPT/soku_replay_lab/publish/SokuArena32-20261128-NoAudio") /
            "native/HeadlessBootstrap.dll";
        auto scratch = files ? files->scratch : product / "arena";
        fs::create_directories(scratch / "assets");
        auto id = nonce();
        auto private_dir = (session_parent.empty() ? scratch : session_parent) / ("match-" + id);
        require(fs::create_directory(private_dir), "Private arena collision");
        session.path = private_dir;
        auto src = exe.parent_path();
        const bool prepared = files && !files->archives.empty();
        auto archives = prepared ? files->archives : src;
        auto game = private_dir / "game";
        auto stage_archive = [&](const fs::path &name) {
            if (prepared) link_prepared_archive(archives / name, game / name);
            else copy_archive(archives / name, game / name, scratch / "assets");
        };
        fs::create_directories(game / "modules/HeadlessPracticeAi");
#ifdef FIGHTLAB_GAME_ONLY
        replay = files && !files->replay.empty();
        if (replay) {
            require(stock_seat < 0 && !files->persistent_worker, "Replay requires a read-only standalone worker");
            fs::copy_file(files->replay, game / "input.rep");
        }
#endif
#ifdef FIGHTLAB_PACKED_STOCK_SHA256
        require(files && !files->packed_stock.empty(), "Missing compact game image");
        stage_prepared_image(files->packed_stock, game / "th123.exe", FIGHTLAB_PACKED_STOCK_SHA256);
#elif defined(FIGHTLAB_CPU_RESOURCES)
        stage_cpu_game(exe, game / "th123.exe");
#else
        stage_image(exe, game / "th123.exe", scratch / "assets", game_hash);
#endif
        for (auto n : {"th123a.dat", "th123b.dat", "th123c.dat"})
            stage_archive(n);
        for (auto n : {"config123.dat", "score123.dat"})
            fs::copy_file(src / n, game / n);
#ifndef FIGHTLAB_CPU_RESOURCES
        if (fs::exists(src / "d3dx9_33.dll"))
            stage_image(src / "d3dx9_33.dll", game / "d3dx9_33.dll", scratch / "assets");
#endif
        fs::copy(src / "profile", game / "profile", fs::copy_options::recursive);
        if (fs::exists(archives / "th105")) {
            fs::create_directory(game / "th105");
            for (auto n : {"th105a.dat", "th105b.dat", "th105c.dat"})
                stage_archive(fs::path("th105") / n);
            std::ofstream(game / "configex123.ini") << "[th105path]\npath=.\\th105\n";
        }
        auto mod = game / "modules/HeadlessPracticeAi";
        fs::path native = "win32";
        bool use_combat = false;
#ifdef FIGHTLAB_FUSION_BRIDGE
        expect_fusion = files && ((files->persistent_worker && stock_seat == fightlab_stock::p2) || files->replay_fusion);
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
        use_combat = files && files->persistent_worker && stock_seat == fightlab_stock::p2;
#endif
#ifndef FIGHTLAB_GAME_ONLY
        if (!bridge.empty()) {
            const auto identity=bridge_export_name(bridge);
            use_combat=identity=="SokuCombat.dll";
            expect_god=identity=="SokuGod.dll";
            require(expect_god==!god_scripts.empty(),"God AI bridge and script binding mismatch");
            expect_fusion=identity=="SokuFusion.dll" || expect_god;
        }
        if (!actor.empty()) {
            std::array<char, 8> magic{};
            std::ifstream weights(actor / "policy.bin", std::ios::binary);
            require(bool(weights.read(magic.data(), magic.size())), "Missing probe policy header");
            use_combat = std::memcmp(magic.data(), "FLCV601", 8) == 0;
            expect_fusion = std::memcmp(magic.data(), "FLCV70", 6) == 0 && magic[6] >= '1' && magic[6] <= '6' && !magic[7];
            if (expect_fusion) {
                native = "win32-fusion-v7";
                require(fs::is_regular_file(native_runtime_file(native / "ReleaseProbe.dll")), "Missing fusion release probe");
            }
            const fs::path combat_native = "win32-combat-v6";
            if (use_combat && fs::is_regular_file(native_runtime_file(combat_native / "ReleaseProbe.dll"))) native = combat_native;
        }
#endif
#ifdef FIGHTLAB_CPU_RESOURCES
        require(!bridge.empty(), "The CPU game requires its bundled bridge");
#ifdef FIGHTLAB_GAME_ONLY
        stage_prepared_image(bootstrap, game / "flrt.dll", FIGHTLAB_BOOTSTRAP_SHA256);
        stage_prepared_image(bridge, mod / "PracticeAi.dll", FIGHTLAB_BRIDGE_SHA256);
#else
        stage_image(bootstrap, game / "flrt.dll", scratch / "assets");
        stage_image(bridge, mod / "PracticeAi.dll", scratch / "assets");
#endif
#else
        if (bridge.empty()) {
            fs::copy_file(bootstrap, game / "d3d9.dll");
            fs::copy_file(native_runtime_file(native / (actor.empty() ? "SokuLive.dll" : "ReleaseProbe.dll")),
                          mod / "PracticeAi.dll");
        } else {
            // Give concurrent trainers the same verified, read-only DLL images.
            // Windows can reuse their image pages across the private game directories.
#ifdef FIGHTLAB_GAME_ONLY
            stage_prepared_image(bootstrap, game / "d3d9.dll", FIGHTLAB_BOOTSTRAP_SHA256);
            stage_prepared_image(bridge, mod / "PracticeAi.dll", FIGHTLAB_BRIDGE_SHA256);
#else
            stage_image(bootstrap, game / "d3d9.dll", scratch / "assets");
            stage_image(bridge, mod / "PracticeAi.dll", scratch / "assets");
#endif
        }
#endif
        if (!actor.empty()) {
            for (auto name : {"FightLabCompetitive.dll", "policy.bin"})
                fs::copy_file(actor / name, mod / name);
            const auto bundle=hisoutensoku::player::bundle;
            if(fs::is_directory(actor/bundle)) {
                fs::create_directory(mod/bundle);
                for(const auto& entry:fs::directory_iterator(actor/bundle)) {
                    require(entry.is_regular_file(),"Non-file in frozen cognition bundle");
                    fs::copy_file(entry.path(),mod/bundle/entry.path().filename());
                }
                expect_player_cognition=roles[1]==5;
            }
        }
        std::wstring bootstrap_port = L"0";
#ifndef FIGHTLAB_GAME_ONLY
        Socket listener;
        listener.v = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(listener.v != INVALID_SOCKET && bind(listener.v, (sockaddr *)&addr, sizeof(addr)) == 0 &&
                    listen(listener.v, 2) == 0,
                "Could not bind local game channel");
        int addrlen = sizeof(addr);
        require(getsockname(listener.v, (sockaddr *)&addr, &addrlen) == 0, "Game listener port unreadable");
        bootstrap_port = std::to_wstring(ntohs(addr.sin_port));
#endif
        auto token = nonce();
        std::wstring name = L"SokuTraining-" + std::wstring(id.begin(), id.end());
        std::map<std::wstring, std::wstring> settings{{L"SOKU_PRACTICE_DESKTOP", name},
                         {L"FIGHTLAB_PROJECTILES", L"1"},
                         {L"FIGHTLAB_DENSE_PROJECTILES", L"1"},
                         {L"SOKU_ENGINE_PORT", bootstrap_port},
                         {L"SOKU_ENGINE_TOKEN", std::wstring(token.begin(), token.end())},
                         {L"SOKU_PRACTICE_SELF_PLAY", L"1"},
                         {L"SOKU_PRACTICE_CASE", std::to_wstring(roles[0]) + L" " + std::to_wstring(roles[1]) +
                                                     L" " + std::to_wstring(seed)}};
        if (use_combat) settings[L"FIGHTLAB_COMBAT_FEATURES"] = L"1";
        if (expect_fusion) {
            settings[L"FIGHTLAB_FUSION_FEATURES"] = L"1";
            require(object_mailbox.open(token,true),"Cannot create adapter object list mailbox");
            policy_rows.open(token,true);
        }
        if (expect_god) settings[L"FIGHTLAB_GOD_SCRIPTS"] = god_scripts.wstring();
        if (expect_rewards) {
            require(reward_mailbox.open(token, true), "Create the private battle reward mailbox");
            settings[L"FIGHTLAB_REWARD_EVENTS"] = L"1";
        }
        if (expect_tactical) {
            require(tactical_mailbox.open(token,true),"Create the private tactical reward mailbox");
            settings[L"FIGHTLAB_TACTICAL_EVENTS"]=L"1";
        }
#ifdef FIGHTLAB_MEMORY_JOURNAL
        require(memory_journal.open(token, true), "Create the standalone game journal");
#else
        settings[L"SOKU_PRACTICE_TRACE"] = (private_dir / "engine.log").wstring();
#endif
        if (stock_seat == fightlab_stock::p2)
            settings[L"FIGHTLAB_STOCK_LUNATIC"] = L"P2";
        const bool offer_mailbox = !bridge.empty() && mailbox.open(token,true,false,false,expect_fusion);
#ifdef FIGHTLAB_GAME_ONLY
        require(offer_mailbox && mailbox.adaptiveAvailable(), "Create the standalone game mailbox");
        mailbox.enableAdaptive();
        use_mailbox = true;
        persistent_worker = files && files->persistent_worker;
        if (persistent_worker) settings[L"FIGHTLAB_PERSISTENT_WORKER"] = L"1";
        if (replay) settings[L"FIGHTLAB_REPLAY_CAPTURE"] = L"1";
#endif
        if (offer_mailbox)
            settings[L"FIGHTLAB_FRAME_IPC"] = L"1";
        auto env = environment(settings);
        desktop.v = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, 0x1ff, nullptr);
        wincheck(desktop.v != nullptr, "Create private desktop");
        job.v = CreateJobObjectW(nullptr, nullptr);
        wincheck(job.v != nullptr, "Create game job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        wincheck(SetInformationJobObject(job.v, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) !=
                     0,
                 "Configure game job");
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.lpDesktop = name.data();
        PROCESS_INFORMATION pi{};
        auto application = game / "th123.exe";
        auto line = L"\"" + application.wstring() + L"\"";
        const auto launching = Engine::qpc();
        startup.prepare_seconds = (launching - preparing) / ticks;
        wincheck(CreateProcessW(application.c_str(), line.data(), nullptr, nullptr, FALSE,
                                CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, env.data(), game.c_str(), &si,
                                &pi) != 0,
                 "Start private stock game");
        process.v = pi.hProcess;
        Handle thread;
        thread.v = pi.hThread;
        wincheck(AssignProcessToJobObject(job.v, process.v) != 0, "Own game process");
        wincheck(ResumeThread(thread.v) != DWORD(-1), "Start game thread");
#ifdef FIGHTLAB_GAME_ONLY
        receive_initial_frame();
        startup.first_frame_seconds = (Engine::qpc() - launching) / ticks;
#else
        auto deadline = GetTickCount64() + startup_timeout_ms;
        auto remaining_startup = [&]() -> DWORD {
            const auto now = GetTickCount64();
            if (now >= deadline) throw EngineTimeout(true);
            return static_cast<DWORD>(deadline - now);
        };
        while (GetTickCount64() < deadline) {
            require(WaitForSingleObject(process.v, 0) == WAIT_TIMEOUT,
                    "Original game exited before connection");
            fd_set readables;
            FD_ZERO(&readables);
            FD_SET(listener.v, &readables);
            timeval wait{0, 250000};
            int ready = select(0, &readables, nullptr, nullptr, &wait);
            require(ready != SOCKET_ERROR, "Wait for game");
            if (!ready)
                continue;
            channel.v = accept(listener.v, nullptr, nullptr);
            require(channel.v != INVALID_SOCKET, "Accept game");
            int yes = 1;
            channel.timeout(remaining_startup());
            setsockopt(channel.v, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof(yes));
            std::array<char, 36> hello{};
            channel.transfer(hello.data(), 36, false, true);
            require(!memcmp(hello.data() + 4, token.data(), token.size()), "Private game handshake mismatch");
            if (offer_mailbox && mailbox.adaptiveAvailable() && !memcmp(hello.data(), "FLM2", 4)) {
                mailbox.enableAdaptive();
                use_mailbox = true;
            } else {
                use_mailbox = offer_mailbox && !memcmp(hello.data(), "FLM1", 4);
                require(use_mailbox || !memcmp(hello.data(), "FLH1", 4), "Private game handshake mismatch");
            }
            const auto connected = Engine::qpc();
            startup.bootstrap_seconds = (connected - launching) / ticks;
            const auto first_frame_timeout = remaining_startup();
            if (!use_mailbox) channel.timeout(first_frame_timeout);
            receive(nullptr, 0, first_frame_timeout);
            if (!use_mailbox) channel.timeout(frame_timeout_ms);
            startup.first_frame_seconds = (Engine::qpc() - connected) / ticks;
            return;
        }
        throw EngineTimeout(true);
#endif
    }
#ifdef FIGHTLAB_GAME_ONLY
    void receive_initial_frame() {
        try {
            receive(nullptr, 0, startup_timeout_ms);
        } catch (const std::exception &error) {
            std::string detail = error.what();
            DWORD exit_code = STILL_ACTIVE;
            if (GetExitCodeProcess(process.v, &exit_code) && exit_code != STILL_ACTIVE) {
                char code[16]{};
                std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(exit_code));
                detail += std::string("; stock exit=") + code;
            }
            const auto diagnostics = journal();
            if (!diagnostics.empty()) detail += '\n' + diagnostics;
            throw std::runtime_error(detail);
        }
    }
#endif
    std::string journal() const {
#ifdef FIGHTLAB_MEMORY_JOURNAL
        return memory_journal.text();
#else
        std::ifstream log(session.path / "engine.log");
        return {std::istreambuf_iterator<char>(log), {}};
#endif
    }
    void receive(const Command *sent, uint64_t submitted, DWORD timeout = frame_timeout_ms) {
        const bool stock = stock_seat == fightlab_stock::p2;
#ifdef FIGHTLAB_GAME_ONLY
        const bool standalone_versus = !stock;
#else
        const bool standalone_versus = false;
#endif
        using ProjectileWire = decltype(Frame::projectiles);
        using DenseWire = decltype(Frame::dense_projectiles);
        using CombatWire = decltype(Frame::combat_features);
        using FusionWire = decltype(Frame::fusion_features);
        using ContactCounters = decltype(Frame::graze_events);
        constexpr auto dense_bytes = sizeof(DenseWire) + 3 * sizeof(ContactCounters);
        static_assert(sizeof(ProjectileWire) == 128);
        static_assert(sizeof(DenseWire) == 896 && dense_bytes == 920);
        static_assert(sizeof(CombatWire) == 816 && sizeof(CombatWire) <= dense_bytes);
        const int base_size = stock || standalone_versus ? sizeof(Reply) : offsetof(Reply, proof);
        static_assert(sizeof(Reply)+sizeof(FusionWire)+sizeof(CombatWire)+dense_bytes==fightlab_ipc::fusion_capacity);
        std::array<char, fightlab_ipc::fusion_capacity> buffer;
        char *bytes = buffer.data();
        int got = 0;
#ifndef FIGHTLAB_GAME_ONLY
        if (use_mailbox) {
#endif
            size_t received = 0;
            auto status = mailbox.receive(bytes, buffer.size(), received, true, timeout, process.v);
            if (status == WAIT_TIMEOUT) throw EngineTimeout(!sent);
            require(status == WAIT_OBJECT_0 && received >= 4, "Private game frame mailbox interrupted");
            got = static_cast<int>(received);
#ifndef FIGHTLAB_GAME_ONLY
        } else {
            got = channel.partial(bytes, base_size, false, !sent);
        }
        if (got < 4) {
            channel.transfer(bytes + got, 4 - got, false, !sent);
            got = 4;
        }
#endif
        const bool error = !memcmp(bytes, "FLE1", 4);
        const bool god = !memcmp(bytes,"FLG1",4);
        const bool player_cognition=!memcmp(bytes,"FLP7",4);
        require(error || player_cognition==expect_player_cognition,"Player cognition probe signature mismatch");
        require(error || god==expect_god,"God AI controller signature mismatch");
        const bool fusion = god || player_cognition || !memcmp(bytes, stock ? "FLC5" : replay ? "FLR7" : "FLT7", 4);
        require(error || fusion == expect_fusion,"Fusion game bridge/protocol mismatch");
        const bool legacy_duel = fusion && !stock && !replay;
        const bool combat = legacy_duel || !memcmp(bytes, stock ? "FLC4" : "FLT6", 4);
        const bool dense = legacy_duel || !memcmp(bytes, stock ? "FLC3" : "FLT5", 4);
        const bool has_projectiles = combat || dense || !memcmp(bytes, stock ? "FLC2" : "FLT4", 4);
        const char *mode = stock ? "FLC1" : replay ? "FLR2" : standalone_versus ? "FLD1" : "FLT3";
        require(error || fusion || has_projectiles || !memcmp(bytes, mode, 4),
                "Private game mode/protocol mismatch");
        const int extension_size = int((fusion ? sizeof(FusionWire) : 0) + (combat ? sizeof(CombatWire) : 0) +
            (dense ? dense_bytes : 0) + (has_projectiles && !dense && !combat ? sizeof(ProjectileWire) : 0));
        std::array<uint16_t,2> player_receipt{};
        const int expected = error ? 132 : base_size + extension_size + (god?sizeof(uint16_t):0) +
            (player_cognition?sizeof(player_receipt):0);
        require(use_mailbox ? got == expected : got <= expected, "Invalid private game packet length");
#ifndef FIGHTLAB_GAME_ONLY
        channel.transfer(bytes + got, expected - got, false, !sent);
#endif
        if (error)
            throw std::runtime_error(std::string(bytes + 4, strnlen(bytes + 4, 128)));
        Reply reply{};
        std::memcpy(&reply, bytes, base_size);
        const auto &packet = reply.stamped;
        const auto &s = packet.state;
        const Frame &current = frames[active_frame];
        Frame &f = frames[active_frame ^ 1u];
        if(player_cognition) std::memcpy(player_receipt.data(),bytes+base_size+extension_size,sizeof(player_receipt));
        if(god){
            uint16_t suggested;
            std::memcpy(&suggested,bytes+base_size+extension_size,sizeof(suggested));
            require(legal(suggested),"Illegal God AI script action");
            f.god_p2_keys=suggested;
        }
        require(!sent || (has_projectiles == current.projectiles_available && dense == current.dense_projectiles_available &&
                          combat == current.combat_features_available), "Observation version changed mid-game");
        f.combat_features_available = combat;
        f.fusion_features_available = fusion;
        f.fusion_measured = fusion && s.phase == 2;
        f.projectiles_available = has_projectiles;
        f.dense_projectiles_available = dense;
        const char *extension=bytes+base_size;
        if (fusion) {
            std::memcpy(f.fusion_features.data(),extension,sizeof(FusionWire));
            extension+=sizeof(FusionWire);
            for (const auto &seat : f.fusion_features)
                for (float value : seat) require(std::isfinite(value),"Nonfinite fusion observation");
        }
        if (combat) {
            std::memcpy(f.combat_features.data(),extension,sizeof(CombatWire));
            extension+=sizeof(CombatWire);
            for (size_t seat = 0; seat != f.combat_features.size(); ++seat) {
                for (float value : f.combat_features[seat])
                    require(std::isfinite(value), "Nonfinite combat observation");
                std::copy_n(f.combat_features[seat].begin(), f.projectiles[seat].size(), f.projectiles[seat].begin());
            }
        }
        if (dense) {
            std::memcpy(f.dense_projectiles.data(),extension,sizeof(DenseWire));
            const char *outcomes = extension + sizeof(DenseWire);
            for (auto *counter : {&f.graze_events, &f.projectile_blocks, &f.projectile_hits}) {
                std::memcpy(counter->data(), outcomes, sizeof(ContactCounters));
                outcomes += sizeof(ContactCounters);
            }
            for (size_t i = 0; i < f.dense_projectiles.size(); ++i) {
                for (float v : f.dense_projectiles[i]) require(std::isfinite(v), "Nonfinite dense projectile observation");
                std::copy_n(f.dense_projectiles[i].begin(), f.projectiles[i].size(), f.projectiles[i].begin());
                require(!sent || (f.graze_events[i] >= current.graze_events[i] &&
                                  f.projectile_blocks[i] >= current.projectile_blocks[i] &&
                                  f.projectile_hits[i] >= current.projectile_hits[i]),
                        "Observed projectile contact count decreased");
            }
        } else if (has_projectiles && !combat) {
            std::memcpy(f.projectiles.data(), bytes + base_size, sizeof(ProjectileWire));
            for (const auto &seat : f.projectiles)
                for (float value : seat)
                    require(std::isfinite(value), "Nonfinite projectile observation");
        }
        if (stock) {
            const auto &proof = reply.proof;
            require(proof.mode == 2 && proof.submode == 0 && proof.p1_input == 0 &&
                        proof.p2_input == fightlab_stock::cpu_input && proof.difficulty == fightlab_stock::lunatic,
                    "Stock VS COM Lunatic or CPU ownership readback mismatch");
            f.stock_seat = stock_seat;
            f.stock_difficulty = proof.difficulty;
            f.stock_input_type = proof.p2_input;
        }
        if (standalone_versus)
            require(reply.proof.mode == 3 && reply.proof.submode == (replay ? 2 : 1),
                    "Original local VS Player or replay mode readback mismatch");
        if (stock || standalone_versus) {
            const auto &proof = reply.proof;
            std::copy_n(proof.hp_lost, 2, f.hp_lost.begin());
            require(!sent || (f.hp_lost[0] >= current.hp_lost[0] && f.hp_lost[1] >= current.hp_lost[1]),
                    "Stock damage totals decreased");
        }
        require(!memcmp(s.magic, "FLS1", 4) && s.seq == (sent ? current.index + 1 : 0) &&
                    (replay ? s.phase <= 5 : (s.phase == 2 || s.phase == 5)),
                "Game frame discontinuity");
        f.index = s.seq;
        f.round = int(s.round);
        f.tick = s.tick;
        f.phase = s.phase;
        f.terminal = s.phase == 5;
        f.update = packet.update;
        if (expect_fusion) {
            object_mailbox.read(f.update,f.object_list);
            f.policy_objects_available = policy_rows.read(f.update,f.policy_objects);
        }
        if (expect_rewards) {
            require(reward_mailbox.read(f.combat_rewards) && f.combat_rewards.update == f.update,
                    "Missing or mismatched private battle reward snapshot");
            f.combat_rewards_available = true;
        }
        if (expect_tactical) {
            require(tactical_mailbox.read(f.tactical_rewards) && f.tactical_rewards.update==f.update,
                    "Missing or mismatched private tactical reward snapshot");
            f.tactical_rewards_available=true;
        }
        f.sampled_qpc = packet.observed;
        f.submitted_qpc = submitted;
        f.applied_update = packet.applied_update;
        f.accepted_qpc = packet.accepted;
        f.readback_qpc = packet.readback;
        const std::array fighters{observe(s.fighters[0]), observe(s.fighters[1])};
        for (int i = 0; i < 2; ++i) {
            require(int(s.fighters[i].character) == roles[i] && s.fighters[i].held < 1024 &&
                        (replay || legal(uint16_t(s.fighters[i].held))) && s.wins[i] <= 2,
                    "Bad game character, readback or score");
            f.applied[i] = s.applied[i];
            f.score[i] = s.wins[i];
            const auto &own = fighters[i], &other = fighters[1 - i];
            f.obs[i]=fightlab_fusion::perspective_base(own,other,uint16_t(s.fighters[i].held));
            for (float v : f.obs[i])
                require(std::isfinite(v), "Nonfinite visible state");
            // REP files retain opposing directions that are illegal as trainer commands.
            require(replay ? s.applied[i] == s.fighters[i].held : legal(s.applied[i]),
                    "Invalid game input readback");
            if (sent && player_cognition && i==1)
                require(player_receipt[0]==sent->keys[1] && player_receipt[1]==s.applied[1],
                        "P2 policy proposal or physically applied plan mismatch");
            else if (sent && !replay && i != stock_seat)
                require(s.applied[i] == sent->keys[i], "Submitted and applied controller masks differ");
        }
        require(!f.terminal || (std::max(f.score[0], f.score[1]) == 2 && f.score[0] != f.score[1]),
                "Missing match winner");
        if (sent && !replay) {
            require(f.applied_update == current.update + 1 && f.update >= f.applied_update &&
                        current.sampled_qpc <= current.available_qpc && current.available_qpc <= submitted &&
                        submitted <= f.accepted_qpc && f.accepted_qpc <= f.readback_qpc &&
                        f.readback_qpc <= f.sampled_qpc,
                    "Clock/readback causality mismatch");
            f.elapsed = f.update - current.update;
        }
        if (sent && replay) {
            require(f.update == current.update + 1, "Replay skipped an original battle update");
            f.elapsed = 1;
        }
        f.available_qpc = Engine::qpc();
        active_frame ^= 1u;
    }
};
fs::path training_bridge_path(int observation_features) {
    auto fast = native_runtime_file("win32/SokuTrainingFast.dll");
    if (observation_features == 640) {
        auto fusion=native_runtime_file("win32/SokuFusion.dll");
        require(fs::is_regular_file(fusion),"Missing fusion observation bridge");
        return fusion;
    }
    if (observation_features == 102) {
        auto combat = native_runtime_file("win32/SokuCombat.dll");
        require(fs::is_regular_file(combat), "Missing combat observation bridge");
        return combat;
    }
    if (observation_features == 0) return fs::is_regular_file(fast) ? fast : native_runtime_file("win32/SokuLive.dll");
    if (observation_features == 16 || observation_features == 112) {
        auto required = native_runtime_file(observation_features == 16 ? "win32/SokuProjectile.dll" : "win32/SokuDenseProjectile.dll");
        require(fs::is_regular_file(required), "Missing training bridge for the requested observation width");
        return required;
    }
    require(observation_features == -1, "Unknown training observation width");
    auto dense = native_runtime_file("win32/SokuDenseProjectile.dll");
    if (fs::is_regular_file(dense)) return dense;
    auto projectile = native_runtime_file("win32/SokuProjectile.dll");
    if (fs::is_regular_file(projectile)) return projectile;
    return fs::is_regular_file(fast) ? fast : native_runtime_file("win32/SokuLive.dll");
}
Engine::Engine(int a, int b, uint32_t seed, const fs::path &actor, int stock_seat, const fs::path &bridge,
               const fs::path &session_parent, const EngineFiles *files,const fs::path &god_scripts,
               bool reward_events, bool tactical_events) {
    const auto enqueued = qpc();
    StartupPermit boot(!bridge.empty());
    auto starting = std::make_unique<Impl>(a, b, stock_seat, reward_events, tactical_events);
    starting->start(seed, actor, bridge, enqueued, session_parent, files,god_scripts);
    impl = std::move(starting);
}
Engine::~Engine() = default;
const Frame &Engine::frame() const { return impl->frames[impl->active_frame]; }
const StartupTiming &Engine::startup_timing() const noexcept { return impl->startup; }
const char *Engine::transport() const noexcept {
    if (impl->mailbox.usesAdaptive()) return "shared_memory_adaptive";
    return impl->use_mailbox ? "shared_memory_events" : "loopback_tcp";
}
const Frame &Engine::step(uint16_t a, uint16_t b) {
    return step_impl(a, b, nullptr, nullptr);
}
#ifdef FIGHTLAB_GAME_ONLY
const Frame &Engine::restart(int p1, int p2, uint32_t seed) {
    require(impl->persistent_worker && frame().terminal, "Restart requires an idle stock worker");
    require(p1 >= 0 && p1 < 20 && p2 >= 0 && p2 < 20, "Role outside stock roster");
    const fightlab_worker::Command command{{'F','L','R','1'}, uint8_t(p1), uint8_t(p2), 0, seed};
    impl->reward_mailbox.reset();
    impl->tactical_mailbox.reset();
    require(impl->mailbox.send(&command, sizeof(command), false), "Could not send next stock battle request");
    impl->roles = {p1, p2};
    impl->frames = {};
    impl->active_frame = 0;
    impl->receive_initial_frame();
    require(!frame().terminal, "Next stock battle already ended at its first frame");
    return frame();
}
WorkerStats Engine::worker_stats() const {
    IO_COUNTERS counters{};
    wincheck(GetProcessIoCounters(impl->process.v, &counters) != FALSE, "Read stock worker I/O counters");
    FILETIME creation{}, exit{}, kernel{}, user{};
    wincheck(GetProcessTimes(impl->process.v, &creation, &exit, &kernel, &user) != FALSE, "Read stock worker CPU time");
    const auto ticks = [](const FILETIME &time) { return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
    return {GetProcessId(impl->process.v), counters.ReadTransferCount, counters.WriteTransferCount,
            (ticks(kernel) + ticks(user)) / 10};
}
void Engine::close_worker() {
    require(impl->persistent_worker && frame().terminal, "Close requires an idle stock worker");
    const fightlab_worker::Command command{{'F','L','Q','1'}, 0, 0, 0, 0};
    require(impl->mailbox.send(&command, sizeof(command), false), "Could not close stock worker");
    DWORD status = 0;
    require(WaitForSingleObject(impl->process.v, 5000) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(impl->process.v, &status) && status == 0, "Stock worker did not exit cleanly");
}
#endif
const Frame &Engine::step_impl(uint16_t a, uint16_t b, void (*after_submit)(void *), void *context) {
    require(!frame().terminal && legal(a) && legal(b), "Invalid controller step");
    require(impl->stock_seat < 0 || b == 0, "Stock CPU cannot receive a submitted action");
    require(!impl->replay || (a == 0 && b == 0), "Replay input cannot be overridden");
    Command cmd{{'F', 'L', 'I', '1'}, frame().index, {a, b}};
    auto submitted = qpc();
#ifndef FIGHTLAB_GAME_ONLY
    if (impl->use_mailbox)
#endif
        require(impl->mailbox.send(&cmd, sizeof(cmd), false), "Private game command mailbox interrupted");
#ifndef FIGHTLAB_GAME_ONLY
    else
        impl->channel.transfer(&cmd, sizeof(cmd), true);
#endif
    if (after_submit) after_submit(context);
    impl->receive(&cmd, submitted);
    return frame();
}
uint64_t Engine::qpc() {
    LARGE_INTEGER n;
    QueryPerformanceCounter(&n);
    return n.QuadPart;
}
uint64_t Engine::frequency() {
    static const uint64_t frequency = [] {
        LARGE_INTEGER n;
        QueryPerformanceFrequency(&n);
        return static_cast<uint64_t>(n.QuadPart);
    }();
    return frequency;
}
std::string Engine::journal() const {
    return impl->journal();
}
} // namespace fightlab
