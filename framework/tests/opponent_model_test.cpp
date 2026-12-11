#include "strategy/opponent_model.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace s = fightlab::strategy;
namespace fs = std::filesystem;

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class F>
void must_throw(F operation, const char* message) {
    try { operation(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}

double probability(const std::vector<s::MoveProbability>& prediction, s::MoveId move) {
    double sum = 0.0, selected = 0.0;
    for (const auto& item : prediction) {
        require(std::isfinite(item.probability) && item.probability > 0.0, "positive legal support");
        sum += item.probability;
        if (item.move == move) selected = item.probability;
    }
    require(std::abs(sum - 1.0) < 1e-12, "normalized prediction");
    return selected;
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        do { path = fs::temp_directory_path() / ("fightlab-opponent-test-" + std::to_string(stamp++)); }
        while (!fs::create_directory(path));
    }
    ~TempDirectory() { std::error_code ec; fs::remove_all(path, ec); }
};

void cold_start_and_complete_matches() {
    const s::OpponentKey key{"example", "rules-v1/moves-v2", "player-one"};
    s::OpponentModel model(key);
    const std::vector<s::MoveId> legal{9, 4, 9};
    const auto cold = model.predict(11, {}, legal);
    require(cold.size() == 2 && cold[0].move == 9 && cold[1].move == 4, "unique legal order");
    require(probability(cold, 9) == 0.5, "uniform cold start");
    auto prior = model.predict(11, {}, legal, {{4, 1.0}, {99, 1.0}});
    require(probability(prior, 4) > 0.5 && probability(prior, 9) > 0, "restricted prior with smoothing");
    require(model.predict(11, {}, {}).empty(), "empty menu");
    must_throw([&] { model.predict(11, {}, legal, {{4, std::numeric_limits<double>::quiet_NaN()}}); },
               "invalid prior");
    must_throw([] { s::OpponentModel bad({"example", "rules-v1", " \t"}); }, "stable identity required");
    must_throw([] { s::OpponentModel bad({"example", "", "player"}); }, "rules contract required");
    const std::vector<s::ObservedMove> first{{11, 9}, {11, 9}, {11, 9}};
    require(!model.commit_match("a", first, false), "unfinished game rejected");
    require(model.match_count() == 0 && probability(model.predict(11, {}, legal), 9) == 0.5,
            "future observations from the current game are withheld");
    require(model.commit_match("a", first, true), "first completed game");
    const double after = probability(model.predict(11, {}, legal), 9);
    require(after > 0.5 && !model.commit_match("a", first, true), "same import is idempotent");
    must_throw([&] { model.commit_match("a", {{11, 4}}, true); }, "conflicting reused match ID");
    for (int i = 0; i < 12; ++i)
        require(probability(model.predict(11, {}, legal), 9) == after, "queries do not update evidence");
    require(model.match_count() == 1, "only accepted complete matches count");
    const std::vector<s::ObservedMove> changed{{11, 4}, {11, 4}, {11, 4}};
    for (int i = 0; i < 4; ++i) model.commit_match("changed-" + std::to_string(i), changed, true);
    require(probability(model.predict(11, {}, legal), 4) > 0.5, "new matches change the preferred response");
    require(probability(model.predict(777, {}, {4, 9, 18}), 4) > probability(model.predict(777, {}, {4, 9, 18}), 18),
            "unseen contexts back off to opponent tendency");
    require(probability(model.predict(11, {}, {18}), 18) == 1.0, "learned illegal moves excluded");
    s::OpponentModel opponent_b({"example", "rules-v1/moves-v2", "player-two"});
    require(probability(opponent_b.predict(11, {}, legal), 9) == 0.5, "same role cannot merge player identities");
    opponent_b.commit_match("a", first, true);
    require(probability(opponent_b.predict(11, {}, legal), 9) > 0.5, "different opponent, different tendency");
}

void contexts_and_ordered_history() {
    s::OpponentModel model({"example", "v1", "visible-opponent"});
    for (int i = 0; i < 8; ++i) {
        model.commit_match("left-" + std::to_string(i), {{0, 6}, {0, 5}, {88, 3}, {11, 3}}, true);
        model.commit_match("right-" + std::to_string(i), {{0, 5}, {0, 6}, {88, 7}, {22, 7}}, true);
        model.commit_match("long-left-" + std::to_string(i), {{0, 6}, {0, 8}, {99, 3}}, true);
        model.commit_match("long-right-" + std::to_string(i), {{0, 5}, {0, 8}, {99, 7}}, true);
    }
    require(probability(model.predict(88, {6, 5}, {3, 7}), 3) > 0.5, "ordered previous moves, first branch");
    require(probability(model.predict(88, {5, 6}, {3, 7}), 7) > 0.5, "ordered previous moves, second branch");
    require(probability(model.predict(11, {}, {3, 7}), 3) > 0.5, "context-specific tendency");
    require(probability(model.predict(22, {}, {3, 7}), 7) > 0.5, "other context reverses choice");
    require(probability(model.predict(99, {6, 8}, {3, 7}), 3) > 0.5 &&
            probability(model.predict(99, {5, 8}, {3, 7}), 7) > 0.5,
            "penultimate move distinguishes identical last moves in the same context");
    s::OpponentModel boundary({"example", "v1", "other"});
    for (int i = 0; i < 8; ++i) {
        boundary.commit_match("end-" + std::to_string(i), {{0, 3}}, true);
        boundary.commit_match("start-" + std::to_string(i), {{0, 7}}, true);
    }
    require(probability(boundary.predict(0, {3}, {3, 7}), 7) == 0.5, "history resets between matches");
}

void add_one_marginal() {
    s::OpponentModel model({"example", "v1", "player-A"});
    const std::vector<s::MoveId> menu{42, 7, 3, 7};
    auto cold = model.marginal(menu);
    require(cold.size() == 3 && cold[0].move == 42 && cold[1].move == 7 && cold[2].move == 3,
            "marginal keeps the first legal order and removes duplicates");
    require(probability(cold, 3) == 1.0 / 3 && model.marginal({}).empty(), "cold and empty marginals");
    const std::vector<s::ObservedMove> a{{1, 3}, {2, 99}, {1, 3}};
    model.commit_match("a", a, true);
    model.commit_match("b", {{21, 3}, {30, 7, true}, {1, 99}}, true);
    model.commit_match("a", a, true);
    model.commit_match("pending", {{21, 7}, {21, 7}}, false);
    auto learned = model.marginal(menu);
    require(probability(learned, 3) == 4.0 / 7 && probability(learned, 7) == 2.0 / 7 &&
            probability(learned, 42) == 1.0 / 7, "one pseudocount each, completed legal observations across contexts");
    require(probability(model.marginal({7, 42}), 7) == 2.0 / 3 &&
            probability(model.marginal({42, 42}), 42) == 1, "filter before normalizing marginal counts");
    s::OpponentModel other({"example", "v1", "player-B"});
    require(probability(other.marginal(menu), 3) == 1.0 / 3, "marginal counts stay within one opponent");
}

void heldout_prediction_and_parallel_delivery() {
    s::OpponentModel model({"forecast", "observations-1", "controller-A"});
    const std::vector<s::ObservedMove> example{{20, 4}, {21, 9}, {20, 4}, {21, 9}};
    const std::vector<s::ObservedMove> heldout{{21, 9}, {20, 4}, {20, 4}, {21, 9}, {20, 4}, {21, 9}};
    const auto log_loss = [&] {
        double total = 0.0;
        std::vector<s::MoveId> prior_moves;
        for (auto observation : heldout) {
            total -= std::log(probability(model.predict(observation.context, prior_moves, {4, 9}), observation.move));
            prior_moves.push_back(observation.move);
        }
        return total / static_cast<double>(heldout.size());
    };
    const double before = log_loss();
    std::atomic<unsigned> accepted{0};
    auto import = [&] {
        for (int i = 0; i < 16; ++i)
            if (model.commit_match("known-" + std::to_string(i), example, true)) ++accepted;
    };
    std::thread another(import);
    import();
    another.join();
    const double after = log_loss();
    require(model.match_count() == 16 && accepted == 16, "parallel reimport counts each complete match once");
    require(after < before, "held-out synthetic prediction improves after prior completed matches");
    std::cout << "Synthetic held-out next-move log loss: " << before << " -> " << after
              << " (16 completed training matches, 6 held-out decisions)\n";
}

void round_and_observation_boundaries() {
    const s::OpponentKey key{"rounds", "v1", "player"};
    s::OpponentModel model(key);
    const std::vector<s::ObservedMove> rounds{{0, 3}, {0, 7, true}, {0, 3, true}, {0, 7, true}};
    for (int i = 0; i < 8; ++i) model.commit_match("rounds-" + std::to_string(i), rounds, true);
    require(std::abs(probability(model.predict(0, {3}, {3, 7}), 7) - 0.5) < 1e-12,
            "round starts and observation gaps do not create transitions");
    auto conflicting = rounds;
    conflicting[1].sequence_start = false;
    must_throw([&] { model.commit_match("rounds-0", conflicting, true); }, "segment placement is part of match identity");
    model.commit_match("normal", {{0, 3}, {0, 7, true}, {0, 3}}, true);
    require(probability(model.predict(0, {7}, {3, 7}), 3) > 0.5,
            "the first observed move of the new segment starts a new history");
    TempDirectory temp;
    const auto store = temp.path / "model";
    model.save(store);
    auto restored = s::OpponentModel::load(store, key);
    require(!restored.commit_match("rounds-0", rounds, true), "segment boundaries survive restart");
    must_throw([&] { restored.commit_match("rounds-0", conflicting, true); }, "persisted segment collision");
    require(probability(restored.predict(0, {3, 7}, {3, 7}), 3) ==
            probability(model.predict(0, {3, 7}, {3, 7}), 3), "restored segmented history");
    restored.save(store);
}

void consistent_planning_view() {
    s::OpponentModel model({"planning", "v1", "player"});
    model.commit_match("first", {{1, 4}}, true);
    std::future<bool> writer;
    std::promise<void> starting;
    auto started = starting.get_future();
    double before = 0.0;
    {
        auto view = model.read();
        before = probability(view.predict(1, {}, {4, 9}), 9);
        require(probability(view.marginal({4, 9}), 9) == 1.0 / 3, "marginal before concurrent commit");
        writer = std::async(std::launch::async, [&] {
            starting.set_value();
            return model.commit_match("second", {{1, 9}, {1, 9}, {1, 9}}, true);
        });
        started.wait();
        require(writer.wait_for(std::chrono::milliseconds(5)) == std::future_status::timeout,
                "writer cannot replace the search's evidence mid-tree");
        auto moved = std::move(view);
        require(moved.match_count() == 1 && probability(moved.predict(1, {}, {4, 9}), 9) == before &&
                probability(moved.marginal({4, 9}), 9) == 1.0 / 3,
                "all search nodes see the same evidence version");
    }
    require(writer.get() && model.match_count() == 2 && probability(model.predict(1, {}, {4, 9}), 9) > before &&
            probability(model.marginal({4, 9}), 9) == 2.0 / 3,
            "after the search releases its view, new matches affect the next tree");
    auto retained = [] {
        s::OpponentModel local({"planning", "v1", "local"});
        local.commit_match("only", {{1, 4}}, true);
        return local.read();
    }();
    require(retained.match_count() == 1, "view owns the state lifetime");
}

void persistence_and_concurrent_imports() {
    TempDirectory temp;
    const s::OpponentKey key{"g", "vocab-1", "player"};
    const std::string id = "../replay:1/seat-a";
    s::OpponentModel a(key), b(key);
    a.commit_match(id, {{std::numeric_limits<std::uint64_t>::max(), 0}, {0, 11}}, true);
    b.commit_match("b", {{0, 31}, {0, 31}}, true);
    const auto store = temp.path / "profile";
    std::exception_ptr error;
    std::thread writer([&] { try { a.save(store); } catch (...) { error = std::current_exception(); } });
    try { b.save(store); } catch (...) { writer.join(); throw; }
    writer.join();
    if (error) std::rethrow_exception(error);
    auto restored = s::OpponentModel::load(store, key);
    require(restored.match_count() == 2, "concurrent writers preserve both complete games");
    require(!restored.commit_match(id, {{std::numeric_limits<std::uint64_t>::max(), 0}, {0, 11}}, true),
            "duplicate replay after restart");
    a.commit_match("b", {{0, 31}, {0, 31}}, true);
    require(probability(restored.predict(0, {}, {11, 31}), 31) == probability(a.predict(0, {}, {11, 31}), 31),
            "restored prediction");
    restored.save(store);
    s::OpponentModel conflicting(key);
    conflicting.commit_match(id, {{0, 99}}, true);
    must_throw([&] { conflicting.save(store); }, "conflicting disk import");
    for (auto wrong : {s::OpponentKey{"g", "vocab-2", "player"}, s::OpponentKey{"g", "vocab-1", "other"},
                       s::OpponentKey{"other", "vocab-1", "player"}}) {
        must_throw([&] { s::OpponentModel::load(store, wrong); }, "store contract mismatch on load");
        must_throw([&] { s::OpponentModel(wrong).save(store); }, "store contract mismatch on save");
    }
    fs::path record;
    for (const auto& item : fs::directory_iterator(store))
        if (item.path().filename().string().rfind("match-", 0) == 0) record = item.path();
    require(!record.empty(), "record on disk");
    std::fstream edit(record, std::ios::binary | std::ios::in | std::ios::out);
    edit.seekg(-1, std::ios::end);
    const int original = edit.get();
    edit.seekp(-1, std::ios::end);
    edit.put(static_cast<char>(original ^ 1));
    edit.close();
    must_throw([&] { s::OpponentModel::load(store, key); }, "corruption must be detected");
    must_throw([&] { restored.save(store); }, "corrupted immutable record cannot be replaced");
    require(restored.match_count() == 2, "corrupt disk data cannot mutate a healthy in-memory model");
}

void immutable_snapshot_versions() {
    const s::OpponentKey identity{"fighting-game", "rules-A", "opponent-A"};
    const std::vector<s::MoveId> legal{4,9,4};
    const std::vector<s::MoveProbability> prior{{9,1.}};
    std::shared_ptr<const s::OpponentModel::Snapshot> retained;
    {
        s::OpponentModel model(identity);
        std::future<std::shared_ptr<const s::OpponentModel::Snapshot>> first_freeze;
        {
            auto live = model.read();
            first_freeze = std::async(std::launch::async, [&] { return model.freeze(); });
            require(first_freeze.wait_for(std::chrono::seconds(2)) == std::future_status::ready,
                    "constructing a snapshot must coexist with an existing live read view");
        }
        auto empty = first_freeze.get();
        require(empty==model.freeze() && empty->match_count()==0, "empty version should be cached");
        const std::vector<s::ObservedMove> moves{{7,4,true},{7,4}};
        require(model.commit_match("first",moves,true), "first match must commit");
        std::future<bool> writer;
        retained=model.freeze();
        require(retained!=empty && retained==model.freeze() && retained->match_count()==1,
                "immutable version must be cached after first commit");
        const double before=probability(model.predict(7,{4},legal,prior),9);
        require(probability(retained->predict(7,{4},legal,prior),9)==before &&
                probability(retained->marginal(legal),9)==probability(model.marginal(legal),9),
                "frozen conditional and marginal queries should match their live version exactly");
        require(!model.commit_match("first",moves,true) && !model.commit_match("aborted",moves,false),
                "duplicate or unfinished replay should not commit");
        must_throw([&]{model.commit_match("first",{{7,9}},true);}, "conflicting completed replay");
        require(model.freeze()==retained, "unchanged history should reuse the same object");
        writer=std::async(std::launch::async,[&]{return model.commit_match("next",{{7,9},{7,9},{7,9}},true);});
        const auto status=writer.wait_for(std::chrono::seconds(3));
        if (status!=std::future_status::ready) retained.reset();
        require(status==std::future_status::ready && writer.get(), "old snapshot must not block the writer");
        auto concurrent=std::async(std::launch::async,[&]{return model.freeze();});
        const auto updated=model.freeze();
        require(updated==concurrent.get() && updated!=retained && updated->match_count()==2,
                "concurrent freeze calls must publish one snapshot for the new version");
        require(probability(retained->predict(7,{4},legal,prior),9)==before &&
                probability(updated->predict(7,{4},legal,prior),9)>before &&
                probability(updated->marginal(legal),9)>probability(retained->marginal(legal),9),
                "a newer match must change only the newer snapshot");
        s::OpponentModel other({"fighting-game","rules-B","opponent-B"});
        require(other.freeze()!=retained && other.freeze()->match_count()==0, "separate opponent contracts must not share history");
    }
    auto worker=std::async(std::launch::async,[retained,legal,identity]{
        const auto &key=retained->key();
        return key.game==identity.game && key.ruleset==identity.ruleset && key.opponent_id==identity.opponent_id &&
               retained->match_count()==1 && probability(retained->marginal(legal),9)==0.25;
    });
    require(worker.get(), "frozen identity and evidence must survive destruction of the original model");
}
}

int main() {
    try {
        cold_start_and_complete_matches();
        contexts_and_ordered_history();
        add_one_marginal();
        heldout_prediction_and_parallel_delivery();
        round_and_observation_boundaries();
        consistent_planning_view();
        immutable_snapshot_versions();
        persistence_and_concurrent_imports();
        std::cout << "opponent model checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
