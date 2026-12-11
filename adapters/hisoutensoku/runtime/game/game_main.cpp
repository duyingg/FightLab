#include "engine.hpp"
#include "archive_trim.hpp"
#include "common.hpp"
#include "../../soku_live/battle_reward_mailbox.hpp"
#include "../../soku_live/object_list_mailbox.hpp"
#include "../../soku_live/frame_ipc.hpp"
#include "../../soku_live/game_frames.hpp"
#ifdef FIGHTLAB_FUSION_BRIDGE
#include "adapter_replay_rows.hpp"
#endif
#include <windows.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <limits>
#include <string>

namespace fs = std::filesystem;

namespace {
constexpr auto original_hash = "f0db93660ceb8635a1921e0ba4686fcfbd5c492311dee6ef7061b7bada16731e";

fs::path source_game(const wchar_t *path) {
    auto original = fs::canonical(path);
#ifdef FIGHTLAB_PACKED_STOCK_SHA256
    // The packed executable is embedded. In directory mode only the parent
    // path is used for the original data and settings.
    if (fs::is_directory(original)) return original / L"th123.exe";
#endif
    if (fightlab::sha256_file(original) != original_hash)
        throw std::runtime_error("Expected the original Japanese 1.10a th123.exe");
    return original;
}

using GameFrame = fightlab_game_wire::Base;
#ifdef FIGHTLAB_FUSION_BRIDGE
constexpr char stock_worker_magic[] = "FLGAME4";
#elif defined(FIGHTLAB_COMBAT_BRIDGE)
constexpr char stock_worker_magic[] = "FLGAME3";
#else
constexpr char stock_worker_magic[] = "FLGAME2";
#endif

struct ReplayHeader {
    std::array<int, 2> roles{};
    uint64_t input_frames{};
    std::streamoff input_offset{};
};

ReplayHeader read_replay_header(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    const auto read = [&](auto &value) {
        if (!input.read(reinterpret_cast<char *>(&value), sizeof(value)))
            throw std::runtime_error("Truncated 1.10a REP header");
    };
    uint32_t version{};
    read(version);
    if (version != 0xd2) throw std::runtime_error("Expected a 1.10a 0xD2 REP file");
    ReplayHeader header;
    std::streamoff seat = 14;
    for (auto &role : header.roles) {
        uint8_t character{};
        uint32_t cards{};
        input.seekg(seat);
        read(character);
        input.seekg(seat + 2);
        read(cards);
        if (character > 19 || cards > 100) throw std::runtime_error("Invalid stock REP character or deck");
        role = character;
        seat += 9 + cards * 2;
    }
    const auto payload = static_cast<uintmax_t>(seat + 11);
    const auto length = fs::file_size(path);
    if (length < payload+4)
        throw std::runtime_error("Missing or incomplete stock REP input stream");
    header.input_frames = (length - payload) / 4;
    header.input_offset=std::streamoff(payload);
    return header;
}

class GameTransport {
    fightlab_ipc::FrameMailbox mailbox_;
    fightlab::battle_reward::Mailbox reward_mailbox_;
    fightlab::battle_reward::TacticalMailbox tactical_mailbox_;
    soku_list::Mailbox object_mailbox_;
    soku_list::PolicyRowsMailbox policy_rows_;
    bool reward_events_{};
    bool tactical_events_{};
    HANDLE owner_{};

  public:
    ~GameTransport() { if (owner_) CloseHandle(owner_); }

    void connect(const wchar_t *name, DWORD pid, bool fusion, bool reward_events, bool tactical_events) {
        if (std::wcslen(name) != 32 || std::wcsspn(name, L"0123456789abcdef") != 32 || !pid)
            throw std::invalid_argument("Expected a private mailbox token and trainer PID");
        owner_ = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!owner_) throw std::runtime_error("Cannot open mailbox owner process");
        std::string token(32, '\0');
        std::transform(name, name + token.size(), token.begin(), [](wchar_t ch) { return static_cast<char>(ch); });
        if (!mailbox_.open(token,false,true,true,fusion) || !mailbox_.adaptiveAvailable())
            throw std::runtime_error("Cannot open the trainer mailbox");
        mailbox_.enableAdaptive();
        if(fusion) {
            object_mailbox_.open(token,false);
            policy_rows_.open(token,false);
        }
        if (reward_events && !reward_mailbox_.open(token,false))
            throw std::runtime_error("Cannot open the trainer battle reward mailbox");
        reward_events_ = reward_events;
        if (tactical_events && !tactical_mailbox_.open(token,false))
            throw std::runtime_error("Cannot open the trainer tactical reward mailbox");
        tactical_events_=tactical_events;
    }

