#pragma once

typedef enum {
    DJLINK_STORAGE_UNMAP, DJLINK_STORAGE_USB_STOP, DJLINK_STORAGE_MSC_STOP,
    DJLINK_STORAGE_SYNC, DJLINK_STORAGE_MOUNT, DJLINK_STORAGE_INSPECT, DJLINK_STORAGE_DONE,
} djlink_storage_commit_phase_t;

typedef int (*djlink_storage_commit_step_t)(void *context, djlink_storage_commit_phase_t phase);

int djlink_storage_commit(djlink_storage_commit_phase_t *phase,
    djlink_storage_commit_step_t step, void *context);
