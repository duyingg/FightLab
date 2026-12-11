#include "command_sequence.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <istream>
#include <limits>
#include <map>
#include <mutex>
#include <ostream>
#include <shared_mutex>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace fightlab::strategy {
namespace {
constexpr std::size_t history_limit = 8;
struct Key {
    std::uint64_t coarse{}, detail{};
    unsigned level{}, length{};
    std::array<MoveId, history_limit> suffix{};
    bool operator<(const Key& other) const noexcept {
        return std::tie(level,coarse,detail,length,suffix) <
               std::tie(other.level,other.coarse,other.detail,other.length,other.suffix);
    }
};

template<class Visit>
void visit_keys(const CommandSituation& situation, Visit visit) {
    constexpr std::array<unsigned,5> lengths{1,1,4,4,8};
    for (unsigned i=0; i<lengths.size(); ++i) {
        const unsigned n = situation.recent.empty() && i<2 ? 0 : lengths[i];
        if (situation.recent.size()<n) continue;
        Key key;
        key.level = i+1;
        key.length = n;
        if (i>=1) key.coarse = situation.coarse;
        if (i>=3) key.detail = situation.detail;
        std::copy(situation.recent.end()-n, situation.recent.end(), key.suffix.begin());
        visit(key);
    }
}

struct Counts {
    std::size_t samples{}, matches{}, scored_samples{}, scored_matches{};
    std::size_t sequence_id{}; // Local to a frozen table, rebuilt on load.
    long double mass{}, value{};
    void add(const Counts& other) noexcept {
        samples += other.samples;
        matches += other.matches;
        scored_samples += other.scored_samples;
        scored_matches += other.scored_matches;
        mass += other.mass;
        value += other.value;
    }
};
struct Bucket {
    using Words = std::map<CommandSequence, Counts>;
    std::size_t samples{}, matches{};
    Words words;
    // Only an immutable snapshot indexes its own stable map nodes.
    std::vector<const Words::value_type*> ranked;
};
using Table = std::map<Key,Bucket>;

std::size_t index_table(Table& table) {
    std::map<CommandSequence,std::size_t> vocabulary;
    for (auto& entry : table) {
        auto& bucket=entry.second;
        bucket.ranked.reserve(bucket.words.size());
        for (auto& word : bucket.words) {
            // Freeze in binary64 so a deployed model and the snapshot used
            // to approve it use the same statistics on all supported ABIs.
            word.second.mass=static_cast<double>(word.second.mass);
            word.second.value=static_cast<double>(word.second.value);
            word.second.sequence_id=vocabulary.try_emplace(word.first,vocabulary.size()).first->second;
            bucket.ranked.push_back(&word);
        }
        std::sort(bucket.ranked.begin(),bucket.ranked.end(),[](const auto* a, const auto* b) {
            return a->second.mass!=b->second.mass ? a->second.mass>b->second.mass : a->first<b->first;
        });
    }
    return vocabulary.size();
}

template<class T> void append(std::string& bytes, const T& value) {
    bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void record_row(std::string& bytes, const SequenceObservation& row) {
    // Keep exact evidence for retry/conflict checks without storing two
    // heap-allocated vectors for each raw row. Only the used suffix matters.
    append(bytes,row.situation.coarse);
    append(bytes,row.situation.detail);
    const auto n = static_cast<std::uint8_t>(std::min(history_limit,row.situation.recent.size()));
    append(bytes,n);
    for (auto it=row.situation.recent.end()-n; it!=row.situation.recent.end(); ++it) append(bytes,*it);
    for (auto command : row.commands) append(bytes,command);
    const auto measured = static_cast<std::uint8_t>(row.value.has_value());
    append(bytes,measured);
    if (row.value) {
        const double value = *row.value==0. ? 0. : *row.value;
        append(bytes,value);
    }
}
bool preferred(const SequenceCandidate& a, const SequenceCandidate& b) {
    if (a.probability != b.probability) return a.probability>b.probability;
    if (a.incumbent != b.incumbent) return a.incumbent;
    return a.commands<b.commands;
}

struct Tier {
    const Bucket* bucket;
    const Counts* incumbent;
    unsigned level;
    long double weight{};
    std::size_t cursor{};
    long double upper_bound() const {
        return cursor<bucket->ranked.size() ? weight*bucket->ranked[cursor]->second.mass : 0.;
    }
};

// Typical top-k requests visit only a few words. A long filtered scan
// upgrades to a single bitmap; cancellation never tears down a tree of
// per-sequence allocations on the simulation thread.
class VisitedSequences {
    static constexpr std::size_t small_capacity=32;
    std::array<std::size_t,small_capacity> small_{};
    std::size_t used_=0, vocabulary_;
    std::vector<std::uint64_t> bits_;
    bool mark(std::size_t id) {
        const auto mask=std::uint64_t{1}<<(id%64);
        auto& block=bits_[id/64];
        const bool fresh=!(block&mask);
        block|=mask;
        return fresh;
    }
public:
    explicit VisitedSequences(std::size_t vocabulary) : vocabulary_(vocabulary) {}
    bool insert(std::size_t id) {
        if (!bits_.empty()) return mark(id);
        if (std::find(small_.begin(),small_.begin()+used_,id)!=small_.begin()+used_) return false;
        if (used_<small_capacity) {small_[used_++]=id; return true;}
        bits_.resize(vocabulary_/64+bool(vocabulary_%64));
        for (auto previous : small_) mark(previous);
        return mark(id);
    }
};

// Fixed-width reals and a checksum footer are little-endian. Unsigned counts
// and command IDs use base-128 varints to keep sparse game vocabularies compact.
constexpr char magic[]="FLSEQ001";
constexpr std::uint64_t offset_basis=14695981039346656037ULL, fnv_prime=1099511628211ULL;

class Output {
    std::streambuf& stream_;
    std::uint64_t hash_=offset_basis;
    void raw(unsigned char byte) {
        if (stream_.sputc(static_cast<char>(byte))==std::char_traits<char>::eof())
            throw std::runtime_error("cannot write command sequence model");
    }
public:
    explicit Output(std::ostream& stream) : stream_(*stream.rdbuf()) {}
    void byte(unsigned char value) { raw(value); hash_=(hash_^value)*fnv_prime; }
    void number(std::uint64_t n) {
        while (n>=128) { byte(static_cast<unsigned char>((n&127)|128)); n>>=7; }
        byte(static_cast<unsigned char>(n));
    }
    void real(double value) {
        static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559);
        std::uint64_t bits;
        std::memcpy(&bits,&value,sizeof(bits));
        for (unsigned i=0;i<8;++i) { byte(static_cast<unsigned char>(bits)); bits>>=8; }
    }
    void finish() {
        for (unsigned i=0;i<8;++i) raw(static_cast<unsigned char>(hash_>>(8*i)));
    }
};

void require_file(bool condition) {
    if (!condition) throw std::runtime_error("invalid or damaged command sequence model");
}

class Input {
    std::streambuf& stream_;
    std::uint64_t hash_=offset_basis;
    unsigned char raw() {
        const auto b=stream_.sbumpc();
        require_file(b!=std::char_traits<char>::eof());
        return static_cast<unsigned char>(b);
    }
public:
    explicit Input(std::istream& stream) : stream_(*stream.rdbuf()) {}
    unsigned char byte() { const auto b=raw(); hash_=(hash_^b)*fnv_prime; return b; }
    std::uint64_t number() {
        std::uint64_t result=0;
        for (unsigned shift=0;shift<64;shift+=7) {
            const auto b=byte();
            require_file(shift!=63 || b<=1);
            result|=std::uint64_t(b&127)<<shift;
            if (b<128) {
                require_file(!shift || b); // unique encoding
                return result;
            }
        }
        throw std::runtime_error("oversized command sequence field");
    }
    std::size_t count() {
        const auto n=number();
        require_file(n<=(std::numeric_limits<std::size_t>::max)());
        return static_cast<std::size_t>(n);
    }
    MoveId move() {
        const auto n=number();
        require_file(n<=(std::numeric_limits<MoveId>::max)());
        return static_cast<MoveId>(n);
    }
    double real() {
        std::uint64_t bits=0;
        for (unsigned i=0;i<8;++i) bits|=std::uint64_t(byte())<<(8*i);
        double value;
        std::memcpy(&value,&bits,sizeof(value));
        require_file(std::isfinite(value));
        return value;
    }
    void finish() {
        std::uint64_t stored=0;
        for (unsigned i=0;i<8;++i) stored|=std::uint64_t(raw())<<(8*i);
        require_file(stored==hash_ && stream_.sgetc()==std::char_traits<char>::eof());
    }
};
} // namespace

