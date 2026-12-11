#pragma once

#include "battle_reward_stock.hpp"
#include "BattleManager.hpp"
#include "PointerHook.hpp"
#include <MinHook.h>
#include <intrin.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace fightlab::battle_reward::capture {

// x86 1.10a only. Native callbacks gather evidence synchronously on the
// battle thread. No callback modifies game state or takes a post-hit action
// as evidence of what the defender could do before that hit.
class SokuCapture {
public:
    enum Play : unsigned { switch_card, cast_spell, upgrade_card, system_card, special_move, play_count };
    using Plays = std::array<std::uint32_t, play_count>;

private:
    using Address = std::uintptr_t;
    using Player = SokuLib::CharacterManager;
    using Pair = std::uint32_t(__thiscall *)(void *, Address, Address);
    using Direct = std::uint32_t(__thiscall *)(void *, Address, Address, unsigned, unsigned, unsigned, unsigned);
    using SetAction = std::uint32_t(__thiscall *)(void *, short);
    using SetSequence = std::uint32_t(__thiscall *)(void *, short, short);
    using Consume = void(__thiscall *)(void *, int, int, int);
    using Upgrade = void(__thiscall *)(void *);
    using UseSystemCard = bool(__thiscall *)(void *, int);
    using Spawn = void *(__thiscall *)(void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);
    struct Move {
        std::uint64_t serial{};
        int action = -1;
        unsigned frame{}, nesting{};
        bool started{}, frame_known{}, attacked{}, invulnerable{}, charge_active{}, charge_connected{};
    };
    struct ObjectOrigin {
        Address object{};
        unsigned handle{};
        int side = -1, card = -1;
        std::uint64_t move{};
        Truth startup{};
        Address pool{};
    };
    struct Pending {
        Contact contact;
        Address object{}, target{}, ally{};
        int before = -1, counter_before = -1, forced{};
        unsigned flags{}, correction{};
        bool collider{}, nested{}, isolated{};
    };

    inline static thread_local SokuCapture *collecting_{};
    inline static std::array<void *, 5> damage_original_{};
    inline static Consume consume_original_{};
    inline static Upgrade upgrade_original_{};
    inline static UseSystemCard system_card_original_{};
    inline static std::array<void *, 3> spawn_original_{};
    inline static constexpr auto character_count = std::size(stock::player_tables);
    inline static std::array<std::unique_ptr<native_hooks::PointerHook>, character_count> action_hooks_, sequence_hooks_;

    Tracker totals_;
    std::array<Player *, 2> players_{};
    std::array<Move, 2> moves_{};
    std::array<bool, 2> system_card_call_{};
    std::array<Plays, 2> plays_{};
    std::array<int, 2> selected_before_{}, hand_size_before_{};
    std::array<int, 2> hp_{};
    std::array<Pending, 32> pending_{};
    std::array<ObjectOrigin, 512> objects_{};
    std::array<std::array<std::uint64_t, 20>, 2> cast_moves_{};
    std::size_t object_slot_{};
    std::uint64_t next_move_{};
    unsigned depth_{};

    template<typename T> static T read(Address address, T missing = {}) noexcept {
        if (address < 0x10000) return missing;
        __try { return *reinterpret_cast<const T *>(address); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return missing; }
    }

