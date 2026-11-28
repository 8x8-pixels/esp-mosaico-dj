#include "djlink_validation.h"
#include <string.h>

static bool valid(const djlink_validation_frame_t *f)
{
    if (!f || f->kind < DJLINK_VALIDATE_IDENTITY || f->kind > DJLINK_VALIDATE_HEARTBEAT ||
        f->role == DJLINK_PEER_ROLE_INVALID || djlink_peer_role(f->sender, f->receiver) != f->role) return false;
    if (f->kind == DJLINK_VALIDATE_IDENTITY) return !f->approved && f->session == 0;
    if (!f->approved) return false;
    if (f->kind == DJLINK_VALIDATE_APPROVAL) return f->session == 0;
    if (f->session == 0) return false;
    if (f->kind == DJLINK_VALIDATE_HEARTBEAT) return true;
    return f->role == (f->kind == DJLINK_VALIDATE_ACK ? DJLINK_PEER_ROLE_PERIPHERAL : DJLINK_PEER_ROLE_CENTRAL);
}

bool djlink_validation_encode(uint8_t out[DJLINK_VALIDATION_SIZE], const djlink_validation_frame_t *f)
{
    if (!out || !valid(f)) return false;
    memset(out, 0, DJLINK_VALIDATION_SIZE);
    out[0] = 'M'; out[1] = 'V'; out[2] = 1; out[3] = (uint8_t)f->kind;
    out[4] = (uint8_t)f->role; out[5] = f->approved ? 1 : 0;
    memcpy(out + 6, f->sender, 6); memcpy(out + 12, f->receiver, 6);
    for (unsigned i = 0; i < 4; ++i) out[18 + i] = (uint8_t)(f->session >> (8 * i));
    return true;
}

bool djlink_validation_decode(const uint8_t *data, size_t size, djlink_validation_frame_t *out)
{
    if (!out) return false;
    *out = (djlink_validation_frame_t){0};
    if (!data || size != DJLINK_VALIDATION_SIZE || data[0] != 'M' || data[1] != 'V' ||
        data[2] != 1 || data[5] > 1 || data[22] || data[23]) return false;
    djlink_validation_frame_t f = {.kind = data[3], .role = data[4], .approved = data[5] != 0};
    memcpy(f.sender, data + 6, 6); memcpy(f.receiver, data + 12, 6);
    for (unsigned i = 0; i < 4; ++i) f.session |= (uint32_t)data[18 + i] << (8 * i);
    if (!valid(&f)) return false;
    *out = f;
    return true;
}

bool djlink_validation_matches(const djlink_validation_frame_t *f, const uint8_t local[6],
                               const uint8_t peer[6], uint32_t expected_session)
{
    return local && peer && valid(f) && !memcmp(f->sender, peer, 6) &&
        !memcmp(f->receiver, local, 6) && f->session == expected_session;
}

bool djlink_validation_receive(djlink_connection_model_t *m, uint32_t attempt,
    const uint8_t local[6], const uint8_t peer[6], const uint8_t *data, size_t size, unsigned *actions)
{
    if (!actions) return false;
    *actions = 0;
    djlink_validation_frame_t f;
    if (!m || attempt != m->attempt || !local || !peer ||
        (m->state != DJLINK_CONN_VALIDATING && m->state != DJLINK_CONN_CONNECTED) ||
        djlink_peer_role(local, peer) != m->role || !djlink_validation_decode(data, size, &f) ||
        !djlink_validation_matches(&f, local, peer, f.session)) return false;
    djlink_connection_event_kind_t kind;
    switch (f.kind) {
    case DJLINK_VALIDATE_HEARTBEAT:
        return djlink_connection_model_allows(m, attempt, f.session);
    case DJLINK_VALIDATE_IDENTITY: kind = DJLINK_CONN_IDENTITY_OK; break;
    case DJLINK_VALIDATE_APPROVAL:
        if (!m->identity_ok) return false;
        kind = DJLINK_CONN_PEER_APPROVAL_OK; break;
    case DJLINK_VALIDATE_PROPOSE:
        if (!m->identity_ok || !m->approval_ok || !m->peer_approval_ok ||
            (m->session != 0 && m->session != f.session)) return false;
        kind = DJLINK_CONN_SESSION_PROPOSED; break;
    case DJLINK_VALIDATE_COMMIT:
    case DJLINK_VALIDATE_ACK:
        if (!m->identity_ok || !m->approval_ok || !m->peer_approval_ok || m->session != f.session) return false;
        kind = f.kind == DJLINK_VALIDATE_COMMIT ? DJLINK_CONN_COMMIT : DJLINK_CONN_COMMIT_ACK;
        break;
    default: return false;
    }
    *actions = djlink_connection_model_event(m, (djlink_connection_event_t){
        .kind = kind, .attempt = attempt, .session = f.session});
    return true;
}
