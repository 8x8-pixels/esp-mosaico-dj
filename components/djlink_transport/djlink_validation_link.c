#include "djlink_validation_link.h"
#include <string.h>

static bool alive(const djlink_validation_link_t *l, uint64_t now)
{
    return l && l->expires_us && now < l->expires_us &&
        (l->model.state == DJLINK_CONN_VALIDATING || l->model.state == DJLINK_CONN_CONNECTED);
}

bool djlink_validation_link_begin(djlink_validation_link_t *l, const uint8_t local[6],
    const uint8_t peer[6], djlink_peer_role_t role, uint32_t attempt, uint64_t expires)
{
    if (!l || !local || !peer || !attempt || !expires ||
        role == DJLINK_PEER_ROLE_INVALID || djlink_peer_role(local, peer) != role) return false;
    *l = (djlink_validation_link_t){.expires_us = expires};
    memcpy(l->local, local, 6); memcpy(l->peer, peer, 6);
    djlink_connection_model_init(&l->model);
    l->model.attempt = attempt; l->model.role = role; l->model.state = DJLINK_CONN_VALIDATING;
    return true;
}

bool djlink_validation_link_approve(djlink_validation_link_t *l, uint32_t attempt, uint64_t now)
{
    if (!alive(l, now) || l->model.state != DJLINK_CONN_VALIDATING ||
        attempt != l->model.attempt || !l->model.identity_ok) return false;
    djlink_connection_model_event(&l->model, (djlink_connection_event_t){
        .kind = DJLINK_CONN_APPROVAL_OK, .attempt = attempt});
    return true;
}

bool djlink_validation_link_propose(djlink_validation_link_t *l, uint32_t session, uint64_t now)
{
    if (!alive(l, now) || !session || l->model.state != DJLINK_CONN_VALIDATING ||
        l->model.role != DJLINK_PEER_ROLE_CENTRAL || !l->model.identity_ok ||
        !l->model.approval_ok || !l->model.peer_approval_ok ||
        (l->model.session && l->model.session != session)) return false;
    djlink_connection_model_event(&l->model, (djlink_connection_event_t){
        .kind = DJLINK_CONN_SESSION_PROPOSED, .attempt = l->model.attempt, .session = session});
    l->proposed_session = session;
    return true;
}

bool djlink_validation_link_receive(djlink_validation_link_t *l, uint32_t attempt,
    const uint8_t *data, size_t size, uint64_t now, unsigned *actions)
{
    if (!actions) return false;
    *actions = 0;
    bool ok = alive(l, now) && djlink_validation_receive(&l->model, attempt,
        l->local, l->peer, data, size, actions);
    if (ok) l->last_received_kind = (djlink_validation_kind_t)data[3];
    return ok;
}

djlink_validation_kind_t djlink_validation_link_reply_kind(const djlink_validation_link_t *l)
{
    if (l->model.state == DJLINK_CONN_CONNECTED) return DJLINK_VALIDATE_ACK;
    if (l->last_received_kind == DJLINK_VALIDATE_IDENTITY || !l->model.approval_ok)
        return DJLINK_VALIDATE_IDENTITY;
    return DJLINK_VALIDATE_APPROVAL;
}

bool djlink_validation_link_frame(djlink_validation_link_t *l, djlink_validation_kind_t kind,
    uint64_t now, uint8_t out[DJLINK_VALIDATION_SIZE])
{
    if (!alive(l, now)) return false;
    djlink_validation_frame_t f = {.kind = kind, .role = l->model.role};
    memcpy(f.sender, l->local, 6); memcpy(f.receiver, l->peer, 6);
    if (kind != DJLINK_VALIDATE_IDENTITY) {
        if (!l->model.identity_ok || !l->model.approval_ok) return false;
        f.approved = true;
    }
    if (kind >= DJLINK_VALIDATE_PROPOSE) {
        if (!l->model.peer_approval_ok || !l->model.session) return false;
        f.session = l->model.session;
    }
    if (kind == DJLINK_VALIDATE_ACK && l->model.state != DJLINK_CONN_CONNECTED) return false;
    if (kind == DJLINK_VALIDATE_HEARTBEAT && l->model.state != DJLINK_CONN_CONNECTED) return false;
    return djlink_validation_encode(out, &f);
}

unsigned djlink_validation_link_tick(djlink_validation_link_t *l, uint64_t now)
{
    if (!l || alive(l, now) || (l->model.state != DJLINK_CONN_VALIDATING &&
        l->model.state != DJLINK_CONN_CONNECTED)) return 0;
    return djlink_connection_model_event(&l->model, (djlink_connection_event_t){
        .kind = DJLINK_CONN_FAILURE, .attempt = l->model.attempt});
}