    bool read(void *out, size_t size) {
        size_t bytes = 0;
        if (owner_) {
            const auto status = mailbox_.receive(out, size, bytes, false, INFINITE, owner_);
            if (status == WAIT_OBJECT_0 + 1) return false;
            if (status != WAIT_OBJECT_0) throw std::runtime_error("Trainer mailbox read failed");
            if (!bytes) return false;
        } else {
            bytes = std::fread(out, 1, size, stdin);
            if (!bytes && std::feof(stdin) && !std::ferror(stdin)) return false;
        }
        if (bytes != size) throw std::runtime_error("Invalid or incomplete game command");
        return true;
    }

    void write(const void *data, size_t size) {
        const bool sent = owner_ ? mailbox_.send(data, size, true)
                                 : std::fwrite(data, size, 1, stdout) == 1 && std::fflush(stdout) == 0;
        if (!sent) throw std::runtime_error("Cannot deliver the game frame");
    }

    void publish_rewards(const fightlab::Frame &frame) {
        object_mailbox_.publish(frame.update,frame.object_list);
        if (frame.policy_objects_available) policy_rows_.publish(frame.update,frame.policy_objects);
        if (!reward_events_) return;
        if (!frame.combat_rewards_available)
            throw std::runtime_error("Missing original game battle reward snapshot");
        reward_mailbox_.publish(frame.combat_rewards);
        if (tactical_events_) {
            if (!frame.tactical_rewards_available)
                throw std::runtime_error("Missing original game tactical reward snapshot");
            tactical_mailbox_.publish(frame.tactical_rewards);
        }
    }
};

#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
struct StepTiming {
    uint64_t steps{}, client{}, command{}, stock_update{}, observation{}, receive{};

    void add(uint64_t previous_available, const fightlab::Frame &frame) {
        ++steps;
        client += frame.submitted_qpc - previous_available;
        command += frame.accepted_qpc - frame.submitted_qpc;
        stock_update += frame.readback_qpc - frame.accepted_qpc;
        observation += frame.sampled_qpc - frame.readback_qpc;
        receive += frame.available_qpc - frame.sampled_qpc;
    }

    void report() const {
        if (!steps) return;
        const double scale = 1e6 / (double(fightlab::Engine::frequency()) * double(steps));
        std::fprintf(stderr, "mean_step_us,client=%.2f,command=%.2f,stock_update=%.2f,observation=%.2f,receive=%.2f\n",
                     client * scale, command * scale, stock_update * scale, observation * scale, receive * scale);
    }
};
#endif

