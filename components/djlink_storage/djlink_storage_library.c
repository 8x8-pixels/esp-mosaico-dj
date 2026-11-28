#include "djlink_storage_probe.h"
#include "djlink_library.h"
#include <stdatomic.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
static djlink_library_t library;
static atomic_uint phase,done,total,processed;
static atomic_int failure;
static atomic_bool cancelled,ready;
static int64_t last_yield;
static void *allocate(size_t bytes) {return heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);}
static bool hash(const void *data,size_t bytes,uint8_t out[32])
{size_t actual=0;return psa_hash_compute(PSA_ALG_SHA_256,data,bytes,out,32,&actual)==PSA_SUCCESS&&actual==32;}
static bool read_trust(void *context,uint8_t b[48])
{(void)context;nvs_handle_t h;size_t bytes=48;if(nvs_open("djlink_lib",NVS_READONLY,&h)!=ESP_OK)return false;
 esp_err_t e=nvs_get_blob(h,"trust_v1",b,&bytes);nvs_close(h);return e==ESP_OK&&bytes==48;}
static bool write_trust(void *context,const uint8_t b[48])
{(void)context;if(nvs_flash_init()!=ESP_OK)return false;nvs_handle_t h;if(nvs_open("djlink_lib",NVS_READWRITE,&h)!=ESP_OK)return false;
 esp_err_t e=nvs_set_blob(h,"trust_v1",b,48);if(e==ESP_OK)e=nvs_commit(h);nvs_close(h);return e==ESP_OK;}
static bool writable(void *context,bool enabled) {(void)context;return djlink_storage_library_writable(enabled);}
static const char *track(void *context,size_t index) {(void)context;return djlink_storage_mp3_path(index);}
static bool progress(void *context,unsigned p,size_t index,size_t count,uint64_t bytes)
{(void)context;atomic_store(&phase,p);atomic_store(&done,(unsigned)index);atomic_store(&total,(unsigned)count);
 atomic_store(&processed,bytes>UINT32_MAX?UINT32_MAX:(uint32_t)bytes);
 int64_t now=esp_timer_get_time();if(now-last_yield>=4000){vTaskDelay(1);last_yield=esp_timer_get_time();}
 return !atomic_load(&cancelled);}
static const djlink_library_ops_t ops={NULL,allocate,heap_caps_free,hash,read_trust,write_trust,writable,track,progress};
bool djlink_storage_library_invalidate(void)
{atomic_store(&ready,false);return djlink_library_dirty(&ops);}
bool djlink_storage_library_ready(void) {return atomic_load(&ready);}
void djlink_storage_library_begin(void) {atomic_store(&cancelled,false);}
bool djlink_storage_library_cancelled(void) {return atomic_load(&cancelled);}
void djlink_storage_library_cancel(void) {atomic_store(&cancelled,true);}
void djlink_storage_library_status(djlink_storage_library_status_t *s)
{if(s)*s=(djlink_storage_library_status_t){atomic_load(&phase),atomic_load(&done),atomic_load(&total),atomic_load(&processed),atomic_load(&failure)};}
esp_err_t djlink_storage_library_prepare(void)
{
 atomic_store(&ready,false);atomic_store(&failure,0);
 atomic_store(&done,0);atomic_store(&total,(unsigned)djlink_storage_mp3_count());atomic_store(&phase,1);last_yield=esp_timer_get_time();
 if(!djlink_storage_library_writable(false)){atomic_store(&phase,5);atomic_store(&failure,ESP_FAIL);return ESP_FAIL;}
 if(psa_crypto_init()!=PSA_SUCCESS){atomic_store(&phase,5);atomic_store(&failure,ESP_FAIL);return ESP_FAIL;}
 int result=djlink_library_prepare("/dj",djlink_storage_mp3_count(),&ops,&library);
 esp_err_t error=result==0?ESP_OK:result==DJLINK_LIBRARY_MEMORY?ESP_ERR_NO_MEM:ESP_FAIL;
 atomic_store(&failure,error);if(!error)atomic_store(&done,(unsigned)library.count);atomic_store(&phase,error?5:4);
 atomic_store(&ready,error==ESP_OK);
 ESP_LOGI("djlink_library","library_prepare,v1,result=%d,detail=%d,tracks=%u,generation=%llu,stack_free=%u",
 error,result,(unsigned)library.count,(unsigned long long)library.generation,(unsigned)uxTaskGetStackHighWaterMark(NULL));
 return error;
}

bool djlink_storage_library_managed(void) {return atomic_load(&phase)!=0;}
static esp_err_t index_failure(int error,uint64_t generation,bool initial)
{
 if(error==DJLINK_LIBRARY_OK)return ESP_OK;
 if(error==DJLINK_LIBRARY_MEMORY)return ESP_ERR_NO_MEM;
 /* A stale worker may reject its token, but cannot poison a newer library.
  * Never write NVS from the decoder task. The preparation owner repairs it. */
 if(atomic_load(&ready) && library.generation==generation && (initial||error!=DJLINK_LIBRARY_INVALID)) {
  atomic_store(&failure,ESP_ERR_INVALID_STATE);atomic_store(&phase,5);atomic_store(&ready,false);
 }
 return ESP_ERR_INVALID_STATE;
}
esp_err_t djlink_storage_library_read_index(const char *path,uint32_t file_bytes,void **data,size_t *bytes,djlink_library_token_t *token)
{
 if(data)*data=NULL;
 if(bytes)*bytes=0;
 if(token)memset(token,0,sizeof(*token));
 if(!data||!bytes||!token)return ESP_ERR_INVALID_ARG;
 if(!atomic_load(&ready)||!djlink_storage_library_readonly())return ESP_ERR_INVALID_STATE;
 uint64_t generation=library.generation;
 int error=djlink_library_read_index("/dj",path,file_bytes,&library,&ops,data,bytes,token);
 if(error==DJLINK_LIBRARY_OK && (!atomic_load(&ready)||generation!=library.generation||!djlink_storage_library_readonly())) {
  heap_caps_free(*data);*data=NULL;*bytes=0;memset(token,0,sizeof(*token));return ESP_ERR_INVALID_STATE;
 }
 return index_failure(error,generation,true);
}
esp_err_t djlink_storage_library_validate(const char *path,uint32_t file_bytes,const djlink_library_token_t *token)
{
 if(!token||!atomic_load(&ready)||!djlink_storage_library_readonly())return ESP_ERR_INVALID_STATE;
 int error=djlink_library_validate("/dj",path,file_bytes,token,&library,&ops);
 return index_failure(error,token->generation,false);
}
