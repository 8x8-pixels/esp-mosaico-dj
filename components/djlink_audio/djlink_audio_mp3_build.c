#include "djlink_audio_mp3_build.h"
#include <string.h>

static void put32(uint8_t *p,uint32_t n)
{
    for(unsigned i=0;i<4;++i) p[i]=(uint8_t)(n>>(8*i));
}

bool djlink_mp3_index_build_with_scratch(djlink_mp3_read_at_t read_at,void *context,
    uint32_t bytes,uint8_t *out,size_t capacity,size_t *written,void *scratch,size_t scratch_bytes)
{
    if(written) *written=0;
    if(!read_at || !out || !written || !scratch || !scratch_bytes || bytes<4 || capacity<72) return false;
    uint8_t head[10];uint32_t offset=0;
    if(!read_at(context,0,head,bytes<10?bytes:10)) return false;
    if(!memcmp(head,"ID3",3)) {
        if(bytes<10 || head[3]<2 || head[3]>4 || head[4]==255 ||
            (head[5] & (head[3]==2?0x3f:head[3]==3?0x1f:0x0f))) return false;
        uint32_t size=0;
        for(unsigned i=6;i<10;++i) {if(head[i]&128) return false;size=(size<<7)|head[i];}
        offset=10+size+(head[3]==4 && (head[5]&16)?10:0);
        if(offset>bytes) return false;
    }
    djlink_mp3_frame_t format={0};uint32_t frames=0,start=0,available=0,flags=0;
    for(;;) {
        if(offset==bytes) break;
        uint32_t left=bytes-offset;
        if(left==128) {
            if(!read_at(context,offset,head,3)) return false;
            if(!memcmp(head,"TAG",3)) break;
        }
        djlink_mp3_frame_t frame;
        if(left<4 || !read_at(context,offset,head,4) || !djlink_mp3_frame_parse(head,&frame) || frame.bytes>left) return false;
        if(!format.rate) {
            format=frame;
            if(left>=40) {
                if(!read_at(context,offset+36,head,4) || !memcmp(head,"VBRI",4)) return false;
            }
            if(!read_at(context,offset+frame.main_offset,head,4)) return false;
            if(!memcmp(head,"Xing",4) || !memcmp(head,"Info",4)) {flags=1;offset+=frame.bytes;continue;}
        }
        if(frame.rate!=format.rate || frame.channels!=format.channels) return false;
        uint32_t side;
        if(!read_at(context,offset,head,4)) return false;
        side=offset+4+((head[1]&1)?0:2);
        if(!read_at(context,side,head,2)) return false;
        uint32_t reservoir=((uint32_t)head[0]<<1)|(head[1]>>7);
        if(reservoir>available) return false;
        available+=frame.bytes-frame.main_offset;if(available>511) available=511;
        if(frames==DJLINK_MP3_INDEX_MAX_FRAMES || (size_t)frames+2>(capacity-64)/4) return false;
        if(!frames) start=offset;
        put32(out+64+(size_t)frames*4,offset);++frames;offset+=frame.bytes;
    }
    if(!frames) return false;
    put32(out+64+(size_t)frames*4,offset);
    uint32_t crc=0;
    for(uint32_t at=0;at<bytes;) {
        uint32_t count=bytes-at;if(count>scratch_bytes) count=(uint32_t)scratch_bytes;
        if(!read_at(context,at,scratch,count)) return false;
        crc=djlink_mp3_crc32(crc,scratch,count);at+=count;
    }
    memset(out,0,64);memcpy(out,"DJMP3I01",8);
    put32(out+8,1);put32(out+12,64);put32(out+16,bytes);put32(out+20,crc);
    put32(out+24,format.rate);put32(out+28,format.channels);put32(out+32,1152);
    put32(out+36,frames);put32(out+40,start);put32(out+44,offset);put32(out+48,32);
    size_t size=64+((size_t)frames+1)*4;
    put32(out+52,djlink_mp3_crc32(0,out+64,size-64));put32(out+56,flags);
    put32(out+60,djlink_mp3_crc32(0,out,60));
    djlink_mp3_index_t check;
    if(!djlink_mp3_index_parse(out,size,bytes,&check)) return false;
    *written=size;return true;
}

bool djlink_mp3_index_build(djlink_mp3_read_at_t read_at,void *context,
    uint32_t bytes,uint8_t *out,size_t capacity,size_t *written)
{
    uint8_t scratch[128];
    return djlink_mp3_index_build_with_scratch(read_at,context,bytes,out,capacity,written,scratch,sizeof(scratch));
}
