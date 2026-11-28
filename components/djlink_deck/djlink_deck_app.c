#include <limits.h>
#include "djlink_deck_app.h"

bool djlink_deck_app_request_valid(const djlink_deck_app_request_t *request)
{
    if (request == NULL || request->opcode < DJLINK_DECK_PLAY || request->opcode > DJLINK_DECK_MASTER) {
        return false;
    }
    if (request->opcode == DJLINK_DECK_TEMPO) {
        return request->target == 0 && request->argument >= DJLINK_DECK_MIN_BPM &&
            request->argument <= DJLINK_DECK_MAX_BPM;
    }
    if (request->opcode == DJLINK_DECK_MASTER) {
        return request->target == 0 && (request->argument == 1 || request->argument == 2);
    }
    return (request->target == 1 || request->target == 2) &&
        (request->opcode == DJLINK_DECK_QUANTIZE ? request->argument <= 1 : request->argument == 0);
}

bool djlink_deck_app_prepare(const djlink_deck_app_request_t *request, uint32_t request_sequence,
                             const djlink_deck_snapshot_t *active, djlink_deck_request_t *prepared)
{
    if (!djlink_deck_app_request_valid(request) || request_sequence == 0 || active == NULL ||
        active->revision == 0 || prepared == NULL) { return false; }
    *prepared = (djlink_deck_request_t){.request_seq = request_sequence,
        .expected_revision = active->revision, .opcode = request->opcode,
        .target = request->target, .argument = request->argument};
    return true;
}

bool djlink_deck_app_view_valid(const djlink_deck_app_view_t *view)
{
    if (view == NULL || view->publish_sequence == 0 || view->published_local_us > INT64_MAX) { return false; }
    if (!view->connected) {
        return view->session == 0 && !view->synchronized && !view->has_staged;
    }
    if (view->session == 0 || view->generation == 0 || view->active.revision == 0) { return false; }
    if (!view->has_staged) { return true; }
    return view->staged.revision > view->active.revision && view->staged_local_effective_us != 0;
}
