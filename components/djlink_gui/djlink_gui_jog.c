#include "djlink_gui_jog.h"
#include "src/core/lv_obj_event_private.h"
#include "src/draw/lv_draw_private.h"
#include "src/draw/sw/lv_draw_sw.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

enum { JOG_X=17, JOG_Y=121, JOG_SIZE=342, TILE=32,
    JOG_BYTES=JOG_SIZE*JOG_SIZE*2 };
static uint16_t *background, *pixels;
static lv_obj_t *image_obj;
static lv_image_dsc_t image;
static bool sync_on, marker_visible;
static unsigned marker_angle;
static lv_area_t marker_area;
#ifndef ESP_PLATFORM
static bool enabled=true;
void djlink_gui_jog_enable(bool value) {enabled=value;}
#endif

static void *allocate_pixels(void)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc(JOG_BYTES+63,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    return malloc(JOG_BYTES+63);
#endif
}
static void release_pixels(void *p)
{
#ifdef ESP_PLATFORM
    heap_caps_free(p);
#else
    free(p);
#endif
}

/* Use the pinned LVGL raster kernels only for the fixed background. No draw
 * tasks are queued against this off-screen buffer. Normal rotation uses the
 * small capsule compositor below, without LVGL line/circle tasks or masks. */
static void fixed_rect(lv_draw_task_t *task, int x, int y, int w, int h,
    unsigned color, int radius, unsigned border)
{
    lv_area_t area={x-JOG_X,y-JOG_Y,x-JOG_X+w-1,y-JOG_Y+h-1};
    lv_area_t fill_area=area;
    if(border) {
        ++fill_area.x1;++fill_area.y1;--fill_area.x2;--fill_area.y2;
    }
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill);
    fill.color=lv_color_hex(color);fill.radius=radius;
    lv_draw_sw_fill(task,&fill,&fill_area);
    if(border) {
        lv_draw_border_dsc_t edge;
        lv_draw_border_dsc_init(&edge);
        edge.color=lv_color_hex(border);edge.width=2;edge.radius=radius;
        lv_draw_sw_border(task,&edge,&area);
    }
}
static void build_background(void)
{
    lv_draw_buf_t buffer;
    /* Both allocations are manually aligned; stride is kept at 684 bytes. */
    lv_result_t result=lv_draw_buf_init(&buffer,JOG_SIZE,JOG_SIZE,
        LV_COLOR_FORMAT_RGB565,JOG_SIZE*2,background,JOG_BYTES);
    LV_ASSERT(result==LV_RESULT_OK);
    LV_UNUSED(result);
    lv_layer_t layer={.draw_buf=&buffer,.buf_area={0,0,JOG_SIZE-1,JOG_SIZE-1},
        .color_format=LV_COLOR_FORMAT_RGB565,.opa=LV_OPA_COVER};
    lv_draw_task_t task={.target_layer=&layer,.clip_area={0,0,JOG_SIZE-1,JOG_SIZE-1},
        .opa=LV_OPA_COVER};
    fixed_rect(&task,17,121,342,342,0x101720,0,0);
    fixed_rect(&task,20,124,168,168,0x805d31,0,0);
    fixed_rect(&task,188,124,168,168,sync_on?0x167ad6:0x244c86,0,0);
    fixed_rect(&task,20,292,168,168,0x604886,0,0);
    fixed_rect(&task,188,292,168,168,0x296252,0,0);
    fixed_rect(&task,17,121,342,342,0x101720,LV_RADIUS_CIRCLE,0);
    fixed_rect(&task,26,130,324,324,0x10222d,LV_RADIUS_CIRCLE,0x61d9c4);
    fixed_rect(&task,46,150,284,284,0x10222d,LV_RADIUS_CIRCLE,0x31515e);
    memcpy(pixels,background,JOG_BYTES);
    marker_visible=false;
}

