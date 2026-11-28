#include "djlink_audio_pcm_supply_mp3.h"
#include <string.h>

_Static_assert(sizeof(djlink_audio_pcm_supply_mp3_t)<=384,"MP3 supply adapter budget");
_Static_assert(sizeof(djlink_audio_pcm_supply_mp3_t)+sizeof(djlink_audio_pcm_supply_t)<=1920,
    "PCM transport + worker/adapter budget");

static bool release_decoder(void *context)
{
    djlink_audio_pcm_supply_mp3_t *a=context;
    if(!a) return false;
    a->pending=NULL;a->pending_frames=0;a->position_valid=false;
    if(a->decoder==a->metadata) djlink_audio_mp3_retire_decoder(a->decoder);
    else djlink_audio_mp3_close(a->decoder);
    a->decoder=NULL;
    /* Existing core cleanup blocks for its file-task ACK; it has no failure
     * return. Supply stop cannot ACK until this callback has actually returned. */
    return true;
}
static djlink_audio_pcm_supply_result_t fail(djlink_audio_pcm_supply_mp3_t *a,
    esp_err_t error,djlink_audio_pcm_supply_result_t result)
{
    a->last_error=error;a->position_valid=false;a->pending=NULL;a->pending_frames=0;return result;
}
bool djlink_audio_pcm_supply_mp3_init(djlink_audio_pcm_supply_mp3_t *a,djlink_audio_mp3_t *metadata,const char *path)
{
    if(!a || !metadata || !path || !path[0]) return false;
    size_t length=0;
    while(length<sizeof(a->path) && path[length]) ++length;
    uint32_t duration=djlink_audio_mp3_duration(metadata);
    if(length==sizeof(a->path) || duration<2 || duration==UINT32_MAX) return false;
    /* Allow a quiescent caller to use the object's own path on re-init. */
    char copied_path[260];memcpy(copied_path,path,length+1);
    memset(a,0,sizeof(*a));a->metadata=metadata;a->decoder=metadata;a->duration=duration;
    memcpy(a->path,copied_path,length+1);
    a->position_valid=djlink_audio_mp3_next_position(metadata,&a->position) && a->position<=duration;
    return true;
}
static djlink_audio_pcm_supply_result_t prepare(void *context,uint32_t first)
{
    djlink_audio_pcm_supply_mp3_t *a=context;
    if(!a || !a->metadata) return DJLINK_PCM_SUPPLY_PROTOCOL_ERROR;
    if(first>=a->duration) return fail(a,ESP_ERR_INVALID_ARG,DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
    if(a->decoder && a->position_valid && a->position==first) {
        djlink_audio_mp3_set_finite(a->decoder);a->last_error=ESP_OK;return DJLINK_PCM_SUPPLY_OK;
    }
    /* The worker normally closes a prior context in a separate step. Initial
     * seed mismatch still needs retirement here before any new codec opens. */
    release_decoder(a);
    djlink_audio_mp3_t *prepared=NULL;
    esp_err_t result=djlink_audio_mp3_prepare_seek(a->metadata,a->path,first,&prepared);
    if(result!=ESP_OK || !prepared) {
        if(prepared==a->metadata) djlink_audio_mp3_retire_decoder(prepared);
        else djlink_audio_mp3_close(prepared);
        return fail(a,result==ESP_OK?ESP_ERR_INVALID_STATE:result,DJLINK_PCM_SUPPLY_IO_ERROR);
    }
    a->decoder=prepared;djlink_audio_mp3_set_finite(prepared);
    uint32_t position;
    if(!djlink_audio_mp3_next_position(prepared,&position) || position!=first) {
        release_decoder(a);return fail(a,ESP_ERR_INVALID_RESPONSE,DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
    }
    a->position=position;a->position_valid=true;a->last_error=ESP_OK;return DJLINK_PCM_SUPPLY_OK;
}
static djlink_audio_pcm_supply_result_t copy(void *context,int16_t *output,uint32_t frames)
{
    djlink_audio_pcm_supply_mp3_t *a=context;
    if(!a || !a->metadata) return DJLINK_PCM_SUPPLY_PROTOCOL_ERROR;
    if(!a->decoder || !a->position_valid || !output || !frames || frames>DJLINK_PCM_SUPPLY_QUANTUM ||
        a->position>a->duration || frames>a->duration-a->position)
        return fail(a,ESP_ERR_INVALID_STATE,DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
    uint32_t left=frames;
    while(left) {
        if(!a->pending_frames) {
            const int16_t *pcm=NULL;size_t count=0;
            esp_err_t result=djlink_audio_mp3_next(a->decoder,&pcm,&count);
            if(result!=ESP_OK) return fail(a,result,DJLINK_PCM_SUPPLY_DECODE_ERROR);
            if(!pcm || !count || count>2048) return fail(a,ESP_ERR_INVALID_RESPONSE,DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
            a->pending=pcm;a->pending_frames=count;
        }
        size_t count=a->pending_frames<left?a->pending_frames:left;
        memcpy(output,a->pending,count*2*sizeof(int16_t));
        output+=count*2;left-=(uint32_t)count;a->position+=(uint32_t)count;
        a->pending+=count*2;a->pending_frames-=count;
    }
    a->last_error=ESP_OK;return DJLINK_PCM_SUPPLY_OK;
}
djlink_audio_pcm_source_ops_t djlink_audio_pcm_supply_mp3_ops(djlink_audio_pcm_supply_mp3_t *a)
{return (djlink_audio_pcm_source_ops_t){a,prepare,copy,release_decoder};}