    static bool checked_site(const stock::Site &site) {
        std::array<unsigned char, 16> bytes{};
        SIZE_T size{};
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(site.address), bytes.data(),
            bytes.size(), &size) && size == bytes.size() && bytes == site.bytes;
    }

    static bool original_call(Address returned_to, Address target) {
        return read<unsigned char>(returned_to - 5) == 0xe8 &&
            returned_to + read<std::int32_t>(returned_to - 4) == target;
    }

    static int guard_kind(unsigned path, Address returned_to) {
        for (unsigned i = 0; i < std::size(stock::guard_returns); ++i) {
            if (stock::guard_returns[i] != returned_to) continue;
            const unsigned expected = i == 1 || i == 3 ? 4 : 3;
            if (path == expected && original_call(returned_to, stock::damage_sites[path].address)) return i + 1;
        }
        return -1;
    }

    int seat(Address address) const {
        if (address == reinterpret_cast<Address>(players_[0])) return 0;
        if (address == reinterpret_cast<Address>(players_[1])) return 1;
        return -1;
    }

    static int spell_card(int action) { return action >= 600 && action <= 619 ? action - 400 : -1; }

    static int held_card(Address player, unsigned index) {
        const auto table = read<Address>(player + 0x5ec);
        const auto capacity = read<unsigned>(player + 0x5f0);
        const auto first = read<unsigned>(player + 0x5f4);
        const auto size = read<unsigned>(player + 0x5f8);
        if (!capacity || capacity > 256 || first >= capacity || size > 5 || index >= size) return -1;
        const auto card = read<Address>(table + ((first + index) % capacity) * 4);
        return read<short>(card, -1);
    }

    static int used_card(Address player, unsigned index) {
        const auto table = read<Address>(player + 0x600);
        const auto blocks = read<unsigned>(player + 0x604);
        const auto first = read<unsigned>(player + 0x608);
        if (!blocks || blocks > 256 || first >= blocks * 8 || index >= 20) return -1;
        const auto position = (first + index) % (blocks * 8);
        const auto block = read<Address>(table + (position / 8) * 4);
        return read<short>(block + (position % 8) * 2, -1);
    }

    void sample_move(int side, bool initialized = false) {
        auto &move = moves_[side];
        const auto &player = *players_[side];
        const auto &body = player.objectBase;
        if (initialized || move.action != body.action || body.frameCount < move.frame) {
            const auto nesting = move.nesting;
            move = {};
            move.nesting = nesting;
            move.serial = ++next_move_;
            move.action = body.action;
            move.started = initialized || !body.frameCount;
        }
        move.frame = body.frameCount;
        const auto info = reinterpret_cast<Address>(body.frameData);
        const auto flags = read<unsigned>(info + 0x4c, UINT32_MAX);
        move.frame_known = flags != UINT32_MAX;
        if (!move.attacked && move.frame_known) move.invulnerable |= (flags & 0x6000) != 0;
        // This runtime initialization was verified in the Replay Lab. A
        // lingering generic invulnerability timer can belong to another move.
        if (initialized && player.characterIndex == 4 && (move.action == 550 || move.action == 551)) {
            const auto level = read<signed char>(reinterpret_cast<Address>(&player) + 0x6b0, -1);
            move.invulnerable |= level >= 2;
        }
        const auto player_address = reinterpret_cast<Address>(&player);
        if (body.hitBoxCount && body.hitBoxCount <= 5 && read<Address>(player_address + 0x1c0) == info &&
            read<unsigned short>(player_address + 0x1c8) == body.action) {
            move.attacked = true;
            if (stock::charge_candidate(move.action)) {
                const auto attack = read<unsigned>(info + 0x50, UINT32_MAX);
                if (stock::charged(player.characterIndex, move.action, attack) == Truth::yes)
                    move.charge_active = true;
                else if (player.chargedAttack && attack == UINT32_MAX)
                    totals_.missing(side, punished_charge);
            }
        }
    }

    void sample_timers(int side) {
        const auto &player = *players_[side];
        for (const auto &timer : stock::spell_timers) {
            if (timer.character == player.characterIndex)
                totals_.spell_effect(side, timer.card, read<unsigned short>(reinterpret_cast<Address>(&player) + timer.offset) > 0);
        }
    }

    static Truth live_object(const ObjectOrigin &origin) {
        // Same live-generation vectors as the Replay Lab ObjectPoolIdentity
        // reader. A pooled address or an object lifetime field is insufficient.
        const auto pool = origin.pool;
        if (!pool) return Truth::unknown;
        const unsigned index = origin.handle & 0xffff;
        const auto pointers = read<Address>(pool + 0x10);
        const auto pointers_end = read<Address>(pool + 0x14);
        const auto generations = read<Address>(pool + 0x20);
        const auto generations_end = read<Address>(pool + 0x24);
        if (!pointers || !generations || pointers_end < pointers || generations_end < generations ||
            pointers_end - pointers != generations_end - generations || index >= (pointers_end - pointers) / 4)
            return Truth::unknown;
        const auto generation = read<unsigned>(generations + index * 4, UINT32_MAX);
        if (generation == UINT32_MAX) return Truth::unknown;
        if (generation != origin.handle >> 16) return Truth::no;
        return read<Address>(pointers + index * 4) == origin.object ? Truth::yes : Truth::unknown;
    }

    void finish_departed_spells(int side) {
        if (players_[side]->characterIndex != 5) return;
        for (const int card : stock::youmu_tracked_spells) {
            auto &cast = cast_moves_[side][card - 200];
            if (!cast || (spell_card(moves_[side].action) == card && moves_[side].serial == cast)) continue;
            bool live = false;
            for (std::size_t i = 0; i < std::min(object_slot_, objects_.size()); ++i) {
                const auto &origin = objects_[i];
                if (origin.side != side || origin.card != card || origin.move != cast) continue;
                const auto state = live_object(origin);
                live |= state == Truth::yes;
                if (state == Truth::unknown) totals_.spell_incomplete(side, card);
            }
            if (!live) {
                totals_.spell_effect(side, card, false);
                cast = 0;
            }
        }
    }

    const ObjectOrigin *origin_of(Address object) const {
        const auto handle = read<unsigned>(object + 0x350);
        if (!(handle >> 16)) return nullptr;
        for (const auto &origin : objects_)
            if (origin.object == object && origin.handle == handle) return &origin;
        return nullptr;
    }

    int source_spell(int side, Address object, int action, unsigned flags) const {
        if (!(flags & 0x1000)) return -1;
        if (object == reinterpret_cast<Address>(players_[side])) {
            const auto card = spell_card(action);
            if (card >= 200 && cast_moves_[side][card - 200] == moves_[side].serial) return card;
            return -1;
        }
        const auto *origin = origin_of(object);
        if (origin && origin->side == side && origin->move == cast_moves_[side][origin->card - 200]) return origin->card;
        return -1;
    }

    Pending *enter(unsigned path, Address object, Address target, Address returned_to) {
        const int defender = seat(target);
        if (defender < 0) return nullptr;
        if (depth_ == pending_.size()) {
            totals_.missing_contact(defender);
            return nullptr;
        }
        for (unsigned i = 0; i < depth_; ++i) {
            pending_[i].isolated = false;
            if (pending_[i].target == target) pending_[i].nested = true;
        }
        auto &hit = pending_[depth_++];
        hit = {};
        hit.isolated = depth_ == 1;
        hit.object = object;
        hit.target = target;
        hit.before = read<short>(target + 0x184, -1);
        hit.ally = read<Address>(object + 0x16c);
        const auto owner = read<Address>(object + 0x168);
        const auto collider = read<Address>(object + 0x1c0);
        hit.flags = read<unsigned>(collider + 0x50, UINT32_MAX);
        hit.collider = hit.flags != UINT32_MAX;
        hit.correction = read<unsigned char>(collider + 0x49, 0xff);
        auto &c = hit.contact;
        c.attacker = owner == hit.ally ? seat(owner) : -1;
        c.target = defender;
        c.path = path >= 3 ? Path::guard : static_cast<Path>(path);
        c.target_action = players_[defender]->objectBase.action;
        c.target_weather = read<int>(target + 0x52c, -1);
        c.hit_weather = read<int>(0x8971c0, -1);
        c.guard_kind = path >= 3 ? guard_kind(path, returned_to) : -1;
        if (c.target_weather > 21) c.target_weather = -1;
        if (c.hit_weather > 21) c.hit_weather = -1;
        if (hit.collider) c.projectile = hit.flags & 0x400000 ? Truth::yes : Truth::no;
        sample_move(defender);
        const auto &defense = moves_[defender];
        const auto pose = reinterpret_cast<Address>(players_[defender]->objectBase.frameData);
        const auto pose_flags = read<unsigned>(pose + 0x4c, UINT32_MAX);
        if (pose_flags != UINT32_MAX && hit.collider) {
            const auto guard_timer = read<short>(target + 0x4aa, -1);
            if (guard_timer >= 0)
                c.guard_opportunity = !hit_reaction(c.target_action) && !(hit.flags & 0x10) &&
                    !guard_timer && (pose_flags & 0x10) ? Truth::yes : Truth::no;
        }
        if (stock::charge_candidate(defense.action) && !defense.charge_connected) {
            if (defense.charge_active && !players_[defender]->objectBase.hitBoxCount)
                c.failed_charge = defense.serial;
            else if (players_[defender]->chargedAttack && !defense.charge_active)
                totals_.missing(defender, punished_charge);
        }
        if (c.attacker >= 0 && c.attacker != defender) {
            sample_move(c.attacker);
            const auto action = read<unsigned short>(object + 0x13c);
            const auto collision_action = read<unsigned short>(object + 0x1c8);
            const bool body = seat(object) == c.attacker;
            c.move = body ? moves_[c.attacker].serial : 0;
            if (!body || c.projectile == Truth::yes ||
                (!stock::charge_candidate(action) && !stock::charge_candidate(collision_action))) c.charged_body = Truth::no;
            else if (hit.collider && action == collision_action && collider == read<Address>(object + 0x158))
                c.charged_body = stock::charged(players_[c.attacker]->characterIndex, action, hit.flags);
            c.spell_action = hit.collider ? source_spell(c.attacker, object, collision_action, hit.flags) : -1;
            if (body && hit.collider && action == collision_action && collider == read<Address>(object + 0x158)) {
                const auto &source = moves_[c.attacker];
                if (source.started && source.invulnerable) c.invulnerable_startup = Truth::yes;
            } else if (!body) {
                const auto *origin = origin_of(object);
                if (origin && origin->side == c.attacker) c.invulnerable_startup = origin->startup;
            }
            sample_timers(c.attacker);
        }
        if (c.path == Path::hit && seat(hit.ally) >= 0) {
            const auto correction = read<unsigned char>(hit.ally + 0x4ad, 0xff);
            hit.counter_before = correction == 0xff ? -1 : !!(correction & 0x20);
            hit.forced = read<short>(object + 0x1a2, -1);
        }
        return &hit;
    }

    void leave(Pending *hit) {
        if (!hit) return;
        --depth_;
        auto &c = hit->contact;
        if (hit->nested) {
            totals_.missing_contact(c.target);
            return;
        }
        const int after = read<short>(hit->target + 0x184, -1);
        if (hit->before < 0 || after < 0) {
            totals_.missing_contact(c.target);
            return;
        }
        const int damage = hit->before - after;
        if (damage < 0) {
            totals_.hp_write(c.target, damage);
            return;
        }
        if (!damage && c.path != Path::guard) return;
        c.damage = damage;
        if (c.attacker >= 0 && c.attacker != c.target && c.path == Path::hit) {
            c.combo_limit = players_[c.attacker]->combo.limit;
            c.combo_hits = players_[c.attacker]->combo.nbHits;
            // Actual Counter Hit branch, reproduced from the validated journal.
            if (hit->isolated) {
                if (hit->collider && !(hit->flags & 0x400) && hit->forced == 0) c.counter = Truth::no;
                else if (hit->forced > 0 && read<short>(hit->object + 0x1a2, -1) == hit->forced - 1)
                    c.counter = Truth::yes;
                else if (!hit->counter_before) {
                    const auto after_bits = read<unsigned char>(hit->ally + 0x4ad, 0xff);
                    if (!(after_bits & 0x20)) c.counter = Truth::no;
                    else if (after_bits != 0xff && hit->collider && !(hit->correction & 0x20)) c.counter = Truth::yes;
                }
            }
        }
        if (c.attacker >= 0 && c.charged_body == Truth::yes && moves_[c.attacker].serial == c.move) {
            auto &move = moves_[c.attacker];
            move.charge_active = true;
            move.charge_connected |= c.path == Path::hit || c.guard_kind == 2 || c.guard_kind == 4 || c.guard_kind < 0;
        }
        totals_.contact(c);
    }

    template<unsigned I> static std::uint32_t __fastcall pair(void *self, void *, Address object, Address target) {
        const auto original = reinterpret_cast<Pair>(damage_original_[I]);
        auto *capture = collecting_;
        if (!capture) return original(self, object, target);
        auto *hit = capture->enter(I, object, target, reinterpret_cast<Address>(_ReturnAddress()));
        const auto result = original(self, object, target);
        capture->leave(hit);
        return result;
    }

    static std::uint32_t __fastcall direct(void *self, void *, Address object, Address target,
        unsigned a, unsigned b, unsigned c, unsigned d) {
        const auto original = reinterpret_cast<Direct>(damage_original_[1]);
        auto *capture = collecting_;
        if (!capture) return original(self, object, target, a, b, c, d);
        auto *hit = capture->enter(1, object, target, 0);
        const auto result = original(self, object, target, a, b, c, d);
        capture->leave(hit);
        return result;
    }

    static void __fastcall consumed(void *self, void *, int index, int cost, int name_timer) {
        auto *capture = collecting_;
        const auto address = reinterpret_cast<Address>(self);
        const int side = capture ? capture->seat(address) : -1;
        if (side < 0) return consume_original_(self, index, cost, name_timer);
        const auto returned_to = reinterpret_cast<Address>(_ReturnAddress());
        const auto count = read<unsigned>(address + 0x60c);
        const int card = held_card(address, static_cast<unsigned char>(index));
        const auto slots = capture->players_[side]->cardCount;
        consume_original_(self, index, cost, name_timer);
        if (slots <= capture->players_[side]->cardCount) return;
        if (capture->system_card_call_[side]) return;
        if (card < 0 || read<unsigned>(address + 0x60c) != count + 1 || used_card(address, count) != card) {
            capture->totals_.missing(side, useful_card);
            capture->totals_.missing(side, spell_damage);
            capture->totals_.missing(side, empty_spell);
            return;
        }
        if (card <= 21) {
            if (std::find(std::begin(stock::system_card_returns), std::end(stock::system_card_returns), returned_to) !=
                std::end(stock::system_card_returns) && original_call(returned_to, stock::consume_card.address)) {
                capture->totals_.useful(side);
                ++capture->plays_[side][system_card];
            } else capture->totals_.missing(side, useful_card);
        } else if (card >= 200 && card <= 219) {
            capture->sample_move(side);
            const auto &move = capture->moves_[side];
            if (spell_card(move.action) != card) {
                capture->totals_.missing(side, spell_damage);
                capture->totals_.missing(side, empty_spell);
                return;
            }
            const auto character = capture->players_[side]->characterIndex;
            const bool timed = std::any_of(std::begin(stock::spell_timers), std::end(stock::spell_timers),
                [=](const auto &timer) { return timer.character == character && timer.card == card; });
            capture->cast_moves_[side][card - 200] = move.serial;
            ++capture->plays_[side][cast_spell];
            capture->totals_.spell_start(side, card, timed, stock::tracked_spell(character, card));
            capture->sample_timers(side);
        }
    }

    static bool __fastcall used_system_card(void *self, void *, int move_lock) {
        auto *capture = collecting_;
        const auto address = reinterpret_cast<Address>(self);
        const int side = capture ? capture->seat(address) : -1;
        if (side < 0 || capture->system_card_call_[side]) return system_card_original_(self, move_lock);
        const auto card = capture->players_[side]->cardCount ? held_card(address, 0) : -1;
        const auto hp = capture->players_[side]->objectBase.hp;
        capture->system_card_call_[side] = true;
        const bool activated = system_card_original_(self, move_lock);
        capture->system_card_call_[side] = false;
        if (activated && card >= 0 && card <= 20) {
            capture->totals_.useful(side);
            ++capture->plays_[side][system_card];
        }
        else if (activated && card < 0) capture->totals_.missing(side, useful_card);
        const auto after = capture->players_[side]->objectBase.hp;
        if (activated && card == 15 && after > hp) capture->totals_.hp_write(side, hp - after);
        return activated;
    }

    static void __fastcall upgraded(void *self, void *) {
        auto *capture = collecting_;
        const auto address = reinterpret_cast<Address>(self);
        const int side = capture ? capture->seat(address) : -1;
        if (side < 0) return upgrade_original_(self);
        const int card = held_card(address, 0);
        const auto count = read<unsigned>(address + 0x60c);
        const bool skill = card >= 100 && card <= 115;
        const auto level_address = address + 0x6c4 + (skill ? card - 100 : 0);
        const auto old_level = read<unsigned char>(level_address, 0xfe);
        upgrade_original_(self);
        const auto new_level = read<unsigned char>(level_address, 0xfe);
        if (skill && old_level != new_level && new_level >= 1 && new_level <= 4 &&
            read<unsigned>(address + 0x60c) == count + 1 && used_card(address, count) == card) {
            capture->totals_.useful(side);
            ++capture->plays_[side][upgrade_card];
        } else if (!skill || (old_level > 4 && old_level != 0xff) || new_level > 4 || old_level != new_level)
            capture->totals_.missing(side, useful_card);
    }

    template<unsigned I> static void *__fastcall spawned(void *self, void *, unsigned action, unsigned x,
        unsigned y, unsigned direction, unsigned layer, unsigned extra, unsigned size) {
        const auto original = reinterpret_cast<Spawn>(spawn_original_[I]);
        auto *capture = collecting_;
        ObjectOrigin attribution;
        if (capture) {
            const auto source = reinterpret_cast<Address>(self);
            if constexpr (I == 0) {
                const int side = capture->seat(source);
                if (side >= 0) {
                    capture->sample_move(side);
                    const auto &move = capture->moves_[side];
                    attribution = {0, 0, side, spell_card(move.action), move.serial,
                        move.started && move.invulnerable ? Truth::yes : Truth::unknown};
                }
            } else if (const auto *origin = capture->origin_of(source)) attribution = *origin;
        }
        // These helpers forward raw slots, including coordinate bits and padding.
        auto *result = original(self, action, x, y, direction, layer, extra, size);
        if (capture && result && attribution.card >= 200) {
            attribution.object = reinterpret_cast<Address>(result);
            attribution.handle = read<unsigned>(attribution.object + 0x350);
            const auto pool_player = read<Address>(attribution.object + 0x398);
            if (capture->seat(pool_player) == attribution.side) attribution.pool = read<Address>(pool_player + 0x6f8);
            if (attribution.handle >> 16) {
                auto &old = capture->objects_[capture->object_slot_++ % capture->objects_.size()];
                if (old.card >= 200 && old.move == capture->cast_moves_[old.side][old.card - 200] &&
                    live_object(old) != Truth::no) capture->totals_.spell_incomplete(old.side, old.card);
                old = attribution;
            } else if (attribution.move == capture->cast_moves_[attribution.side][attribution.card - 200]) {
                capture->totals_.spell_incomplete(attribution.side, attribution.card);
            }
        }
        return result;
    }

    template<typename Function> static std::uint32_t action_call(Function invoke, void *self, short requested,
                                                                  bool set_action) {
        auto *capture = collecting_;
        const int side = capture ? capture->seat(reinterpret_cast<Address>(self)) : -1;
        if (side < 0) return invoke();
        auto &move = capture->moves_[side];
        const bool outer = move.nesting++ == 0;
        const auto prior_move = move.serial;
        const auto &body = capture->players_[side]->objectBase;
        const auto prior_action = body.action;
        const auto prior_frame = body.frameCount;
        const auto result = invoke();
        --move.nesting;
        if (outer) {
            capture->sample_move(side, move.serial == prior_move && body.action == requested && body.frameCount == 0);
            // Each stock skill group reserves three variants and four ground/air B/C actions.
            const int skill = int(body.action) - 500;
            if (body.action == requested && skill >= 0 && skill < 94 && skill % 20 < 14 && skill % 5 < 4 &&
                (body.action != prior_action || (set_action && prior_frame && !body.frameCount)))
                ++capture->plays_[side][special_move];
        }
        return result;
    }

    template<std::size_t I> static std::uint32_t __fastcall action(void *self, void *, short value) {
        return action_call([&] { return action_hooks_[I]->original<SetAction>()(self, value); }, self, value, true);
    }

    template<std::size_t I> static std::uint32_t __fastcall sequence(void *self, void *, short value, short stage) {
        return action_call([&] { return sequence_hooks_[I]->original<SetSequence>()(self, value, stage); }, self, value, false);
    }

    template<std::size_t... I> static bool install_actions(std::index_sequence<I...>) {
        ((action_hooks_[I] = std::make_unique<native_hooks::PointerHook>(stock::player_tables[I] + 8,
            reinterpret_cast<void *>(action<I>)),
          sequence_hooks_[I] = std::make_unique<native_hooks::PointerHook>(stock::player_tables[I] + 4,
            reinterpret_cast<void *>(sequence<I>))), ...);
        for (std::size_t i = 0; i < character_count; ++i) {
            if (action_hooks_[i]->install() && sequence_hooks_[i]->install()) continue;
            for (std::size_t j = i + 1; j-- > 0;) {
                sequence_hooks_[j]->rollback();
                action_hooks_[j]->rollback();
            }
            return false;
        }
        return true;
    }