class ImageStaging {
  public:
    explicit ImageStaging(const fs::path &scratch) {
        fs::create_directories(scratch);
        std::array<unsigned char, 16> nonce{};
        if (BCryptGenRandom(nullptr, nonce.data(), ULONG(nonce.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
            throw std::runtime_error("Cannot create a private runtime identifier");
        std::string name = "host-";
        for (unsigned char byte : nonce) {
            name += "0123456789abcdef"[byte >> 4];
            name += "0123456789abcdef"[byte & 15];
        }
        folder_ = scratch / name;
        if (!fs::create_directory(folder_))
            throw std::runtime_error("Private runtime directory already exists");
    }

    ~ImageStaging() {
        std::error_code ignored;
        fs::remove(folder_ / "component.tmp", ignored);
        fs::remove(folder_, ignored);
    }

    fs::path extract(WORD id) const {
        auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        auto loaded = resource ? LoadResource(nullptr, resource) : nullptr;
        auto bytes = loaded ? LockResource(loaded) : nullptr;
        auto size = resource ? SizeofResource(nullptr, resource) : 0;
        if (!bytes || !size) throw std::runtime_error("Missing embedded game runtime component");
        auto path = folder_ / "component.tmp";
        std::ofstream output(path, std::ios::binary);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.write(static_cast<const char *>(bytes), size);
        output.close();
        return path;
    }

  private:
    fs::path folder_;
};

fs::path prepare_image(const fs::path &scratch, WORD id, const char *digest) {
    const auto assets = scratch / "assets";
    const std::string hash(digest);
    const auto shared = assets / ("image-" + hash);
    if (fs::exists(shared)) return shared;

    struct Lock {
        HANDLE mutex{};
        bool owned{};
        ~Lock() {
            if (owned) ReleaseMutex(mutex);
            if (mutex) CloseHandle(mutex);
        }
    };
    const auto name = "Local\\FightLab.Asset.image-" + hash;
    Lock lock{CreateMutexA(nullptr, FALSE, name.c_str())};
    if (!lock.mutex) throw std::runtime_error("Cannot open the embedded image cache lock");
    const auto waited = WaitForSingleObject(lock.mutex, INFINITE);
    lock.owned = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
    if (!lock.owned) throw std::runtime_error("Cannot lock the embedded image cache");
    if (fs::exists(shared)) return shared;

    fs::create_directories(assets);
    const ImageStaging staging(scratch);
    const auto temp = staging.extract(id);
    if (fightlab::sha256_file(temp) != hash) throw std::runtime_error("Embedded image checksum mismatch");
    fs::rename(temp, shared);
    return shared;
}

uint32_t number(const wchar_t *value, uint32_t max) {
    if (!*value) throw std::invalid_argument("Empty role or seed");
    uint32_t result = 0;
    for (; *value; ++value) {
        if (*value < L'0' || *value > L'9') throw std::invalid_argument("Role and seed must be decimal");
        auto digit = uint32_t(*value - L'0');
        if (result > max / 10 || (result == max / 10 && digit > max % 10))
            throw std::invalid_argument("Role or seed exceeds its range");
        result = result * 10 + digit;
    }
    return result;
}

GameFrame encode_frame(const fightlab::Frame &src) {
    GameFrame out{};
    out.update = src.update;
    out.index = src.index;
    out.tick = src.tick;
    out.round = uint32_t(src.round);
    out.terminal = src.terminal;
    for (int seat = 0; seat != 2; ++seat) {
        std::copy_n(src.obs[seat].begin(), 26, out.observations[seat]);
        out.hp_lost[seat] = src.hp_lost[seat];
        out.applied[seat] = src.applied[seat];
        out.score[seat] = uint16_t(src.score[seat]);
    }
    return out;
}

template<class Wire>
void write_frame(GameTransport &transport, const Wire &out, const char *magic) {
    if (magic) {
        std::array<char, 8 + sizeof(Wire)> initial{};
        std::memcpy(initial.data(), magic, 8);
        std::memcpy(initial.data() + 8, &out, sizeof(out));
        transport.write(initial.data(), initial.size());
    } else {
        transport.write(&out, sizeof(out));
    }
}

void send_frame(GameTransport &transport, const fightlab::Frame &src, bool duel, bool combat, const char *magic = nullptr) {
    if (!duel && (src.stock_seat != 1 || src.stock_difficulty != 3 || src.stock_input_type != 1))
        throw std::runtime_error("Original Lunatic CPU was not verified as P2 owner");
    transport.publish_rewards(src);
#ifdef FIGHTLAB_FUSION_BRIDGE
    if (combat) {
        if (!src.fusion_features_available || src.fusion_measured==src.terminal)
            throw std::runtime_error("Missing original game fusion measurement");
        const fightlab_game_wire::Fusion out{encode_frame(src),src.fusion_features,
            {uint8_t(src.stock_seat),uint8_t(src.stock_difficulty),uint8_t(src.stock_input_type),uint8_t(src.fusion_measured)}};
        write_frame(transport,out,magic);
        return;
    }
#elif defined(FIGHTLAB_COMBAT_BRIDGE)
    if (combat) {
        if (!src.combat_features_available) throw std::runtime_error("Missing original game combat observations");
        const fightlab_game_wire::Combat out{encode_frame(src),src.combat_features,
            {uint8_t(src.stock_seat),uint8_t(src.stock_difficulty),uint8_t(src.stock_input_type)}};
        write_frame(transport, out, magic);
        return;
    }
#endif
    write_frame(transport, encode_frame(src), magic);
}

void verify_terminal(fightlab::Engine &game) {
#ifdef FIGHTLAB_CPU_RESOURCES
    const auto terminal_journal = game.journal();
#ifdef FIGHTLAB_FUSION_BRIDGE
    if (terminal_journal.find("graphics_device,verified_cpu,terminal") == std::string::npos)
#else
    if (terminal_journal.find("graphics_runtime,none,terminal") == std::string::npos)
#endif
        throw std::runtime_error("The game did not verify its CPU-only terminal state");
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    if (terminal_journal.find("offline_runtime,none,terminal") == std::string::npos)
        throw std::runtime_error("The game did not verify its offline terminal state");
#endif
#else
    (void)game;
#endif
}

bool run_match(fightlab::Engine &game, GameTransport &transport, bool duel, bool combat, const char *magic) try {
    send_frame(transport, game.frame(), duel, combat, magic);
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
    StepTiming timing{};
#endif
    while (!game.frame().terminal) {
        uint16_t input[2]{};
        if (!transport.read(input, duel ? sizeof(input) : sizeof(input[0]))) return false;
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
        const auto previous_available = game.frame().available_qpc;
#endif
        const auto &frame = game.step(input[0], input[1]);
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
        timing.add(previous_available, frame);
#endif
        if (magic && frame.terminal) verify_terminal(game);
        send_frame(transport, frame, duel, combat);
    }
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
    timing.report();
#endif
    return true;
} catch (...) {
    // The game may have exited while a normal step was waiting for a frame.
    std::fputs(game.journal().c_str(), stderr);
    throw;
}

void capture_replay(fightlab::Engine &game, uint64_t input_frames) try {
    const auto write = [](const void *data, size_t size) {
        if (std::fwrite(data, 1, size, stdout) != size)
            throw std::runtime_error("Cannot write the replay trace");
    };
    write("FLREP1\0", 8);
    for (;;) {
        const auto &frame = game.frame();
        if (frame.terminal) verify_terminal(game);
        const auto payload = encode_frame(frame);
        write(&payload, sizeof(payload));
        write(&frame.phase, sizeof(frame.phase));
        if (frame.terminal) break;
        if (frame.update >= input_frames)
            throw std::runtime_error("Stock REP input ended without a match result");
        game.step(0, 0);
    }
    if (std::fflush(stdout) != 0) throw std::runtime_error("Cannot flush the replay trace");
} catch (...) {
    std::fputs(game.journal().c_str(), stderr);
    throw;
}

void usage(FILE *out) {
#ifdef FIGHTLAB_PACKED_STOCK_SHA256
    const char *source = "original data directory or th123.exe";
#else
    const char *source = "original th123.exe";
#endif
    std::fprintf(out, "FightLabGame <%s> <P1 role> <P2 role> <seed> [scratch directory]\n"
                      "Binary stdin: one uint16 P1 input per step. Binary stdout: FLGAME1 and game frames.\n"
                      "FightLabGame --worker <%s> <P1 role> <P2 role> <seed> [scratch directory]\n"
                      "Worker stdout: %s and game frames. After a terminal frame, send uint8 P1, uint8 P2, "
                      "uint32 little-endian seed, or close stdin to finish.\n"
                      "FightLabGame --worker-shm <token> <trainer PID> <%s> <P1 role> <P2 role> <seed> [scratch directory]\n"
                      "Shared worker uses the same commands and frames. Send an empty message to finish.\n"
                      "FightLabGame --duel <%s> <P1 role> <P2 role> <seed> [scratch directory]\n"
                      "FightLabGame --duel-shm <token> <trainer PID> <%s> <P1 role> <P2 role> <seed> [scratch directory]\n"
                      "Duel workers send FLDUEL1, read two uint16 inputs per step and support warm rematches.\n"
                      "FightLabGame --replay <%s> <input.rep> [scratch directory]\n"
                      "Replays stream FLREP1 and one original battle update per record, without stdin.\n"
                      "FightLabGame --prepare|--prepare-replay <%s> <scratch directory>\n",
                      source, source, stock_worker_magic, source, source, source, source, source);
#ifdef FIGHTLAB_REWARD_EVENTS
    std::fputs("Append --reward-events to --worker-shm to publish battle rewards via a trainer mailbox.\n", out);
#endif
#ifdef FIGHTLAB_FUSION_BRIDGE
    std::fputs("--export-both GAME REP NEW_DIRECTORY [SCRATCH] captures both observed seats of any matchup.\n",out);
#endif
}
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 2 && std::wcscmp(argv[1], L"--help") == 0) {
        usage(stdout);
        return 0;
    }
    const auto command = [&](const wchar_t *name) { return argc > 1 && std::wcscmp(argv[1], name) == 0; };
    const bool prepare_replay = command(L"--prepare-replay");
    const bool prepare = command(L"--prepare") || prepare_replay;
    const bool export_both=command(L"--export-both");
    const bool export_seats=command(L"--export-youmu") || export_both;
#ifndef FIGHTLAB_FUSION_BRIDGE
    if(export_seats){std::fputs("Replay seat export requires the fusion bridge.\n",stderr);return 2;}
#endif
    const bool replay = command(L"--replay") || export_seats;
    const bool duel_shared = command(L"--duel-shm");
    const bool duel = duel_shared || command(L"--duel");
    const bool shared = duel_shared || command(L"--worker-shm");
    const bool worker = shared || duel || command(L"--worker");
    const bool tactical_events=argc>2 && std::wcscmp(argv[argc-1],L"--tactical-events")==0;
    const bool reward_events=tactical_events || (argc>2 && std::wcscmp(argv[argc-1],L"--reward-events")==0);
    if (reward_events) {
#ifdef FIGHTLAB_REWARD_EVENTS
        if (!command(L"--worker-shm")) {
            std::fputs("--reward-events requires --worker-shm.\n", stderr);
            return 2;
        }
        --argc;
#else
        std::fputs("This worker build does not support battle reward events.\n", stderr);
        return 2;
#endif
    }
    const int arg = shared ? 4 : worker || replay ? 2 : 1;
    const int required = export_seats ? 5 : prepare || replay ? 4 : arg + 4;
    if (argc != required && (prepare || argc != required + 1)) {
        usage(stderr);
        return 2;
    }
    try {
        if (prepare) {
            const auto original = source_game(argv[2]);
            const auto scratch = fs::absolute(argv[3]);
            const auto cache = prepare_training_archives(original.parent_path(), scratch, prepare_replay);
            const auto verify_image = [&](WORD id, const char *hash) {
                if (fightlab::sha256_file(prepare_image(scratch, id, hash)) != hash)
                    throw std::runtime_error("Cached image checksum mismatch");
            };
            verify_image(101, FIGHTLAB_BOOTSTRAP_SHA256);
            verify_image(102, FIGHTLAB_BRIDGE_SHA256);
#ifdef FIGHTLAB_PACKED_STOCK_SHA256
            verify_image(106, FIGHTLAB_PACKED_STOCK_SHA256);
#endif
            const auto path = cache.u8string();
            std::puts(path.c_str());
            return 0;
        }
        const auto replay_path = replay ? fs::canonical(argv[arg + 1]) : fs::path{};
        const auto replay_header = replay ? read_replay_header(replay_path) : ReplayHeader{};
        const auto roles = replay ? replay_header.roles :
            std::array<int, 2>{int(number(argv[arg + 1], 19)), int(number(argv[arg + 2], 19))};
        const auto seed = replay ? 0u : number(argv[arg + 3], (std::numeric_limits<uint32_t>::max)());
        GameTransport transport;
#ifdef FIGHTLAB_FUSION_BRIDGE
        const bool fusion_mailbox=worker && !duel;
#else
        const bool fusion_mailbox=false;
#endif
        if (shared) transport.connect(argv[2],number(argv[3],MAXDWORD),fusion_mailbox,reward_events,tactical_events);
        else if ((!replay && _setmode(_fileno(stdin), _O_BINARY) < 0) || _setmode(_fileno(stdout), _O_BINARY) < 0)
            throw std::runtime_error("Cannot configure binary game pipes");
        if (replay && std::setvbuf(stdout, nullptr, _IOFBF, 64 * 1024) != 0)
            throw std::runtime_error("Cannot buffer the replay trace");
        const auto original = source_game(argv[arg]);
        const auto scratch = argc == required + 1 ? fs::absolute(argv[required]) : fs::temp_directory_path() / "FightLabGame-110a";
        const auto archives = prepare_training_archives(original.parent_path(), scratch, replay);
        fightlab::EngineFiles runtime{original, prepare_image(scratch, 101, FIGHTLAB_BOOTSTRAP_SHA256), scratch, archives};
        runtime.persistent_worker = worker;
        runtime.replay = replay_path;
        runtime.replay_fusion=export_seats;
#ifdef FIGHTLAB_PACKED_STOCK_SHA256
        runtime.packed_stock = prepare_image(scratch, 106, FIGHTLAB_PACKED_STOCK_SHA256);
#endif
        const auto bridge = prepare_image(scratch, 102, FIGHTLAB_BRIDGE_SHA256);
        fightlab::Engine game(roles[0], roles[1], seed, {}, duel || replay ? -1 : 1, bridge, {}, &runtime, {},
                              reward_events,tactical_events);
        const auto journal = game.journal();
        if (worker && journal.find("persistent_stock_worker") == std::string::npos)
            throw std::runtime_error("The bundled bridge does not support stock worker reuse");
#ifdef FIGHTLAB_DIRECT_START
        if (journal.find("training_direct_from_logo") == std::string::npos)
            throw std::runtime_error("The game did not enter battle directly from startup");
#endif
#ifdef FIGHTLAB_CPU_RESOURCES
#ifdef FIGHTLAB_FUSION_BRIDGE
        if (journal.find("graphics_device,verified_cpu,first_frame") == std::string::npos)
#else
        if (journal.find("graphics_runtime,none,first_frame") == std::string::npos)
#endif
            throw std::runtime_error("The game did not verify its CPU-only startup");
#ifdef FIGHTLAB_OFFLINE_IMPORTS
        if (journal.find("offline_runtime,none,first_frame") == std::string::npos)
            throw std::runtime_error("The game did not verify its offline startup");
#endif
#else
        if (journal.find("renderer_reference,render_calls_disabled,0x00000000,type=2") == std::string::npos)
            throw std::runtime_error("The game did not start on the private non-HAL renderer");
#endif
        if (replay) {
#ifdef FIGHTLAB_FUSION_BRIDGE
            if(export_seats){
                namespace rep=fightlab::adapter_replay;
                const fs::path dest=fs::absolute(argv[4]);
                if(!fs::create_directory(dest))throw std::runtime_error("Replay output already exists");
                std::array<std::ofstream,2> out;
                std::array<int,1024> classes{};int classes_count=0;
                for(unsigned m=0;m<1024;++m)classes[m]=(m&3)==3||(m&12)==12?-1:classes_count++;
                for(int side=0;side<2;++side)if(export_both || roles[side]==5){
                    out[side].open(dest/(side?"p2.bin":"p1.bin"),std::ios::binary);
                    out[side].exceptions(std::ios::badbit|std::ios::failbit);
                    out[side].write(rep::skill_magic,8);
                }
                std::ifstream raw_file(replay_path,std::ios::binary);
                raw_file.seekg(replay_header.input_offset);
                std::vector<uint32_t> raw(size_t(replay_header.input_frames));
                if(!raw_file.read(reinterpret_cast<char*>(raw.data()),raw.size()*4))throw std::runtime_error("Short REP input stream");
                std::vector<uint32_t> group;
                auto cursor=raw.cbegin();
                auto pair=[](const fightlab::Frame &f){return uint32_t(f.applied[0])|(uint32_t(f.applied[1])<<16);};
                auto align=[&]{
                    if(group.empty())return;
                    auto at=std::search(cursor,raw.cend(),group.begin(),group.end());
                    if(at==raw.cend())throw std::runtime_error("Replay readback differs from original REP input pair stream");
                    cursor=at+group.size();group.clear();
                };
                unsigned rows=0;bool terminal=false;
                while(!game.frame().terminal && game.frame().update<replay_header.input_frames){
                    const auto &before=game.frame();const auto &after=game.step(0,0);
                    if(before.phase!=2 || after.phase!=2 || before.round!=after.round){align();continue;}
                    if(after.tick!=before.tick+1)throw std::runtime_error("Replay game clock skipped an active update");
                    if(group.empty())group.push_back(pair(before));group.push_back(pair(after));
                    if(!before.fusion_measured)throw std::runtime_error("Replay fusion fields missing");
                    for(int side=0;side<2;++side)if(out[side].is_open()){
                        rep::Row row;row.tick=before.tick;row.round=before.round;row.base=before.obs[side];
                        row.extension=before.fusion_features[side];const int c=classes.at(after.applied[side]);
                        if(!before.object_list.header.available)throw std::runtime_error("Replay object-list acquisition unavailable");
                        row.objects=before.object_list;
                        for(const auto &state:row.objects.fighters) if(state.source==soku_fighters::Source::unavailable)
                            throw std::runtime_error("Replay fighter-state acquisition unavailable");
                        if(!soku_skills::acquired(row.objects.skills)) throw std::runtime_error("Replay skill-map acquisition unavailable");
                        row.valid=c>=0;row.action=uint16_t(std::max(c,0));rep::write(out[side],row,true,true,true);
                    }
                    ++rows;
                }
                align();
                if(game.frame().terminal){verify_terminal(game);terminal=true;}
                // A recording can end at the character intro. Record zero measured rows
                // explicitly so the archive keeps its provenance without training on it.
                for(auto &f:out)if(f.is_open())f.close();
                std::ofstream result(dest/"capture.txt");
                result.exceptions(std::ios::badbit|std::ios::failbit);
                result<<rows<<' '<<unsigned(terminal)<<' '<<roles[0]<<' '<<roles[1]<<' '<<game.frame().index<<'\n';
                result.close();
                std::printf("%u %u %d %d %u\n",rows,unsigned(terminal),roles[0],roles[1],game.frame().index);
                return 0;
            }
#endif
            capture_replay(game, replay_header.input_frames);
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
            std::fputs(game.journal().c_str(), stderr);
#endif
            return 0;
        }
        const char *magic = duel ? "FLDUEL1" : worker ? stock_worker_magic : "FLGAME1";
#if defined(FIGHTLAB_COMBAT_BRIDGE) || defined(FIGHTLAB_FUSION_BRIDGE)
        const bool combat = worker && !duel;
#else
        const bool combat = false;
#endif
        for (unsigned match = 1;; ++match) {
            if (!run_match(game, transport, duel, combat, match == 1 ? magic : nullptr)) return 0;
            if (!worker) break;
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
            const auto stats = game.worker_stats();
            std::fprintf(stderr, "worker_match,match=%u,pid=%u,engine_write_bytes=%llu,engine_read_bytes=%llu,cpu_us=%llu\n",
                         match, stats.pid, static_cast<unsigned long long>(stats.write_bytes),
                         static_cast<unsigned long long>(stats.read_bytes), static_cast<unsigned long long>(stats.cpu_microseconds));
#endif
            std::array<unsigned char, 6> request{};
            if (!transport.read(request.data(), request.size())) {
                game.close_worker();
                break;
            }
            uint32_t next_seed = 0;
            std::memcpy(&next_seed, request.data() + 2, sizeof(next_seed));
            game.restart(request[0], request[1], next_seed);
        }
#ifdef FIGHTLAB_MATCH_DIAGNOSTICS
        std::fputs(game.journal().c_str(), stderr);
#endif
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
