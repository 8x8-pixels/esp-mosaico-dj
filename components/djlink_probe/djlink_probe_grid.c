#include <limits.h>
#include "djlink_probe_grid.h"

static bool same_plan(const djlink_probe_grid_plan_t *left, const djlink_probe_grid_plan_t *right)
{
    return left->session == right->session && left->generation == right->generation &&
        left->revision == right->revision && left->epoch == right->epoch && left->bpm_milli == right->bpm_milli &&
        left->beat_index == right->beat_index && left->target_us == right->target_us &&
        left->effective_us == right->effective_us && left->rebase == right->rebase;
}

bool djlink_probe_grid_plan_valid(const djlink_probe_grid_plan_t *plan)
{
    uint64_t minimum, maximum;
    if (plan == NULL || !plan->session || !plan->generation || !plan->revision || !plan->epoch ||
        plan->beat_index == UINT64_MAX || plan->until_us > INT64_MAX ||
        plan->target_us >= plan->until_us || plan->effective_us > plan->target_us ||
        !djlink_deck_period(plan->bpm_milli, 500000, 0, &minimum) ||
        !djlink_deck_period(plan->bpm_milli, -500000, 0, &maximum) ||
        plan->period_q16 < minimum || plan->period_q16 > maximum) { return false; }
    return true;
}

bool djlink_probe_grid_prepare(djlink_probe_grid_slot_t *slot, const djlink_probe_grid_plan_t *plan,
                               uint64_t now_us, uint64_t armed_us)
{
    return djlink_probe_grid_plan_valid(plan) && djlink_probe_grid_reserve_validated(slot, plan, now_us, armed_us);
}

bool djlink_probe_grid_reserve_validated(djlink_probe_grid_slot_t *slot, const djlink_probe_grid_plan_t *plan,
                                         uint64_t now_us, uint64_t armed_us)
{
    if (slot == NULL || plan == NULL || now_us > INT64_MAX) { return false; }
    if (slot->valid && now_us >= slot->plan.until_us) { slot->valid = false; }
    if (slot->valid || slot->armed) {
        if (!slot->valid || !same_plan(plan, &slot->plan)) { return false; }
        if (plan->until_us < slot->plan.until_us) { slot->plan.until_us = plan->until_us; }
        return true;
    }
    if (plan->effective_us <= now_us || plan->effective_us - now_us < DJLINK_DECK_STAGE_US ||
        armed_us >= plan->effective_us) { return false; }
    *slot = (djlink_probe_grid_slot_t){.valid = true, .plan = *plan};
    return true;
}

void djlink_probe_grid_invalidate(djlink_probe_grid_slot_t *slot, uint32_t session, uint32_t generation)
{
    if (slot != NULL && slot->plan.session == session && slot->plan.generation == generation) { slot->valid = false; }
}

djlink_probe_grid_result_t djlink_probe_grid_arm(djlink_probe_grid_slot_t *slot, uint32_t session,
                                                uint32_t generation, uint64_t next_index, uint64_t next_us,
                                                uint64_t now_us, uint64_t last_rise_us)
{
    if (slot == NULL || !slot->valid || slot->armed) { return DJLINK_GRID_WAIT; }
    const djlink_probe_grid_plan_t *plan = &slot->plan;
    if (session != plan->session || generation != plan->generation || now_us >= plan->until_us) {
        slot->valid = false; return DJLINK_GRID_REJECTED;
    }
    if (plan->rebase ? next_us < plan->effective_us : next_index < plan->beat_index) { return DJLINK_GRID_WAIT; }
    if ((!plan->rebase && next_index != plan->beat_index) ||
        !djlink_deck_rise_safe(now_us, last_rise_us, plan->target_us, plan->until_us) ||
        plan->target_us - now_us > 2000000) {
        slot->valid = false; return DJLINK_GRID_REJECTED;
    }
    slot->armed = true; slot->previous_rise_us = last_rise_us;
    return DJLINK_GRID_ARMED;
}

bool djlink_probe_grid_commit(djlink_probe_grid_slot_t *slot, uint32_t session, uint32_t generation,
                              uint64_t scheduled_us, uint64_t actual_us, djlink_probe_grid_plan_t *applied)
{
    if (slot == NULL || !slot->armed || applied == NULL) { return false; }
    bool valid = slot->valid && session == slot->plan.session && generation == slot->plan.generation &&
        scheduled_us == slot->plan.target_us && actual_us >= scheduled_us && actual_us < slot->plan.until_us &&
        actual_us - scheduled_us <= DJLINK_DECK_APPLY_LATE_US && actual_us >= slot->previous_rise_us &&
        actual_us - slot->previous_rise_us >= 250100;
    slot->valid = slot->armed = false;
    if (valid) { *applied = slot->plan; }
    return valid;
}