static void draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event),&area);
    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);dsc.src=&image;
    lv_draw_image(lv_event_get_layer(event),&dsc,&area);
}
static void cover(lv_event_t *event)
{
    lv_cover_check_info_t *info=lv_event_get_param(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event),&area);
    if(info->res!=LV_COVER_RES_MASKED && info->area->x1>=area.x1 &&
       info->area->x2<=area.x2 && info->area->y1>=area.y1 && info->area->y2<=area.y2)
        info->res=LV_COVER_RES_COVER;
}
lv_obj_t *djlink_gui_jog_create(lv_obj_t *screen)
{
    image_obj=NULL;
#ifndef ESP_PLATFORM
    if(!enabled) return NULL;
#endif
    if(!pixels) {
        void *base=allocate_pixels(),*active=allocate_pixels();
        if(!base || !active) {
            release_pixels(base);release_pixels(active);return NULL;
        }
        /* GUI-lifetime storage, reused across screen rebuilds like the wave cache. */
        background=(uint16_t *)(((uintptr_t)base+63)&~(uintptr_t)63);
        pixels=(uint16_t *)(((uintptr_t)active+63)&~(uintptr_t)63);
#ifdef ESP_PLATFORM
        ESP_LOGI("djlink_gui","jog_compositor,v1,bytes=%u,ready=1",2u*(JOG_BYTES+63));
#endif
    }
    sync_on=false;build_background();
    image=(lv_image_dsc_t){.header={.magic=LV_IMAGE_HEADER_MAGIC,
        .cf=LV_COLOR_FORMAT_RGB565,.w=JOG_SIZE,.h=JOG_SIZE,.stride=JOG_SIZE*2},
        .data_size=JOG_BYTES,.data=(const uint8_t *)pixels};
    image_obj=lv_obj_create(screen);
    lv_obj_remove_style_all(image_obj);
    lv_obj_remove_flag(image_obj,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(image_obj,JOG_X,JOG_Y);lv_obj_set_size(image_obj,JOG_SIZE,JOG_SIZE);
    lv_obj_add_event_cb(image_obj,draw,LV_EVENT_DRAW_MAIN,NULL);
    lv_obj_add_event_cb(image_obj,cover,LV_EVENT_COVER_CHECK,NULL);
    return image_obj;
}
void djlink_gui_jog_sync(bool requested)
{
    if(!image_obj || sync_on==requested) return;
    sync_on=requested;build_background();lv_obj_invalidate(image_obj);
}

static void damage(const lv_area_t *area)
{
    lv_area_t absolute={area->x1+JOG_X,area->y1+JOG_Y,area->x2+JOG_X,area->y2+JOG_Y};
    lv_obj_invalidate_area(image_obj,&absolute);
}
static void restore(void)
{
    for(int y=marker_area.y1;y<=marker_area.y2;++y)
        memcpy(pixels+y*JOG_SIZE+marker_area.x1,background+y*JOG_SIZE+marker_area.x1,
            TILE*sizeof(uint16_t));
    damage(&marker_area);
}

/* Q3 capsule coverage. The dot/cross tests avoid divisions and square roots.
 * Only the edge pixels use 4x4 subpixel samples; the interior is opaque. */
static inline bool capsule(int x,int y,int dx,int dy,int length,int radius)
{
    int dot=x*dx+y*dy;
    if(dot<=0) return x*x+y*y<=radius*radius;
    if(dot>=length) {x-=dx;y-=dy;return x*x+y*y<=radius*radius;}
    int cross=x*dy-y*dx;
    return (int64_t)cross*cross<=(int64_t)radius*radius*length;
}
void djlink_gui_jog_update(bool visible,unsigned angle)
{
    if(!image_obj) return;
    angle%=360;
    if(marker_visible==visible && (!visible || marker_angle==angle)) return;
    if(marker_visible) restore();
    marker_visible=visible;marker_angle=angle;
    if(!visible) return;
    int sine=lv_trigo_sin((int16_t)angle),cosine=lv_trigo_sin((int16_t)(angle+90));
    int ax=188+sine*138/LV_TRIGO_SIN_MAX-JOG_X;
    int ay=292-cosine*138/LV_TRIGO_SIN_MAX-JOG_Y;
    int bx=188+sine*158/LV_TRIGO_SIN_MAX-JOG_X;
    int by=292-cosine*158/LV_TRIGO_SIN_MAX-JOG_Y;
    int left=(ax+bx)/2-16,top=(ay+by)/2-16;
    marker_area=(lv_area_t){left,top,left+TILE-1,top+TILE-1};
    int dx=(bx-ax)*8,dy=(by-ay)*8,length=dx*dx+dy*dy;
    uint16_t color=lv_color_to_u16(lv_color_hex(0xffbe68));
    for(int y=top;y<top+TILE;++y) for(int x=left;x<left+TILE;++x) {
        int px=(x-ax)*8,py=(y-ay)*8;
        if(!capsule(px,py,dx,dy,length,26)) continue;
        unsigned count=16;
        if(!capsule(px,py,dx,dy,length,14)) {
            count=0;
            for(int sy=-3;sy<=3;sy+=2) for(int sx=-3;sx<=3;sx+=2)
                count+=capsule(px+sx,py+sy,dx,dy,length,20);
        }
        if(count) {
            uint16_t *dst=&pixels[y*JOG_SIZE+x];
            *dst=count==16?color:lv_color_16_16_mix(color,*dst,(lv_opa_t)((count*255+8)/16));
        }
    }
    damage(&marker_area);
}
