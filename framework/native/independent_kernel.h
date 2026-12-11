#ifndef FIGHTLAB_INDEPENDENT_KERNEL_H
#define FIGHTLAB_INDEPENDENT_KERNEL_H

#include <stdint.h>

/* ABI for headless in-process match providers. No C++ ownership crosses it. */
#define FIGHTLAB_KERNEL_ABI_V1 1u
#define FIGHTLAB_KERNEL_OBSERVATIONS 26u
#define FIGHTLAB_KERNEL_CONCURRENT_MATCHES 1u

typedef struct FightLabKernelFrameV1 {
    uint64_t tick;
    uint32_t round;
    uint32_t terminal;
    float observations[2][FIGHTLAB_KERNEL_OBSERVATIONS];
    uint16_t applied[2];
    uint16_t score[2];
} FightLabKernelFrameV1;

typedef struct FightLabKernelV1 {
    uint32_t abi_version;
    uint32_t flags;
    char ruleset[64];
    void *(*create)(uint32_t p1, uint32_t p2, uint32_t seed, FightLabKernelFrameV1 *initial);
    int (*step)(void *match, uint16_t p1, uint16_t p2, FightLabKernelFrameV1 *next);
    void (*destroy)(void *match);
} FightLabKernelV1;

/* The provider exports fightlab_kernel_query with C linkage.
 * Return 1 on success. The host zeros the output and passes its byte size. */
typedef int (*FightLabKernelQuery)(uint32_t version, uint32_t size, FightLabKernelV1 *out);

/* Optional fightlab_kernel_stats_v1 export. Totals span the entire match. */
typedef struct FightLabKernelStatsV1 {
    uint32_t knockouts, time_decisions, tied_time_decisions, melee_hits, blocks, grazes;
    uint32_t shots_emitted, projectile_hits, cards_used;
} FightLabKernelStatsV1;

/* Optional additional totals. V1 remains independently queryable. */
typedef struct FightLabKernelStatsV2 {
    uint32_t weather_activations, forecast_changes, weather_orbs, spell_cards_used;
    uint32_t skill_cards_used, skill_ranks_gained, ranked_skill_hits, grab_starts, grab_releases;
    uint32_t tracking_shots, tracking_shot_hits, parked_releases, parked_release_hits;
    uint32_t trap_triggers, trap_hits, object_pool_overflow;
} FightLabKernelStatsV2;

/* Sparse evidence in the host receipt is projected from these per-match totals.
 * Spell index is card ID minus 200; weather indexes refer to effective weather. */
typedef struct FightLabKernelCoverageV1 {
    uint32_t spells[20][20], weather[20], grabs[20], skill_upgrades[20];
} FightLabKernelCoverageV1;

#endif