struct CommandSequenceModel::Impl {
    Impl(std::size_t horizon_, double prior_, std::size_t minimum_, std::string schema_)
        : horizon(horizon_), prior(prior_), minimum(minimum_), schema(std::move(schema_)) {}
    std::size_t horizon;
    double prior;
    std::size_t minimum;
    std::string schema;
    Table table;
    std::map<std::string,std::string> records;
    mutable std::shared_mutex mutex;
    mutable std::mutex builders;
    mutable std::shared_ptr<const Snapshot> cached;
};
struct CommandSequenceModel::Snapshot::Data {
    std::size_t horizon{}, minimum{}, matches{}, vocabulary{};
    double prior{};
    std::string schema;
    Table table;
};

const SequenceCandidate& SequenceMenu::behavioral() const {
    if (candidates.empty()) throw std::logic_error("empty command menu");
    return candidates.front();
}
const SequenceCandidate& SequenceMenu::by_value() const {
    const auto original=std::find_if(candidates.begin(),candidates.end(),[](const auto& c){return c.incumbent;});
    if (original==candidates.end()) throw std::logic_error("command menu has no incumbent");
    const auto* best=&*original;
    double margin=0;
    for (const auto& candidate : candidates) {
        if (candidate.advantage && *candidate.advantage>margin) {
            margin=*candidate.advantage;
            best=&candidate;
        }
    }
    return *best;
}