public:
    bool install() {
        const std::array<void *, 5> detours{reinterpret_cast<void *>(pair<0>), reinterpret_cast<void *>(direct),
            reinterpret_cast<void *>(pair<2>), reinterpret_cast<void *>(pair<3>), reinterpret_cast<void *>(pair<4>)};
        const auto prepare = [](const stock::Site &site, void *callback, void **original) {
            auto *target = reinterpret_cast<void *>(site.address);
            return checked_site(site) && MH_CreateHook(target, callback, original) == MH_OK && MH_QueueEnableHook(target) == MH_OK;
        };
        for (unsigned i = 0; i < detours.size(); ++i)
            if (!prepare(stock::damage_sites[i], detours[i], &damage_original_[i])) return false;
        const std::array<void *, 3> object_detours{reinterpret_cast<void *>(spawned<0>),
            reinterpret_cast<void *>(spawned<1>), reinterpret_cast<void *>(spawned<2>)};
        for (unsigned i = 0; i < object_detours.size(); ++i)
            if (!prepare(stock::create_objects[i], object_detours[i], &spawn_original_[i])) return false;
        return prepare(stock::consume_card, reinterpret_cast<void *>(consumed), reinterpret_cast<void **>(&consume_original_)) &&
            prepare(stock::upgrade_skill, reinterpret_cast<void *>(upgraded), reinterpret_cast<void **>(&upgrade_original_)) &&
            prepare(stock::use_system_card, reinterpret_cast<void *>(used_system_card), reinterpret_cast<void **>(&system_card_original_)) &&
            install_actions(std::make_index_sequence<character_count>{}) && MH_ApplyQueued() == MH_OK;
    }

    void reset() { *this = {}; }
    void begin_round() { totals_.begin_round(); }

    void begin_update(SokuLib::BattleManager &battle) {
        players_ = {&battle.leftCharacterManager, &battle.rightCharacterManager};
        for (int side = 0; side < 2; ++side) {
            hp_[side] = players_[side]->objectBase.hp;
            selected_before_[side] = players_[side]->hand.selectedCard;
            hand_size_before_[side] = players_[side]->cardCount;
            sample_move(side);
            sample_timers(side);
        }
        collecting_ = this;
    }

    void finish_update() {
        collecting_ = nullptr;
        totals_.active_update();
        totals_.finish_update({hp_[0] - players_[0]->objectBase.hp, hp_[1] - players_[1]->objectBase.hp},
            {players_[0]->objectBase.action, players_[1]->objectBase.action});
        for (int side = 0; side < 2; ++side) {
            const auto &player = *players_[side];
            const auto *keys = player.keyManager ? player.keyManager->keymapManager : nullptr;
            const auto &hand = player.hand;
            if (keys && (keys->outKeys.raw & (1u << 8)) && player.cardCount >= 2 &&
                player.cardCount == hand_size_before_[side] && hand.size == player.cardCount &&
                selected_before_[side] >= 0 && selected_before_[side] < hand.handCardMax &&
                hand.selectedCard >= 0 && hand.selectedCard < hand.handCardMax &&
                hand.selectedCard != selected_before_[side])
                ++plays_[side][switch_card];
            sample_move(side);
            sample_timers(side);
            finish_departed_spells(side);
        }
    }

    void finish_round() {
        totals_.finish_round();
        moves_ = {};
        cast_moves_ = {};
        objects_ = {};
        object_slot_ = 0;
    }

    Snapshot snapshot(std::uint64_t update) const { return totals_.snapshot(update); }
    const Plays &plays(unsigned side) const { return plays_[side]; }
};

} // namespace fightlab::battle_reward::capture
