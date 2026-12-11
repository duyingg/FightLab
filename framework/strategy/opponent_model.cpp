#include "opponent_model.hpp"
#include "immutable_record.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fightlab::strategy {
namespace fs = std::filesystem;
namespace {

using Counts = std::map<MoveId, std::uint64_t>;
// context present, context value, suffix length, penultimate move, most recent move
using Situation = std::tuple<bool, std::uint64_t, unsigned, MoveId, MoveId>;
using Tables = std::map<Situation, Counts>;
using Sequence = std::vector<ObservedMove>;
constexpr char identity_name[] = "opponent-contract.bin";

template<class F>
void visit_situations(std::uint64_t context, unsigned depth, MoveId older, MoveId last, F visit) {
    for (bool use_context : {false, true}) {
        const auto value = use_context ? context : 0;
        visit(Situation{use_context, value, 0, 0, 0});
        if (depth >= 1) visit(Situation{use_context, value, 1, 0, last});
        if (depth >= 2) visit(Situation{use_context, value, 2, older, last});
    }
}

Tables count_match(const Sequence& moves) {
    Tables result;
    unsigned depth = 0;
    MoveId older = 0, last = 0;
    for (const auto& observation : moves) {
        if (observation.sequence_start) depth = 0;
        visit_situations(observation.context, depth, older, last, [&](const Situation& situation) {
            ++result[situation][observation.move];
        });
        older = last;
        last = observation.move;
        depth = std::min(2u, depth + 1);
    }
    return result;
}

void merge_counts(Tables& totals, Tables& added) {
    // Transfer new rows and columns as existing map nodes. No allocation after a match is accepted.
    totals.merge(added);
    for (auto& [situation, additions] : added) {
        auto& existing = totals.at(situation);
        existing.merge(additions);
        for (const auto& [move, increment] : additions) existing.at(move) += increment;
    }
}

bool same_moves(const Sequence& a, const Sequence& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) {
        return x.context == y.context && x.move == y.move && x.sequence_start == y.sequence_start;
    });
}

bool usable_id(const std::string& id) {
    return id.find_first_not_of(" \t\r\n\f\v") != std::string::npos &&
           id.size() <= std::numeric_limits<std::uint32_t>::max();
}

std::vector<MoveProbability> initial_distribution(const std::vector<MoveId>& legal,
                                                 const std::vector<MoveProbability>& prior) {
    std::vector<MoveProbability> result;
    std::map<MoveId, std::size_t> index;
    for (MoveId move : legal) {
        if (index.emplace(move, result.size()).second) result.push_back({move, 0.0});
    }
    if (result.empty()) return result;
    double mass = 0.0;
    for (auto item : prior) {
        if (!std::isfinite(item.probability) || item.probability < 0.0 || item.probability > 1.0)
            throw std::invalid_argument("Opponent move prior must contain finite probabilities in [0,1]");
        const auto found = index.find(item.move);
        if (found == index.end()) continue;
        result[found->second].probability += item.probability;
        mass += item.probability;
    }
    const double uniform = 1.0 / static_cast<double>(result.size());
    for (auto& item : result)
        item.probability = mass == 0.0 ? uniform : 0.5 * uniform + 0.5 * (item.probability / mass);
    return result;
}

void smooth(std::vector<MoveProbability>& result, const Counts& counts) {
    constexpr double prior_samples = 8.0;
    double legal_samples = 0.0;
    for (auto& item : result) {
        const auto it = counts.find(item.move);
        const auto observed = it == counts.end() ? 0.0 : static_cast<double>(it->second);
        item.probability = prior_samples * item.probability + observed;
        legal_samples += observed;
    }
    for (auto& item : result) item.probability /= prior_samples + legal_samples;
}

// The checksum detects accidental corruption. IDs and contracts are also compared in full.
std::uint64_t checksum(std::string_view bytes) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : bytes) h = (h ^ c) * 1099511628211ULL;
    return h;
}