CommandSequenceModel::CommandSequenceModel(std::size_t horizon, double prior_matches, std::size_t min_value_matches,
                                         std::string schema)
    : impl_(std::make_unique<Impl>(horizon,prior_matches,min_value_matches,std::move(schema))) {
    if (!horizon || !std::isfinite(prior_matches) || prior_matches<=0. || !min_value_matches)
        throw std::invalid_argument("invalid command horizon, prior or independent match threshold");
}
CommandSequenceModel::~CommandSequenceModel() = default;
CommandSequenceModel::CommandSequenceModel(CommandSequenceModel&&) noexcept = default;
CommandSequenceModel& CommandSequenceModel::operator=(CommandSequenceModel&&) noexcept = default;

bool CommandSequenceModel::observe_match(const std::string& id, bool complete, const std::vector<SequenceObservation>& rows) {
    if (id.find_first_not_of(" \t\n\r\v\f")==std::string::npos)
        throw std::invalid_argument("a completed match needs a stable ID");
    if (!complete) return false;
    Table additions;
    std::map<std::string,std::string> record{{id,{}}};
    auto& witness=record.begin()->second;
    for (const auto& row : rows) {
        if (row.commands.size()!=impl_->horizon ||
            (row.value && (!std::isfinite(*row.value) || *row.value < -1. || *row.value > 1.)))
            throw std::invalid_argument("incorrect sequence length or non-finite/out-of-range payoff");
        record_row(witness,row);
        visit_keys(row.situation,[&](const Key& key) {
            auto& bucket=additions[key];
            ++bucket.samples;
            auto& counts=bucket.words[row.commands];
            ++counts.samples;
            if (row.value) { ++counts.scored_samples; counts.value+=*row.value; }
        });
    }
    for (auto& entry : additions) {
        auto& bucket=entry.second;
        bucket.matches=1;
        for (auto& word : bucket.words) {
            auto& counts=word.second;
            counts.matches=1;
            counts.mass=static_cast<long double>(counts.samples)/bucket.samples;
            if (counts.scored_samples) {
                counts.scored_matches=1;
                counts.value/=counts.scored_samples;
            }
        }
    }
    std::unique_lock lock(impl_->mutex);
    const auto saved=impl_->records.find(id);
    if (saved!=impl_->records.end()) {
        if (saved->second==witness) return false;
        throw std::invalid_argument("different sequence evidence for the same completed match");
    }
    // Preallocated nodes publish as one transaction. Stats for a shared
    // bucket count each contributing game exactly once.
    impl_->records.merge(record);
    impl_->table.merge(additions);
    for (auto& [key,added] : additions) {
        auto& total=impl_->table.find(key)->second;
        total.samples+=added.samples;
        ++total.matches;
        total.words.merge(added.words);
        for (const auto& [word,counts] : added.words) total.words.find(word)->second.add(counts);
    }
    return true;
}

