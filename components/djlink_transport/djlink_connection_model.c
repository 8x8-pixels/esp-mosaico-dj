#include "djlink_connection_model.h"
#include <stddef.h>

void djlink_connection_model_init(djlink_connection_model_t *m)
{
    if (m) *m = (djlink_connection_model_t){.state = DJLINK_CONN_INIT, .attempt = 1};
}

bool djlink_connection_model_allows(const djlink_connection_model_t *m,
                                    uint32_t attempt, uint32_t session)
{
    return m && m->state == DJLINK_CONN_CONNECTED && session != 0 &&
        m->attempt == attempt && m->session == session;
}

unsigned djlink_connection_model_event(djlink_connection_model_t *m,
                                      djlink_connection_event_t e)
{
    if (!m || e.attempt != m->attempt) return DJLINK_CONN_ACT_NONE;
    if (e.kind == DJLINK_CONN_FAILURE && m->state != DJLINK_CONN_CLOSING &&
        m->state != DJLINK_CONN_BACKOFF && m->state != DJLINK_CONN_FAULT) {
        m->state = DJLINK_CONN_CLOSING;
        m->session = 0;
        return DJLINK_CONN_ACT_CLOSE;
    }
    switch (m->state) {
    case DJLINK_CONN_INIT:
        if (e.kind == DJLINK_CONN_STARTED) {
            m->state = DJLINK_CONN_DISCOVERABLE;
            return DJLINK_CONN_ACT_DISCOVER;
        }
        break;
    case DJLINK_CONN_DISCOVERABLE:
        if (e.kind == DJLINK_CONN_CANDIDATE && e.role == DJLINK_PEER_ROLE_CENTRAL) {
            m->role = e.role; m->state = DJLINK_CONN_STOPPING;
            return DJLINK_CONN_ACT_STOP;
        }
        // A passive connection may arrive before discovery of that peer.
        if (e.kind == DJLINK_CONN_ACCEPTED) {
            m->role = DJLINK_PEER_ROLE_PERIPHERAL;
            m->state = DJLINK_CONN_VALIDATING;
            return DJLINK_CONN_ACT_VALIDATE;
        }
        break;
    case DJLINK_CONN_STOPPING:
        if (e.kind == DJLINK_CONN_ACCEPTED) {
            m->role = DJLINK_PEER_ROLE_PERIPHERAL;
            m->state = DJLINK_CONN_VALIDATING;
            return DJLINK_CONN_ACT_VALIDATE;
        }
        if (e.kind == DJLINK_CONN_STOPPED) {
            m->state = DJLINK_CONN_DIALING;
            return DJLINK_CONN_ACT_DIAL;
        }
        break;
    case DJLINK_CONN_DIALING:
        if (e.kind == DJLINK_CONN_DIALED) {
            m->state = DJLINK_CONN_VALIDATING;
            return DJLINK_CONN_ACT_VALIDATE;
        }
        break;
    case DJLINK_CONN_VALIDATING:
        if (e.kind == DJLINK_CONN_IDENTITY_OK) m->identity_ok = true;
        if (e.kind == DJLINK_CONN_APPROVAL_OK && m->identity_ok) m->approval_ok = true;
        if (e.kind == DJLINK_CONN_PEER_APPROVAL_OK && m->identity_ok) m->peer_approval_ok = true;
        if (e.kind == DJLINK_CONN_SESSION_PROPOSED && m->identity_ok && m->approval_ok && m->peer_approval_ok &&
            m->session == 0 && e.session != 0) m->session = e.session;
        if (m->identity_ok && m->approval_ok && m->peer_approval_ok && e.session != 0 && e.session == m->session &&
            ((m->role == DJLINK_PEER_ROLE_CENTRAL && e.kind == DJLINK_CONN_COMMIT_ACK) ||
             (m->role == DJLINK_PEER_ROLE_PERIPHERAL && e.kind == DJLINK_CONN_COMMIT))) {
            // Never accept a different session through COMMIT/ACK.
            m->session = e.session; m->state = DJLINK_CONN_CONNECTED;
            return DJLINK_CONN_ACT_READY |
                (m->role == DJLINK_PEER_ROLE_PERIPHERAL ? DJLINK_CONN_ACT_ACK : 0);
        }
        break;
    case DJLINK_CONN_CONNECTED:
        if (e.kind == DJLINK_CONN_COMMIT && m->role == DJLINK_PEER_ROLE_PERIPHERAL &&
            e.session == m->session) return DJLINK_CONN_ACT_ACK;
        break;
    case DJLINK_CONN_CLOSING:
        if (e.kind == DJLINK_CONN_CLEANUP_FAILED) m->state = DJLINK_CONN_FAULT;
        if (e.kind == DJLINK_CONN_CLEANED) m->state = DJLINK_CONN_BACKOFF;
        break;
    case DJLINK_CONN_BACKOFF:
        if (e.kind == DJLINK_CONN_RETRY) {
            if (m->attempt == UINT32_MAX) { m->state = DJLINK_CONN_FAULT; break; }
            uint32_t next = m->attempt + 1;
            djlink_connection_model_init(m); m->attempt = next;
            m->state = DJLINK_CONN_DISCOVERABLE;
            return DJLINK_CONN_ACT_DISCOVER;
        }
        break;
    case DJLINK_CONN_FAULT:
        break;
    }
    return DJLINK_CONN_ACT_NONE;
}