std::string match_filename(const std::string& id) {
    static constexpr char digits[] = "0123456789abcdef";
    auto h = checksum(id);
    std::string hex(16, '0');
    for (auto i = hex.rbegin(); i != hex.rend(); ++i) {
        *i = digits[h & 15];
        h >>= 4;
    }
    return "match-" + hex + ".bin";
}

template<class T>
void append_number(std::string& bytes, T number) {
    for (unsigned i = 0; i < sizeof(T); ++i) {
        bytes.push_back(static_cast<char>(number & 0xff));
        number >>= 8;
    }
}

void append_string(std::string& bytes, const std::string& value) {
    append_number(bytes, static_cast<std::uint32_t>(value.size()));
    bytes.append(value);
}

void append_key(std::string& bytes, const OpponentKey& key) {
    append_string(bytes, key.game);
    append_string(bytes, key.ruleset);
    append_string(bytes, key.opponent_id);
}

std::string identity_record(const OpponentKey& key) {
    std::string data = "FLOPPID1";
    append_key(data, key);
    append_number(data, checksum(data));
    return data;
}

std::string match_record(const OpponentKey& key, const std::string& id, const Sequence& moves) {
    // Boundary-free records retain their original encoding, including already-published immutable rows.
    const bool segmented = std::any_of(moves.begin(), moves.end(), [](const auto& move) { return move.sequence_start; });
    std::string data = segmented ? "FLOPPMT2" : "FLOPPMT1";
    append_key(data, key);
    append_string(data, id);
    append_number(data, static_cast<std::uint64_t>(moves.size()));
    for (const auto& item : moves) {
        append_number(data, item.context);
        append_number(data, item.move);
        if (segmented) data.push_back(item.sequence_start ? 1 : 0);
    }
    append_number(data, checksum(data));
    return data;
}

std::string read_bytes(const fs::path& path) {
    if (!fs::is_regular_file(fs::symlink_status(path)))
        throw std::runtime_error("Missing or invalid opponent record: " + path.u8string());
    const auto length = fs::file_size(path);
    if (length > std::string().max_size() || length > static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max()))
        throw std::runtime_error("Opponent record is too large");
    std::ifstream input(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(length), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(length)) || input.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Cannot read complete opponent record: " + path.u8string());
    return bytes;
}

class Reader {
public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}

    template<class T>
    T number() {
        auto data = take(sizeof(T));
        T result = 0;
        for (unsigned i = 0; i < sizeof(T); ++i)
            result |= static_cast<T>(static_cast<unsigned char>(data[i])) << (8 * i);
        return result;
    }

    std::string_view string() { return take(number<std::uint32_t>()); }
    std::size_t remaining() const { return bytes_.size(); }
    std::string_view take(std::size_t count) {
        if (count > bytes_.size()) throw std::runtime_error("Truncated opponent record");
        const auto prefix = bytes_.substr(0, count);
        bytes_.remove_prefix(count);
        return prefix;
    }

private:
    std::string_view bytes_;
};

std::pair<std::string, Sequence> decode_match(const std::string& bytes, const OpponentKey& key) {
    if (bytes.size() < 16) throw std::runtime_error("Truncated opponent match");
    const std::string_view input(bytes);
    const auto payload = input.substr(0, input.size() - 8);
    Reader footer(input.substr(payload.size()));
    if (checksum(payload) != footer.number<std::uint64_t>()) throw std::runtime_error("Opponent match checksum mismatch");
    Reader reader(payload);
    const auto format = reader.take(8);
    const bool segmented = format == "FLOPPMT2";
    if ((!segmented && format != "FLOPPMT1") || reader.string() != key.game || reader.string() != key.ruleset ||
        reader.string() != key.opponent_id) throw std::runtime_error("Opponent match contract mismatch");
    std::string id(reader.string());
    const auto count = reader.number<std::uint64_t>();
    const unsigned width = segmented ? 13 : 12;
    if (reader.remaining() % width != 0 || count != reader.remaining() / width)
        throw std::runtime_error("Opponent match length mismatch");
    Sequence moves;
    moves.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        ObservedMove move{reader.number<std::uint64_t>(), reader.number<MoveId>()};
        if (segmented) {
            const auto flag = reader.take(1).front();
            if (flag != 0 && flag != 1) throw std::runtime_error("Invalid opponent sequence boundary");
            move.sequence_start = flag != 0;
        }
        moves.push_back(move);
    }
    return {std::move(id), std::move(moves)};
}