CommandSequenceModel::Snapshot::Snapshot(std::shared_ptr<const Data> data) : data_(std::move(data)) {}
std::size_t CommandSequenceModel::Snapshot::match_count() const noexcept { return data_->matches; }
std::size_t CommandSequenceModel::Snapshot::horizon() const noexcept { return data_->horizon; }
const std::string& CommandSequenceModel::Snapshot::schema() const noexcept { return data_->schema; }

std::shared_ptr<const CommandSequenceModel::Snapshot> CommandSequenceModel::freeze() const {
    {
        std::shared_lock read(impl_->mutex);
        if (impl_->cached && impl_->cached->match_count()==impl_->records.size()) return impl_->cached;
    }
    std::unique_lock builder(impl_->builders);
    auto data=std::make_shared<Snapshot::Data>();
    {
        std::shared_lock read(impl_->mutex);
        if (impl_->cached && impl_->cached->match_count()==impl_->records.size()) return impl_->cached;
        data->matches=impl_->records.size();
        data->horizon=impl_->horizon;
        data->prior=impl_->prior;
        data->minimum=impl_->minimum;
        data->schema=impl_->schema;
        data->table=impl_->table;
    }
    data->vocabulary=index_table(data->table);
    auto next=std::shared_ptr<const Snapshot>(new Snapshot(std::move(data)));
    std::shared_ptr<const Snapshot> retired;
    {
        std::unique_lock publish(impl_->mutex);
        retired=std::exchange(impl_->cached,next);
    }
    return next;
}

