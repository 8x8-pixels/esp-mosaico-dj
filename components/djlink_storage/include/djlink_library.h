#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define DJLINK_LIBRARY_MAX 1024u
#define DJLINK_LIBRARY_MANIFEST_MAX (1024u*1024u)
typedef struct {
    char path[256],index_file[96];
    uint32_t file_bytes,file_crc32,index_bytes;
    int64_t mtime;
    uint8_t index_sha256[32];
} djlink_library_entry_t;
typedef struct {
    void *context;
    void *(*allocate)(size_t);
    void (*deallocate)(void *);
    bool (*hash)(const void *,size_t,uint8_t[32]);
    bool (*trust_read)(void *,uint8_t[48]);
    bool (*trust_write)(void *,const uint8_t[48]);
    bool (*writable)(void *,bool);
    const char *(*track)(void *,size_t);
    /* Called at bounded I/O/scan boundaries; false cancels. */
    bool (*progress)(void *,unsigned,size_t,size_t,uint64_t);
} djlink_library_ops_t;
typedef struct {
    djlink_library_entry_t *entries;
    size_t count;
    uint64_t generation;
    bool ready;
} djlink_library_t;
enum { DJLINK_LIBRARY_OK, DJLINK_LIBRARY_INVALID, DJLINK_LIBRARY_IO, DJLINK_LIBRARY_MEMORY,
    DJLINK_LIBRARY_CANCELLED, DJLINK_LIBRARY_TRUST, DJLINK_LIBRARY_FORMAT };
void djlink_library_free(djlink_library_t *,const djlink_library_ops_t *);
bool djlink_library_dirty(const djlink_library_ops_t *);
int djlink_library_prepare(const char *root,size_t count,const djlink_library_ops_t *,djlink_library_t *);

/* Immutable binding copied into the decoder's shared index owner. */
typedef struct {
    uint64_t generation;
    uint32_t file_bytes;
    uint8_t path_sha256[32],index_sha256[32];
} djlink_library_token_t;
int djlink_library_validate(const char *root,const char *path,uint32_t file_bytes,
    const djlink_library_token_t *,const djlink_library_t *,const djlink_library_ops_t *);
/* Reads only the managed index, never the MP3. Caller owns returned data. */
int djlink_library_read_index(const char *root,const char *path,uint32_t file_bytes,
    const djlink_library_t *,const djlink_library_ops_t *,void **data,size_t *bytes,djlink_library_token_t *);