class StagingFile {
public:
    explicit StagingFile(const fs::path& directory) {
        auto nonce = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
        for (;;) {
            path_ = directory / (".opponent-tmp-" + std::to_string(nonce++));
#ifdef _WIN32
            const int error = _wfopen_s(&output_, path_.c_str(), L"wbx");
#else
            output_ = std::fopen(path_.c_str(), "wbx");
            const int error = errno;
#endif
            if (output_) break;
            if (error != EEXIST)
                throw fs::filesystem_error("Create opponent staging file", path_, std::error_code(error, std::generic_category()));
        }
    }
    void write(const std::string& bytes) {
        if (std::fwrite(bytes.data(), 1, bytes.size(), output_) != bytes.size() || std::fflush(output_) != 0)
            throw std::runtime_error("Could not write opponent staging file");
#ifdef _WIN32
        const int flush_error = _commit(_fileno(output_));
#else
        const int flush_error = ::fsync(::fileno(output_));
#endif
        const int close_error = std::fclose(output_);
        output_ = nullptr;
        if (flush_error || close_error) throw std::runtime_error("Could not flush opponent staging file");
    }
    std::error_code publish(const fs::path& target) {
#ifdef _WIN32
        // Same-directory rename without MOVEFILE_REPLACE_EXISTING works on NTFS and removable volumes.
        if (!MoveFileExW(path_.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            return {static_cast<int>(GetLastError()), std::system_category()};
        path_.clear(); // The source name is now free for another writer.
        return {};
#else
        // A hard link atomically refuses replacement of an existing match or contract.
        std::error_code error;
        fs::create_hard_link(path_, target, error);
        return error;
#endif
    }
    ~StagingFile() {
        if (output_) std::fclose(output_);
        std::error_code ec;
        if (!path_.empty()) fs::remove(path_, ec);
    }
private:
    fs::path path_;
    std::FILE* output_ = nullptr;
};

void verify_file(const fs::path& target, const std::string& expected) {
    if (read_bytes(target) == expected) return;
    if (target.filename() == identity_name)
        throw std::runtime_error("Opponent store identity or rules contract differs or is corrupt: " + target.u8string());
    throw std::runtime_error("Conflicting or corrupted opponent record: " + target.u8string());
}

bool publish_once(const fs::path& target, const std::string& bytes) {
    if (fs::exists(target)) { verify_file(target, bytes); return false; }
    StagingFile staging(target.parent_path());
    staging.write(bytes);
    const auto ec = staging.publish(target);
    if (ec) {
        if (!fs::exists(target)) throw fs::filesystem_error("Publish opponent record", target, ec);
        verify_file(target, bytes);
        return false;
    }
    return true;
}

} // namespace

namespace detail {
std::uint64_t record_checksum(std::string_view bytes) {return checksum(bytes);}
std::string read_immutable_record(const fs::path& path) {return read_bytes(path);}
bool publish_immutable_record(const fs::path& path,const std::string& bytes) {return publish_once(path,bytes);}
}

struct OpponentModel::Impl {
    explicit Impl(OpponentKey value) : key(std::move(value)) {}
    OpponentKey key;
    mutable std::shared_mutex mutex;
    std::map<std::string, std::shared_ptr<const Sequence>> matches;
    Tables counts;
    std::uint64_t observations = 0;
    // Match publication holds both mutexes. A first freeze can copy counts
    // while a legacy ReadView still holds the main mutex on this or another thread.
    std::mutex snapshot_mutex;
    std::shared_ptr<const Snapshot> snapshot;
};

struct OpponentModel::Snapshot::Data {
    explicit Data(const Impl& source) : key(source.key), matches(source.matches.size()), counts(source.counts) {}
    OpponentKey key;
    std::size_t matches;
    Tables counts;
};

OpponentModel::Snapshot::Snapshot(const Impl& source) : data_(std::make_unique<const Data>(source)) {}
OpponentModel::Snapshot::~Snapshot() = default;
const OpponentKey& OpponentModel::Snapshot::key() const noexcept { return data_->key; }
std::size_t OpponentModel::Snapshot::match_count() const noexcept { return data_->matches; }

std::shared_ptr<const OpponentModel::Snapshot> OpponentModel::freeze() const {
    std::lock_guard lock(impl_->snapshot_mutex);
    if (!impl_->snapshot) impl_->snapshot = std::shared_ptr<const Snapshot>(new Snapshot(*impl_));
    return impl_->snapshot;
}

OpponentModel::OpponentModel(OpponentKey key) {
    if (!usable_id(key.game) || !usable_id(key.ruleset) || !usable_id(key.opponent_id))
        throw std::invalid_argument("A stable game, rules/vocabulary contract and opponent ID are required");
    impl_ = std::make_shared<Impl>(std::move(key));
}
OpponentModel::~OpponentModel() = default;
OpponentModel::OpponentModel(OpponentModel&&) noexcept = default;
OpponentModel& OpponentModel::operator=(OpponentModel&&) noexcept = default;

std::vector<MoveProbability> OpponentModel::predict(std::uint64_t context, const std::vector<MoveId>& recent,
                                                   const std::vector<MoveId>& legal,
                                                   const std::vector<MoveProbability>& prior) const {
    return read().predict(context, recent, legal, prior);
}

std::vector<MoveProbability> OpponentModel::marginal(const std::vector<MoveId>& legal) const {
    return read().marginal(legal);
}

OpponentModel::ReadView OpponentModel::read() const { return ReadView(impl_); }

OpponentModel::ReadView::ReadView(std::shared_ptr<const Impl> state)
    : state_(std::move(state)), lock_(state_->mutex) {}

OpponentModel::ReadView& OpponentModel::ReadView::operator=(ReadView&& other) noexcept {
    if (this != &other) {
        lock_ = std::move(other.lock_);
        state_ = std::move(other.state_);
    }
    return *this;
}

std::size_t OpponentModel::ReadView::match_count() const { return state_->matches.size(); }

namespace {
std::vector<MoveProbability> marginal_from(const Tables& counts, const std::vector<MoveId>& legal) {
    auto result = initial_distribution(legal, {});
    const auto global = counts.find(Situation{false, 0, 0, 0, 0});
    if (result.empty() || global == counts.end()) return result;
    double total = static_cast<double>(result.size());
    for (auto& item : result) {
        const auto found = global->second.find(item.move);
        const double observed = found == global->second.end() ? 0.0 : static_cast<double>(found->second);
        item.probability = 1.0 + observed;
        total += observed;
    }
    for (auto& item : result) item.probability /= total;
    return result;
}

std::vector<MoveProbability> predict_from(const Tables& counts, std::uint64_t context,
    const std::vector<MoveId>& recent, const std::vector<MoveId>& legal, const std::vector<MoveProbability>& prior) {
    auto result = initial_distribution(legal, prior);
    if (result.empty()) return result;
    const auto depth = static_cast<unsigned>(std::min<std::size_t>(recent.size(), 2));
    const auto last = depth ? recent.back() : 0;
    const auto older = depth == 2 ? recent[recent.size() - 2] : 0;
    visit_situations(context, depth, older, last, [&](const Situation& situation) {
        const auto it = counts.find(situation);
        if (it != counts.end()) smooth(result, it->second);
    });
    return result;
}
} // namespace

std::vector<MoveProbability> OpponentModel::ReadView::marginal(const std::vector<MoveId>& legal) const {
    return marginal_from(state_->counts, legal);
}
std::vector<MoveProbability> OpponentModel::Snapshot::marginal(const std::vector<MoveId>& legal) const {
    return marginal_from(data_->counts, legal);
}
std::vector<MoveProbability> OpponentModel::ReadView::predict(std::uint64_t context, const std::vector<MoveId>& recent,
    const std::vector<MoveId>& legal, const std::vector<MoveProbability>& prior) const {
    return predict_from(state_->counts, context, recent, legal, prior);
}
std::vector<MoveProbability> OpponentModel::Snapshot::predict(std::uint64_t context, const std::vector<MoveId>& recent,
    const std::vector<MoveId>& legal, const std::vector<MoveProbability>& prior) const {
    return predict_from(data_->counts, context, recent, legal, prior);
}

bool OpponentModel::commit_match(const std::string& match_id, const Sequence& moves, bool complete) {
    if (!complete) return false;
    if (!usable_id(match_id)) throw std::invalid_argument("A stable completed match ID is required");
    std::shared_ptr<const Snapshot> retired;
    std::unique_lock lock(impl_->mutex);
    const auto found = impl_->matches.find(match_id);
    if (found != impl_->matches.end()) {
        if (!same_moves(*found->second, moves)) throw std::invalid_argument("Completed match ID reused with other decisions");
        return false;
    }
    if (moves.size() > std::numeric_limits<std::uint64_t>::max() - impl_->observations)
        throw std::overflow_error("Opponent observation count overflow");
    auto added = count_match(moves);
    auto record = std::make_shared<const Sequence>(moves);
    std::lock_guard publishing(impl_->snapshot_mutex);
    impl_->matches.emplace(match_id, std::move(record));
    merge_counts(impl_->counts, added);
    impl_->observations += moves.size();
    retired = std::move(impl_->snapshot);
    return true;
}

std::size_t OpponentModel::match_count() const {
    std::shared_lock lock(impl_->mutex);
    return impl_->matches.size();
}

void OpponentModel::save(const fs::path& directory) const {
    if (directory.empty()) throw std::invalid_argument("Opponent storage directory is required");
    fs::create_directories(directory);
    const auto identity = directory / identity_name;
    if (!fs::exists(identity)) {
        for (const auto& entry : fs::directory_iterator(directory)) {
            const auto name = entry.path().filename().u8string();
            if (name.rfind(".opponent-tmp-", 0) != 0 && !fs::exists(identity))
                throw std::runtime_error("Nonempty opponent store has no contract");
        }
    }
    publish_once(identity, identity_record(impl_->key));
    decltype(impl_->matches) matches;
    {
        std::shared_lock lock(impl_->mutex);
        matches = impl_->matches;
    }
    for (const auto& [id, moves] : matches)
        publish_once(directory / match_filename(id), match_record(impl_->key, id, *moves));
}

OpponentModel OpponentModel::load(const fs::path& directory, const OpponentKey& expected) {
    if (directory.empty()) throw std::invalid_argument("Opponent storage directory is required");
    OpponentModel result(expected);
    verify_file(directory / identity_name, identity_record(expected));
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto name = entry.path().filename().u8string();
        if (name == identity_name || name.rfind(".opponent-tmp-", 0) == 0) continue;
        if (name.rfind("match-", 0) != 0 || !fs::is_regular_file(entry.symlink_status()))
            throw std::runtime_error("Unexpected entry in opponent store: " + name);
        auto [id, moves] = decode_match(read_bytes(entry.path()), expected);
        if (name != match_filename(id)) throw std::runtime_error("Opponent match filename does not match its ID");
        result.commit_match(id, moves, true);
    }
    return result;
}

} // namespace fightlab::strategy