SequenceMenu CommandSequenceModel::Snapshot::propose(const CommandSituation& situation, const CommandSequence& incumbent,
                                    std::size_t limit, const std::function<bool(const CommandSequence&)>& legal,
                                    const std::function<void()>& checkpoint) const {
    if (checkpoint) checkpoint();
    if (incumbent.size()!=data_->horizon || (legal && !legal(incumbent)))
        throw std::invalid_argument("the incumbent must be an executable sequence of the configured length");
    std::vector<Tier> tiers;
    visit_keys(situation,[&](const Key& key) {
        const auto found=data_->table.find(key);
        if (found==data_->table.end()) return;
        const auto& bucket=found->second;
        auto original=bucket.words.find(incumbent);
        tiers.push_back({&bucket, original==bucket.words.end() ? nullptr : &original->second, key.level});
    });
    long double prior=1.;
    for (auto it=tiers.rbegin(); it!=tiers.rend(); ++it) {
        const long double denominator=data_->prior+static_cast<long double>(it->bucket->matches);
        it->weight=prior/denominator;
        prior=it->weight*data_->prior;
    }
    const auto hold=situation.recent.empty() ? incumbent : CommandSequence(data_->horizon,situation.recent.back());
    auto estimate=[&](const CommandSequence& sequence) {
        SequenceCandidate result;
        result.commands=sequence;
        result.incumbent=sequence==incumbent;
        long double probability=sequence==hold ? prior : 0.;
        for (const auto& tier : tiers) {
            const auto word=tier.bucket->words.find(sequence);
            if (word==tier.bucket->words.end()) continue;
            const auto& counts=word->second;
            probability+=tier.weight*counts.mass;
            result.matches=counts.matches;
            result.samples=counts.samples;
            result.support_level=tier.level;
            if (!tier.incumbent || std::min(counts.scored_matches,tier.incumbent->scored_matches)<data_->minimum) continue;
            const auto min_support=std::min(counts.scored_matches,tier.incumbent->scored_matches);
            const auto difference=counts.value/counts.scored_matches-tier.incumbent->value/tier.incumbent->scored_matches;
            result.advantage=static_cast<double>(difference*min_support/(static_cast<long double>(min_support)+data_->prior));
            result.value_matches=counts.scored_matches;
            result.incumbent_value_matches=tier.incumbent->scored_matches;
            result.value_level=tier.level;
        }
        result.probability=static_cast<double>(std::min(1.0L,probability));
        return result;
    };

    SequenceMenu menu;
    auto original=estimate(incumbent);
    // Score a sequence exactly across all active tables on first sight.
    // The sum of the next unseen masses bounds every unseen sequence. This
    // gives the same top K as exhaustive enumeration without scoring the
    // long tail on each frame. Ties are fully examined.
    auto consider=[&](const CommandSequence& sequence) {
        if (legal && !legal(sequence)) return;
        auto candidate=estimate(sequence);
        if (!limit) { menu.candidates.push_back(std::move(candidate)); return; }
        if (menu.candidates.size()==limit-1 && !preferred(candidate,menu.candidates.back())) return;
        auto position=std::lower_bound(menu.candidates.begin(),menu.candidates.end(),candidate,preferred);
        menu.candidates.insert(position,std::move(candidate));
        if (menu.candidates.size()==limit) menu.candidates.pop_back();
    };
    if (limit!=1) {
        VisitedSequences visited(data_->vocabulary);
        if (hold!=incumbent) consider(hold);
        unsigned work=0;
        for (;;) {
            if (checkpoint && ++work==32) { work=0; checkpoint(); }
            Tier* next=nullptr;
            long double bound=0., largest=0.;
            for (auto& tier : tiers) {
                const auto head=tier.upper_bound();
                bound+=head;
                if (tier.cursor<tier.bucket->ranked.size() && (!next || head>largest)) { next=&tier; largest=head; }
            }
            if (!next) break;
            constexpr double slack=8*std::numeric_limits<double>::epsilon();
            if (limit && menu.candidates.size()==limit-1 && menu.candidates.back().probability>bound+slack) break;
            const auto& word=*next->bucket->ranked[next->cursor++];
            if (visited.insert(word.second.sequence_id) && word.first!=incumbent && word.first!=hold) consider(word.first);
        }
    }
    menu.candidates.push_back(std::move(original));
    unsigned comparisons=0;
    std::sort(menu.candidates.begin(),menu.candidates.end(),[&](const auto& a,const auto& b) {
        if (checkpoint && ++comparisons==32) {comparisons=0;checkpoint();}
        return preferred(a,b);
    });
    long double covered=0.;
    for (const auto& candidate : menu.candidates) {
        covered+=candidate.probability;
        if (checkpoint && ++comparisons==32) {comparisons=0;checkpoint();}
    }
    menu.covered_probability=static_cast<double>(std::min(1.0L,covered));
    return menu;
}

