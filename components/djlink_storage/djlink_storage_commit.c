#include "djlink_storage_commit.h"

int djlink_storage_commit(djlink_storage_commit_phase_t *phase,
    djlink_storage_commit_step_t step, void *context)
{
    if (!phase || !step || *phase < DJLINK_STORAGE_UNMAP || *phase > DJLINK_STORAGE_DONE) return -1;
    while (*phase != DJLINK_STORAGE_DONE) {
        int result = step(context, *phase);
        if (result) return result;
        *phase = (djlink_storage_commit_phase_t)(*phase + 1);
    }
    return 0;
}