void CommandSequenceModel::Snapshot::write(std::ostream& output) const {
    if (data_->schema.find_first_not_of(" \t\n\r\v\f")==std::string::npos)
        throw std::invalid_argument("a deployed command model requires its input and situation schema");
    if (!output || !output.rdbuf()) throw std::runtime_error("command model output is not writable");
    Output out(output);
    for (std::size_t i=0;i<sizeof(magic)-1;++i) out.byte(magic[i]);
    out.number(data_->schema.size());
    for (unsigned char c : data_->schema) out.byte(c);
    out.number(data_->horizon); out.real(data_->prior); out.number(data_->minimum); out.number(data_->matches);
    out.number(data_->table.size());
    for (const auto& [key,bucket] : data_->table) {
        out.byte(static_cast<unsigned char>(key.level)); out.byte(static_cast<unsigned char>(key.length));
        out.number(key.coarse); out.number(key.detail);
        for (unsigned i=0;i<key.length;++i) out.number(key.suffix[i]);
        out.number(bucket.samples); out.number(bucket.matches); out.number(bucket.words.size());
        for (const auto& [word,c] : bucket.words) {
            for (MoveId move : word) out.number(move);
            out.number(c.samples); out.number(c.matches); out.number(c.scored_samples); out.number(c.scored_matches);
            out.real(static_cast<double>(c.mass)); out.real(static_cast<double>(c.value));
        }
    }
    out.finish();
}

std::shared_ptr<const CommandSequenceModel::Snapshot> CommandSequenceModel::Snapshot::read(
        std::istream& input, const std::string& expected_schema) {
    if (expected_schema.find_first_not_of(" \t\n\r\v\f")==std::string::npos)
        throw std::invalid_argument("supply the expected command model schema");
    require_file(input.good() && input.rdbuf());
    Input in(input);
    for (std::size_t i=0;i<sizeof(magic)-1;++i) require_file(in.byte()==magic[i]);
    require_file(in.count()==expected_schema.size());
    for (unsigned char c : expected_schema) require_file(in.byte()==c);
    auto data=std::make_shared<Data>();
    data->schema=expected_schema;
    data->horizon=in.count(); data->prior=in.real(); data->minimum=in.count(); data->matches=in.count();
    require_file(data->horizon && data->prior>0. && data->minimum);
    const auto buckets=in.count();
    for (std::size_t n=0;n<buckets;++n) {
        Key key;
        key.level=in.byte(); key.length=in.byte(); key.coarse=in.number(); key.detail=in.number();
        require_file(key.level>=1 && key.level<=5 && (key.level!=1 || key.coarse==0) &&
                     (key.level>=4 || key.detail==0) &&
                     (key.level<=2 ? key.length<=1 : key.length==(key.level==5 ? 8u : 4u)));
        for (unsigned i=0;i<key.length;++i) key.suffix[i]=in.move();
        auto [entry,fresh]=data->table.try_emplace(key);
        require_file(fresh);
        auto& bucket=entry->second;
        bucket.samples=in.count(); bucket.matches=in.count();
        const auto words=in.count();
        require_file(bucket.matches && bucket.matches<=data->matches && bucket.samples>=bucket.matches &&
                     words && words<=bucket.samples);
        auto remaining=bucket.samples;
        long double mass=0.;
        for (std::size_t w=0;w<words;++w) {
            CommandSequence sequence;
            for (std::size_t i=0;i<data->horizon;++i) sequence.push_back(in.move());
            Counts c;
            c.samples=in.count(); c.matches=in.count(); c.scored_samples=in.count(); c.scored_matches=in.count();
            c.mass=in.real(); c.value=in.real();
            require_file(c.matches && c.matches<=bucket.matches && c.samples>=c.matches && c.samples<=remaining &&
                         c.scored_samples<=c.samples && c.scored_matches<=c.matches && c.scored_matches<=c.scored_samples &&
                         (c.scored_matches==0)==(c.scored_samples==0) && c.mass>0. && c.mass<=c.matches &&
                         std::abs(c.value)<=c.scored_matches);
            remaining-=c.samples;
            mass+=c.mass;
            require_file(bucket.words.emplace(std::move(sequence),c).second);
        }
        const auto tolerance=16.L*std::numeric_limits<double>::epsilon()*words*bucket.matches;
        require_file(!remaining && std::abs(mass-bucket.matches)<=tolerance);
    }
    in.finish();
    data->vocabulary=index_table(data->table);
    return std::shared_ptr<const Snapshot>(new Snapshot(std::move(data)));
}

} // namespace fightlab::strategy
