#include "djlink_gui_scene.h"
#include "djlink_gui_jog.h"
#include "src/core/lv_obj_event_private.h"
#if defined(ESP_PLATFORM) && CONFIG_LV_USE_PROFILER
#include "djlink_draw_profile.h"
#define APP_DRAW_MARK(begin) djlink_draw_profile_mark("app_draw", begin)
#else
#define APP_DRAW_MARK(begin) ((void)0)
#endif

#include <stdio.h>
#include <string.h>
#include "djlink_gui_fonts.h"
#include "djlink_gui_cost.h"
#include "djlink_gui_mock.h"

#include <stdlib.h>
#include "src/draw/sw/lv_draw_sw_grad.h"
#include "src/draw/sw/lv_draw_sw_mask.h"
#include "src/draw/sw/lv_draw_sw_mask_private.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

typedef struct {
    bool built;
    bool sync_on;
    unsigned screen, category, mock;
    unsigned settings_page;
    lv_obj_t *status, *time, *bpm, *tempo, *tempo_panel, *thumb, *jog_marker, *jog_image, *play, *link, *sync, *sync_button;
    lv_obj_t *scroll_rail, *scroll_thumb, *head, *library, *volume, *brightness, *save;
    lv_obj_t *output_choices[2];
    lv_obj_t *quantize, *quantize_off, *quantize_units[4];
    lv_obj_t *snap, *snap_off, *snap_units[4], *settings_content, *settings_scroll_thumb;
    unsigned head_width;
    int tempo_rate, jog_angle;
    lv_point_t jog_inner, jog_outer;
    uint32_t pad_colors[6];
    lv_obj_t *rows[4], *names[4], *details[4], *markers[4];
    lv_obj_t *tabs[3], *playing, *footer_time, *load;
    lv_obj_t *cue_edit, *trash[6];
    lv_obj_t *cost_jog[3];
    lv_obj_t *pads[6], *modal, *modal_title, *modal_prompt, *modal_accept;
    lv_obj_t *pair_modal, *pair_title;
    lv_obj_t *prepare_retry,*prepare_usb;
} scene_objects_t;

static scene_objects_t objects;
static lv_obj_t *preview_shape, *preview_missing;
static uint8_t preview_values[DJLINK_UI_WAVE_CUE_WIDTH];
static unsigned preview_count;
static bool preview_smooth;
static lv_obj_t *grid_overlay;
static lv_obj_t *cue_overlay,*wave_separator;
static bool wave_composed;
static int wave_head=-1;
static uint16_t *wave_composite;
static bool wave_composite_attempted;
static bool wave_composite_dirty=true;
static uint8_t grid_columns[DJLINK_UI_WAVE_CUE_WIDTH];

unsigned djlink_gui_scene_cost_object(const lv_obj_t *object)
{
    if (!object) return DJLINK_GUI_OBJECT_OTHER;
    if (object==preview_shape) return DJLINK_GUI_OBJECT_WAVE;
    if (object==grid_overlay || object==cue_overlay || object==objects.head) return DJLINK_GUI_OBJECT_OVERLAY;
    if (object==objects.jog_marker) return DJLINK_GUI_OBJECT_MARKER;
    for (unsigned i=0; i<3; ++i) if (object==objects.cost_jog[i]) return DJLINK_GUI_OBJECT_JOG;
    if (lv_obj_check_type(object, &lv_label_class)) return DJLINK_GUI_OBJECT_LABEL;
    return DJLINK_GUI_OBJECT_OTHER;
}

static void draw_beatgrid_impl(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t line;
    lv_draw_rect_dsc_init(&line);
    for (unsigned x = 0; x < (unsigned)lv_area_get_width(&area); x++) {
        if (!grid_columns[x]) continue;
        bool downbeat = grid_columns[x] == 2;
        line.bg_color = lv_color_hex(downbeat ? 0xf08b82 : 0x78909b);
        line.bg_opa = downbeat ? LV_OPA_80 : LV_OPA_60;
        lv_area_t stripe = {area.x1 + (int)x, area.y1, area.x1 + (int)x + (downbeat ? 1 : 0), area.y2};
        lv_draw_rect(layer, &line, &stripe);
    }
}
static void draw_beatgrid(lv_event_t *event)
{
    if(wave_composed && preview_shape && !lv_obj_has_flag(preview_shape,LV_OBJ_FLAG_HIDDEN)) return;
    APP_DRAW_MARK(true);
    draw_beatgrid_impl(event);
    APP_DRAW_MARK(false);
}


static int16_t cue_x[9]; // normal Cue followed by Hot Cue A-H; -1 is hidden
static char cue_groups[8][9]; // render-owned storage outlives queued LVGL draw tasks
static int16_t cue_group_left[8];
static unsigned cue_group_count;

static void update_cue_groups(int width)
{
    unsigned order[8], count = 0;
    for (unsigned marker = 1; marker < 9; marker++) {
        if (cue_x[marker] < 0) continue;
        unsigned index = count++;
        while (index && cue_x[order[index - 1]] > cue_x[marker]) {
            order[index] = order[index - 1]; index--;
        }
        order[index] = marker;
    }
    cue_group_count = 0;
    for (unsigned index = 0; index < count; cue_group_count++) {
        unsigned first = index, letters = 0;
        do {
            cue_groups[cue_group_count][letters++] = (char)('A' + order[index] - 1);
            index++;
            if (index == count) break;
            int group_width = (int)letters * 12;
            int group_left = cue_x[order[first]] < width - group_width ? cue_x[order[first]] : width - group_width;
            int next_left = cue_x[order[index]] < width - 12 ? cue_x[order[index]] : width - 12;
            if (cue_x[order[index]] - cue_x[order[index - 1]] > 12 && next_left > group_left + group_width + 2) break;
        } while (true);
        cue_groups[cue_group_count][letters] = 0;
        int label_width = (int)letters * 12;
        cue_group_left[cue_group_count] = (int16_t)(cue_x[order[first]] < width - label_width
            ? cue_x[order[first]] : width - label_width);
    }
}

static void draw_cue_markers_impl(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t line;
    lv_draw_rect_dsc_init(&line);
    line.bg_opa = LV_OPA_COVER;
    lv_draw_rect_dsc_t tag;
    lv_draw_rect_dsc_init(&tag);
    tag.bg_color = lv_color_hex(0x192635);
    tag.bg_opa = LV_OPA_80;
    tag.radius = 2;
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.font = &lv_font_montserrat_14;
    int width = lv_area_get_width(&area);
    for (unsigned marker = 0; marker < 9; marker++) {
        if (cue_x[marker] < 0) continue;
        int x = area.x1 + cue_x[marker];
        line.bg_color = lv_color_hex(marker ? 0xffbe68 : 0xb995f2);
        lv_area_t stem = {x, marker ? area.y1 : area.y1 + 18, x + 1, marker ? area.y1 + 22 : area.y2};
        lv_draw_rect(layer, &line, &stem);
        int flag_x = cue_x[marker] < width - 10 ? cue_x[marker] : width - 10;
        lv_area_t flag = {area.x1 + flag_x, marker ? area.y1 : area.y2 - 1,
            area.x1 + flag_x + 9, marker ? area.y1 + 1 : area.y2};
        lv_draw_rect(layer, &line, &flag);
        if (!marker) {
            int left = cue_x[0] < width - 32 ? cue_x[0] : width - 32;
            lv_area_t box = {area.x1 + left, area.y2 - 17, area.x1 + left + 31, area.y2 - 2};
            lv_draw_rect(layer, &tag, &box);
            label.text = "CUE"; label.color = line.bg_color;
            lv_draw_label(layer, &label, &box);
        }
    }
    for (unsigned group = 0; group < cue_group_count; group++) {
        int label_width = (int)strlen(cue_groups[group]) * 12;
        int left = cue_group_left[group];
        lv_area_t box = {area.x1 + left, area.y1 + 3, area.x1 + left + label_width - 1, area.y1 + 18};
        lv_draw_rect(layer, &tag, &box);
        label.text = cue_groups[group]; label.color = lv_color_hex(0xffbe68);
        lv_draw_label(layer, &label, &box);
    }
}
static void draw_cue_markers(lv_event_t *event)
{
    if(wave_composed && preview_shape && !lv_obj_has_flag(preview_shape,LV_OBJ_FLAG_HIDDEN)) return;
    APP_DRAW_MARK(true);
    draw_cue_markers_impl(event);
    APP_DRAW_MARK(false);
}


static lv_color_t preview_color(unsigned whiteness)
{
    unsigned red = 43 + 180 * whiteness / 7;
    unsigned green = 136 + 109 * whiteness / 7;
    unsigned blue = 184 + 71 * whiteness / 7;
    return lv_color_hex((red << 16) | (green << 8) | blue);
}

// Three-column filter: preserve attacks while softening narrow valleys and color changes.
static unsigned preview_sample(unsigned index)
{
    unsigned center = preview_values[index];
    if (!preview_smooth || preview_count < 2) return center;
    unsigned left = preview_values[index ? index - 1 : index];
    unsigned right = preview_values[index + 1 < preview_count ? index + 1 : index];
    unsigned height = ((left & 31) + 2 * (center & 31) + (right & 31) + 2) / 4;
    if (height < (center & 31)) height = center & 31;
    unsigned white = ((left >> 5) + 2 * (center >> 5) + (right >> 5) + 2) / 4;
    return height | (white << 5);
}
#define WAVE_PIXELS (DJLINK_UI_WAVE_CUE_WIDTH * DJLINK_UI_WAVE_HEIGHT)
#define WAVE_PALETTE (8u * 33u * DJLINK_UI_WAVE_HEIGHT)
static uint16_t *wave_memory;
static bool wave_alloc_attempted;
static bool wave_palette_ready, wave_cache_valid;
static uint8_t wave_cached_values[DJLINK_UI_WAVE_CUE_WIDTH];
static uint8_t wave_cached_top[DJLINK_UI_WAVE_CUE_WIDTH];
static unsigned wave_cached_count, wave_cached_width;
static bool wave_cached_smooth;
static lv_image_dsc_t wave_image;
#ifndef ESP_PLATFORM
static bool wave_bitmap_enabled = true;
void djlink_gui_scene_wave_bitmap(bool enabled) {
    wave_bitmap_enabled=enabled;wave_composed=enabled && wave_composite && wave_memory && preview_shape;
    if(preview_shape) lv_obj_set_height(preview_shape,wave_composed?72:DJLINK_UI_WAVE_HEIGHT);
    if(wave_separator) lv_obj_set_style_bg_opa(wave_separator,wave_composed && !lv_obj_has_flag(preview_shape,LV_OBJ_FLAG_HIDDEN)?LV_OPA_TRANSP:LV_OPA_COVER,0);
    if(objects.head) lv_obj_set_style_bg_opa(objects.head,wave_composed && !lv_obj_has_flag(preview_shape,LV_OBJ_FLAG_HIDDEN)?LV_OPA_TRANSP:LV_OPA_COVER,0);
}
#endif

static bool ensure_wave_memory(void)
{
    if (!wave_memory) {
        if (wave_alloc_attempted) return false;
        wave_alloc_attempted = true;
#ifdef ESP_PLATFORM
        wave_memory = heap_caps_malloc((WAVE_PIXELS + WAVE_PALETTE) * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        wave_memory = malloc((WAVE_PIXELS + WAVE_PALETTE) * sizeof(uint16_t));
#endif
#ifdef ESP_PLATFORM
        ESP_LOGI("djlink_gui", "wave_bitmap,v1,bytes=%u,ready=%u",
            (unsigned)((WAVE_PIXELS + WAVE_PALETTE) * sizeof(uint16_t)), wave_memory != NULL);
#endif
        if (!wave_memory) return false;
    }
    return true;
}

/* Dedicated RGB565 compositor. LVGL supplies font metrics/static glyph data,
 * but no grid/Cue/head draw tasks or intermediate LVGL layers are generated. */
static void wave_rect(unsigned width,int x1,int y1,int x2,int y2,unsigned color,lv_opa_t opa)
{
    uint16_t fg=lv_color_to_u16(lv_color_hex(color));
    if(x1<0) x1=0;
    if(y1<0) y1=0;
    if(x2>=(int)width) x2=(int)width-1;
    if(y2>71) y2=71;
    for(int y=y1;y<=y2;y++) for(int x=x1;x<=x2;x++) {
        uint16_t *dst=&wave_composite[y*width+x];
        *dst=opa==LV_OPA_COVER?fg:lv_color_16_16_mix(fg,*dst,opa);
    }
}
static void wave_text(unsigned width,int x,int y,const char *text,unsigned color)
{
    const lv_font_t *font=&lv_font_montserrat_14;
    uint16_t fg=lv_color_to_u16(lv_color_hex(color));
    for(unsigned i=0;text[i];i++) {
        lv_font_glyph_dsc_t g;
        if(!lv_font_get_glyph_dsc(font,&g,(uint8_t)text[i],(uint8_t)text[i+1])) continue;
        g.req_raw_bitmap=1;
        const uint8_t *bits=font->get_glyph_bitmap(&g,NULL);
        if(bits) for(unsigned gy=0;gy<g.box_h;gy++) for(unsigned gx=0;gx<g.box_w;gx++) {
            unsigned bpp=(unsigned)g.format;
            unsigned bit=g.stride?gy*g.stride*8+gx*bpp:(gy*g.box_w+gx)*bpp;
            unsigned a=bpp==8?bits[bit/8]:((bits[bit/8]>>(8-bpp-bit%8))&((1U<<bpp)-1))*255/((1U<<bpp)-1);
            int px=x+g.ofs_x+(int)gx;
            int py=y+font->line_height-font->base_line-g.box_h-g.ofs_y+(int)gy;
            if(a && px>=0 && px<(int)width && py>=0 && py<72) {
                uint16_t *dst=&wave_composite[py*width+px];
                *dst=a==255?fg:lv_color_16_16_mix(fg,*dst,(lv_opa_t)a);
            }
        }
        lv_font_glyph_release_draw_data(&g);
        x+=g.adv_w;
    }
}
static void wave_tag(unsigned width,int x,int y,int tag_width,const char *text,unsigned color)
{
    static uint8_t corners[2][2];static bool initialized;
    if(!initialized) {
        lv_draw_sw_mask_radius_param_t mask;
        lv_area_t area={0,0,31,15};
        lv_draw_sw_mask_radius_init(&mask,&area,2,false);
        for(unsigned row=0;row<2;row++) {
            uint8_t line[32];memset(line,255,sizeof(line));
            mask.dsc.cb(line,0,(int32_t)row,32,&mask);
            corners[row][0]=line[0];corners[row][1]=line[1];
        }
        lv_draw_sw_mask_free_param(&mask);initialized=true;
    }
    uint16_t fg=lv_color_to_u16(lv_color_hex(0x192635));
    for(int row=0;row<16;row++) for(int col=0;col<tag_width;col++) {
        unsigned edge_y=(unsigned)(row<8?row:15-row),edge_x=(unsigned)(col<tag_width/2?col:tag_width-1-col);
        unsigned mask=edge_x<2 && edge_y<2?corners[edge_y][edge_x]:255;
        unsigned alpha=mask==255?LV_OPA_80:(mask*LV_OPA_80)>>8;
        int px=x+col,py=y+row;
        if(px>=0 && px<(int)width && py>=0 && py<72) {
            uint16_t *dst=&wave_composite[py*width+px];
            *dst=lv_color_16_16_mix(fg,*dst,(lv_opa_t)alpha);
        }
    }
    wave_text(width,x,y,text,color);
}
static void compose_wave(unsigned width)
{
    memcpy(wave_composite,wave_memory,width*DJLINK_UI_WAVE_HEIGHT*sizeof(uint16_t));
    wave_rect(width,0,66,(int)width-1,71,0x192635,LV_OPA_COVER);
    wave_rect(width,0,66,(int)width-1,67,0x405368,LV_OPA_COVER);
    for(unsigned x=0;x<width;x++) if(grid_columns[x])
        wave_rect(width,(int)x,0,(int)x+(grid_columns[x]==2?1:0),65,
            grid_columns[x]==2?0xf08b82:0x78909b,grid_columns[x]==2?LV_OPA_80:LV_OPA_60);
    for(unsigned m=0;m<9;m++) if(cue_x[m]>=0) {
        int x=cue_x[m],flag=x<(int)width-10?x:(int)width-10;
        unsigned color=m?0xffbe68:0xb995f2;
        wave_rect(width,x,m?0:18,x+1,m?22:71,color,LV_OPA_COVER);
        wave_rect(width,flag,m?0:70,flag+9,m?1:71,color,LV_OPA_COVER);
        if(!m) wave_tag(width,x<(int)width-32?x:(int)width-32,54,32,"CUE",color);
    }
    for(unsigned i=0;i<cue_group_count;i++)
        wave_tag(width,cue_group_left[i],3,(int)strlen(cue_groups[i])*12,cue_groups[i],0xffbe68);
    if(wave_head>=0) wave_rect(width,wave_head,0,wave_head+1,71,0xedf4fa,LV_OPA_COVER);
    wave_composite_dirty=false;
}

static bool draw_wave_bitmap(lv_layer_t *layer, const lv_area_t *area)
{
#ifndef ESP_PLATFORM
    if (!wave_bitmap_enabled) return false;
#endif
    unsigned width = (unsigned)lv_area_get_width(area);
    unsigned rows = DJLINK_UI_WAVE_HEIGHT;
    if (width < 2 || width > DJLINK_UI_WAVE_CUE_WIDTH || rows != DJLINK_UI_WAVE_HEIGHT) return false;
    if(!ensure_wave_memory()) return false;
    uint16_t background = lv_color_to_u16(lv_color_hex(0x192635));
    uint16_t *palette = wave_memory + WAVE_PIXELS;
    if (!wave_palette_ready) {
        for (unsigned white=0; white<8; ++white) {
            lv_grad_dsc_t grad = {0};
            grad.dir = LV_GRAD_DIR_VER; grad.stops_count = 2;
            grad.stops[0].color = grad.stops[1].color = preview_color(white);
            grad.stops[0].frac = 0; grad.stops[1].frac = 255;
            for (unsigned height=2; height<=64; height+=2) {
                unsigned half = height/2;
                for (unsigned y=0; y<height; ++y) {
                    grad.stops[0].opa = y<half ? LV_OPA_40 : LV_OPA_COVER;
                    grad.stops[1].opa = y<half ? LV_OPA_COVER : LV_OPA_40;
                    lv_color_t color; lv_opa_t opa;
                    lv_draw_sw_grad_color_calculate(&grad, half, y % half, &color, &opa);
                    palette[(white*33+half)*rows+y] = lv_color_16_16_mix(lv_color_to_u16(color), background,
                        opa >= LV_OPA_MAX ? LV_OPA_COVER : opa);
                }
            }
        }
        wave_palette_ready = true;
    }
    if (!wave_cache_valid || wave_cached_width != width || wave_cached_count != preview_count ||
        wave_cached_smooth != preview_smooth || memcmp(wave_cached_values, preview_values, sizeof(preview_values))) {
#if defined(ESP_PLATFORM) && DJLINK_GUI_COST_SAMPLING
        djlink_gui_cost_enter(DJLINK_GUI_COST_BUILD);
#endif
        bool reuse_pixels = wave_cache_valid && wave_cached_width == width;
        if (!reuse_pixels) {
            for (unsigned i = 0; i < width * rows; ++i) wave_memory[i] = background;
        }
        for (unsigned x=0; x<width; ++x) {
            unsigned scaled = x*(preview_count-1), index=scaled/(width-1), fraction=scaled%(width-1);
            unsigned a=preview_sample(index), b=preview_sample(index+1<preview_count ? index+1 : index);
            unsigned height=(((a&31)*(width-1-fraction)+(b&31)*fraction)*(rows-2)/((width-1)*31)) & ~1u;
            unsigned white=((a>>5)*(width-1-fraction)+(b>>5)*fraction+(width-1)/2)/(width-1);
            unsigned top=(rows-height)/2;
            if (reuse_pixels) {
                for (unsigned y = wave_cached_top[x]; y < top; ++y) {
                    wave_memory[y * width + x] = background;
                    wave_memory[(rows - 1 - y) * width + x] = background;
                }
            }
            for (unsigned y=0; y<height; ++y)
                wave_memory[(top+y)*width+x] = palette[(white*33+height/2)*rows+y];
            wave_cached_top[x] = (uint8_t)top;
        }
#if defined(ESP_PLATFORM) && DJLINK_GUI_COST_SAMPLING
        djlink_gui_cost_leave();
#endif
        memcpy(wave_cached_values, preview_values, sizeof(preview_values));
        wave_cached_width=width; wave_cached_count=preview_count; wave_cached_smooth=preview_smooth;
        wave_cache_valid=true;wave_composite_dirty=true;
        wave_image = (lv_image_dsc_t){.header={.magic=LV_IMAGE_HEADER_MAGIC, .cf=LV_COLOR_FORMAT_RGB565,
            .w=width, .h=rows, .stride=width*2}, .data_size=width*rows*2, .data=(const uint8_t *)wave_memory};
    }
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    if(wave_composed) {
        if(wave_composite_dirty) compose_wave(width);
        wave_image.header.h=72;wave_image.data_size=width*72*2;
        wave_image.data=(const uint8_t *)wave_composite;
    } else {
        wave_image.header.h=DJLINK_UI_WAVE_HEIGHT;wave_image.data_size=width*DJLINK_UI_WAVE_HEIGHT*2;
        wave_image.data=(const uint8_t *)wave_memory;
    }
    image.src = &wave_image;
    lv_draw_image(layer, &image, area);
    return true;
}

static void draw_preview_impl(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    // Fixed LVGL 9.5 layer clip is in the same absolute coordinates as the object.
    lv_area_t visible = layer->_clip_area;
    if (visible.x1 < area.x1) visible.x1 = area.x1;
    if (visible.x2 > area.x2) visible.x2 = area.x2;
    if (visible.y1 < area.y1) visible.y1 = area.y1;
    if (visible.y2 > area.y2) visible.y2 = area.y2;
    if (visible.x1 > visible.x2 || visible.y1 > visible.y2) return;
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_opa = LV_OPA_COVER;
    int width = lv_area_get_width(&area);
    if (width < 2 || !preview_count || preview_count > sizeof(preview_values)) return;
    if (draw_wave_bitmap(layer, &area)) return;
    int first_x = visible.x1 - area.x1;
    int end_x = visible.x2 - area.x1 + 1;
    int run_start = first_x, run_height = -1, run_white = -1;
    for (int x = first_x; x <= end_x; x++) {
        int height = -1;
        int white = -1;
        if (x < end_x) {
            unsigned scaled = (unsigned)x * (preview_count - 1);
            unsigned index = scaled / (unsigned)(width - 1);
            unsigned fraction = scaled % (unsigned)(width - 1);
            unsigned first_value = preview_sample(index);
            unsigned first = first_value & 31;
            unsigned next = index + 1 < preview_count ? index + 1 : index;
            unsigned second_value = preview_sample(next);
            unsigned second = second_value & 31;
            height = (int)((first * ((unsigned)width - 1 - fraction) + second * fraction) * (unsigned)(lv_area_get_height(&area) - 2) / ((unsigned)(width - 1) * 31));
            white = (int)(((first_value >> 5) * ((unsigned)width - 1 - fraction) +
                (second_value >> 5) * fraction + (unsigned)(width - 1) / 2) / (unsigned)(width - 1));
        }
        if (height > 0) height &= ~1; // Equal extent above and below the center.
        if (height == run_height && white == run_white) continue;
        if (run_height > 0) {
            int top = area.y1 + (lv_area_get_height(&area) - run_height) / 2;
            lv_area_t strip = {area.x1 + run_start, top, area.x1 + x - 1, top + run_height - 1};
            fill.bg_color = preview_color((unsigned)run_white);
            fill.bg_grad.dir = LV_GRAD_DIR_VER;
            fill.bg_grad.stops_count = 2;
            fill.bg_grad.stops[0] = (lv_grad_stop_t){.color = fill.bg_color, .opa = LV_OPA_40, .frac = 0};
            fill.bg_grad.stops[1] = (lv_grad_stop_t){.color = fill.bg_color, .opa = LV_OPA_COVER, .frac = 255};
            strip.y2 = top + run_height / 2 - 1;
            // Preserve full vertical gradient coordinates; only cull invisible halves.
            if (strip.y1 <= visible.y2 && strip.y2 >= visible.y1) lv_draw_rect(layer, &fill, &strip);
            fill.bg_grad.stops[0].opa = LV_OPA_COVER;
            fill.bg_grad.stops[1].opa = LV_OPA_40;
            strip.y1 = strip.y2 + 1;
            strip.y2 = top + run_height - 1;
            if (strip.y1 <= visible.y2 && strip.y2 >= visible.y1) lv_draw_rect(layer, &fill, &strip);
        }
        run_start = x; run_height = height; run_white = white;
    }
}
static void draw_preview(lv_event_t *event)
{
    APP_DRAW_MARK(true);
    draw_preview_impl(event);
    APP_DRAW_MARK(false);
}


static lv_obj_t *rectangle(lv_obj_t *parent, int left, int top, int width, int height, unsigned color, int radius)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(object, left, top);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, radius, 0);
    return object;
}

static lv_obj_t *text(lv_obj_t *parent, int left, int top, int width, int height, const char *value, bool centered, bool japanese)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_pos(label, left, top);
    lv_obj_set_size(label, width, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(label, lv_color_hex(0xedf4fa), 0);
    lv_obj_set_style_text_align(label, centered ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_font(label, japanese ? &djlink_font_jp_20 : &lv_font_montserrat_18, 0);
    lv_label_set_text(label, value);
    return label;
}

static void update_text(lv_obj_t *label, const char *value)
{
    if (label && strcmp(lv_label_get_text(label), value)) lv_label_set_text(label, value);
}

static lv_obj_t *button(lv_obj_t *parent, int left, int top, int width, int height, const char *value, unsigned color)
{
    lv_obj_t *object = rectangle(parent, left, top, width, height, color, 8);
    text(object, 0, (height - 24) / 2, width, 24, value, true, false);
    return object;
}

static void wave_cover_check(lv_event_t *event)
{
    lv_cover_check_info_t *info = lv_event_get_param(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    if (info->res != LV_COVER_RES_MASKED && preview_count &&
        info->area->x1 >= area.x1 && info->area->x2 <= area.x2 &&
        info->area->y1 >= area.y1 && info->area->y2 <= area.y2) {
        info->res = LV_COVER_RES_COVER;
    }
}

static void wave(lv_obj_t *screen, bool cues)
{
    rectangle(screen, cues ? 16 : 8, cues ? 16 : 8, cues ? 448 : 360, cues ? 80 : 96, 0x192635, 6);
    preview_missing = text(screen, 24, 56, cues ? 416 : 328, 24, "NO WAVEFORM", false, false);
    unsigned width = cues ? DJLINK_UI_WAVE_CUE_WIDTH : DJLINK_UI_WAVE_DECK_WIDTH;
    if(!wave_composite_attempted) {
        wave_composite_attempted=true;
#ifdef ESP_PLATFORM
        wave_composite=heap_caps_malloc(DJLINK_UI_WAVE_CUE_WIDTH*72*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
        wave_composite=malloc(DJLINK_UI_WAVE_CUE_WIDTH*72*2);
#endif
#ifdef ESP_PLATFORM
        ESP_LOGI("djlink_gui","wave_compositor,v1,bytes=%u,ready=%u",
            DJLINK_UI_WAVE_CUE_WIDTH*72*2,wave_composite!=NULL);
#endif
    }
    wave_composed=wave_composite!=NULL && ensure_wave_memory();wave_composite_dirty=true;wave_head=-1;
    preview_shape = rectangle(screen, 24, DJLINK_UI_WAVE_TOP, width, wave_composed?72:DJLINK_UI_WAVE_HEIGHT, 0x192635, 0);
    lv_obj_set_style_bg_opa(preview_shape, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(preview_shape, wave_cover_check, LV_EVENT_COVER_CHECK, NULL);
    memset(preview_values, 0, sizeof(preview_values));
    preview_count = 0;
    lv_obj_add_event_cb(preview_shape, draw_preview, LV_EVENT_DRAW_MAIN, NULL);
    objects.head_width = width;
    wave_separator=rectangle(screen, 24, 86, objects.head_width, 2, 0x405368, 0);
    if(wave_composed) lv_obj_set_style_bg_opa(wave_separator,LV_OPA_TRANSP,0);
    grid_overlay = rectangle(screen, 24, DJLINK_UI_WAVE_TOP, width, DJLINK_UI_WAVE_HEIGHT, 0, 0);
    lv_obj_set_style_bg_opa(grid_overlay, LV_OPA_TRANSP, 0);
    memset(grid_columns, 0, sizeof(grid_columns));
    lv_obj_add_event_cb(grid_overlay, draw_beatgrid, LV_EVENT_DRAW_MAIN, NULL);
    cue_overlay = rectangle(screen, 24, DJLINK_UI_WAVE_TOP, width, 72, 0, 0);
    lv_obj_set_style_bg_opa(cue_overlay, LV_OPA_TRANSP, 0);
    for (unsigned index = 0; index < 9; index++) cue_x[index] = -1;
    cue_group_count = 0;
    lv_obj_add_event_cb(cue_overlay, draw_cue_markers, LV_EVENT_DRAW_MAIN, NULL);
    objects.head = rectangle(screen, 24, DJLINK_UI_WAVE_TOP, 2, 72, 0xedf4fa, 0);
    if(wave_composed) lv_obj_set_style_bg_opa(objects.head,LV_OPA_TRANSP,0);
    objects.status = text(screen, 24, 20, cues ? 416 : 328, 24, "", false, false);
}

static void draw_jog_marker_impl(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(0xffbe68);
    line.width = 5;
    line.round_start = line.round_end = 1;
    line.p1.x = area.x1 + objects.jog_inner.x; line.p1.y = area.y1 + objects.jog_inner.y;
    line.p2.x = area.x1 + objects.jog_outer.x; line.p2.y = area.y1 + objects.jog_outer.y;
    lv_draw_line(lv_event_get_layer(event), &line);
}
static void draw_jog_marker(lv_event_t *event)
{
    APP_DRAW_MARK(true);
    draw_jog_marker_impl(event);
    APP_DRAW_MARK(false);
}


static void draw_delete_cross_impl(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(0xffffff);
    line.width = 2;
    line.round_start = line.round_end = 1;
    line.p1.x = area.x1 + 7; line.p1.y = area.y1 + 7;
    line.p2.x = area.x1 + 16; line.p2.y = area.y1 + 16;
    lv_draw_line(lv_event_get_layer(event), &line);
    line.p1.y = area.y1 + 16; line.p2.y = area.y1 + 7;
    lv_draw_line(lv_event_get_layer(event), &line);
}
static void draw_delete_cross(lv_event_t *event)
{
    APP_DRAW_MARK(true);
    draw_delete_cross_impl(event);
    APP_DRAW_MARK(false);
}


static void deck(lv_obj_t *screen)
{
    wave(screen, false);
    button(screen, 376, 8, 96, 96, "BROWSE", 0x284c56);
    rectangle(screen, 20, 124, 168, 168, 0x805d31, 0);
    objects.sync_button = rectangle(screen, 188, 124, 168, 168, 0x244c86, 0);
    rectangle(screen, 20, 292, 168, 168, 0x604886, 0);
    rectangle(screen, 188, 292, 168, 168, 0x296252, 0);
    objects.jog_image = djlink_gui_jog_create(screen);
    if (!objects.jog_image) {
        objects.cost_jog[0] = rectangle(screen, 17, 121, 342, 342, 0x101720, LV_RADIUS_CIRCLE);
        lv_obj_t *wheel = rectangle(screen, 26, 130, 324, 324, 0x10222d, LV_RADIUS_CIRCLE);
        objects.cost_jog[1] = wheel;
        lv_obj_set_style_border_width(wheel, 2, 0);
        lv_obj_set_style_border_color(wheel, lv_color_hex(0x61d9c4), 0);
        lv_obj_t *ring = rectangle(screen, 46, 150, 284, 284, 0x10222d, LV_RADIUS_CIRCLE);
        objects.cost_jog[2] = ring;
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(0x31515e), 0);
        objects.jog_marker = rectangle(screen, 0, 0, 32, 32, 0, 0);
        lv_obj_set_style_bg_opa(objects.jog_marker, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(objects.jog_marker, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(objects.jog_marker, draw_jog_marker, LV_EVENT_DRAW_MAIN, NULL);
        objects.jog_angle = -1;
    } else objects.cost_jog[0] = objects.jog_image;
    text(screen, 20, 124, 60, 48, "HOT\nCUE", true, false);
    lv_obj_t *sync = text(screen, 286, 134, 76, 24, "SYNC", true, false);
    objects.sync=sync;
    lv_obj_set_style_text_color(sync, lv_color_hex(0xffffff), 0);
    text(screen, 16, 427, 78, 24, "CUE", true, false);
    objects.play = text(screen, 280, 430, 80, 24, "PLAY", true, false);
    text(screen, 98, 232, 180, 24, "BPM", true, false);
    objects.bpm = text(screen, 88, 260, 200, 58, "--.--", true, false);
    lv_obj_set_style_text_font(objects.bpm, &lv_font_montserrat_48, 0);
    objects.link = text(screen, 88, 326, 200, 24, "LOCAL / NO SYNC", true, false);
    objects.time = text(screen, 88, 356, 200, 24, "", true, false);
    objects.tempo_panel = rectangle(screen, 376, 112, 96, 360, 0x233747, 10);
    text(objects.tempo_panel, 0, 12, 96, 24, "TEMPO", true, false);
    rectangle(objects.tempo_panel, 44, 54, 8, 252, 0x0b1821, 4);
    for (unsigned tick = 0; tick < 7; tick++) rectangle(objects.tempo_panel, 19, 54 + (int)tick * 42, 10, 2, 0x7896a8, 0);
    objects.thumb = rectangle(objects.tempo_panel, 14, 166, 68, 28, 0x61d9c4, 5);
    objects.tempo = text(objects.tempo_panel, 0, 324, 96, 24, "", true, false);
}

static void browser(lv_obj_t *screen, unsigned category, unsigned settings_page)
{
    objects.library = text(screen, 16, 10, 240, 24, "LIBRARY", false, true);
    objects.status = text(screen, 272, 10, 192, 24, "", true, false);
    const char *tabs[] = {"TRACKS", "PLAYLIST", "SETTINGS"};
    for (unsigned index = 0; index < 3; index++) {
        objects.tabs[index] = button(screen, 16 + (int)index * 149, 48, index == 2 ? 150 : 149,
            category == DJLINK_UI_SETTINGS ? 64 : 80, tabs[index],
            index == category ? 0x1c303e : 0x12232c);
        lv_obj_set_style_radius(objects.tabs[index], 0, 0);
    }
    if (category == DJLINK_UI_TRACKS || category == DJLINK_UI_PLAYLIST) {
        for (unsigned row = 0; row < 4; row++) {
            objects.rows[row] = rectangle(screen, 16, 128 + (int)row * 70, 448, 70, 0x1b2c3b, 0);
            objects.markers[row] = text(objects.rows[row], 6, 10, 24, 24, "", true, false);
            objects.names[row] = text(objects.rows[row], 34, 6, 402, 29, "", false, true);
            objects.details[row] = text(objects.rows[row], 34, 40, 402, 24, "", false, false);
        }
        objects.scroll_rail = rectangle(screen, 458, 132, 4, 272, 0x10222d, 2);
        objects.scroll_thumb = rectangle(objects.scroll_rail, 0, 0, 4, 16, 0x61d9c4, 2);
    } else if (category == DJLINK_UI_SETTINGS) {
        rectangle(screen, 16, 112, 448, 296, 0x1c303e, 0);
        const char *sections[] = {"AUDIO / LCD", "HOT CUE", "SYSTEM"};
        for (unsigned i = 0; i < 3; i++) {
            lv_obj_t *tab = button(screen, 16 + (int)i * 152, 128, 144, 48, sections[i], i == settings_page ? 0x294655 : 0x1c303e);
            lv_obj_set_style_radius(tab, 0, 0);
            if (i == settings_page) rectangle(screen, 16 + (int)i * 152, 128, 144, 3, 0x61d9c4, 0);
        }
        rectangle(screen, 16, 176, 448, 232, 0x294655, 0);
        if (settings_page == 1) {
            lv_obj_t *clip = rectangle(screen, 16, 184, 448, 224, 0x294655, 0);
            objects.settings_content = rectangle(clip, 0, 0, 448, 352, 0x294655, 0);
            const char *units[] = {"1 BEAT", "1/2", "1/4", "1/8"};
            for (unsigned section = 0; section < 2; section++) {
                int top = (int)section * 184;
                lv_obj_t *content = objects.settings_content;
                text(content, 16, top, 416, 24, section ? "RECALL QUANTIZE" : "REGISTER SNAP", false, false);
                lv_obj_t *off = button(content, 0, top + 28, 216, 48, "OFF", 0x263a4c);
                lv_obj_t *on = button(content, 232, top + 28, 216, 48, "ON", 0x263a4c);
                if (section) { objects.quantize_off = off; objects.quantize = on; }
                else { objects.snap_off = off; objects.snap = on; }
                text(content, 16, top + 88, 416, 24, "BEAT VALUE", false, false);
                for (unsigned i = 0; i < 4; i++) {
                    lv_obj_t *unit = button(content, (int)i * 114, top + 118, 106, 48, units[i], 0x263a4c);
                    if (section) objects.quantize_units[i] = unit; else objects.snap_units[i] = unit;
                }
            }
            rectangle(screen, 468, 184, 4, 224, 0x1c303e, 0);
            objects.settings_scroll_thumb = rectangle(screen, 468, 184, 4, 142, 0x61d9c4, 0);
        } else if (settings_page == 0) {
            text(screen, 32, 182, 416, 24, "AUDIO OUTPUT", false, false);
            objects.output_choices[0] = button(screen, 16, 212, 216, 48, "ONBOARD", 0x263a4c);
            objects.output_choices[1] = button(screen, 248, 212, 216, 48, "EXTERNAL", 0x263a4c);
            text(screen, 32, 290, 208, 29, "VOLUME", false, false);
            objects.volume = text(screen, 304, 290, 104, 29, "", true, false);
            text(screen, 32, 354, 208, 29, "BRIGHTNESS", false, false);
            objects.brightness = text(screen, 304, 354, 104, 29, "", true, false);
            button(screen, 248, 280, 56, 48, "-", 0x284c56);
            button(screen, 408, 280, 56, 48, "+", 0x284c56);
            button(screen, 248, 344, 56, 48, "-", 0x284c56);
            button(screen, 408, 344, 56, 48, "+", 0x284c56);
        } else {
            text(screen, 32, 184, 416, 24, "USB FILE TRANSFER", false, false);
            text(screen, 32, 230, 416, 112, "USB STORAGE (MSC)\nStops playback for file transfer.\nSafely eject on PC before return.", false, false);
            button(screen, 16, 354, 448, 48, "OPEN USB STORAGE", 0x805d31);
        }
    }
    rectangle(screen, 0, 416, 480, 64, 0x12232c, 0);
    button(screen, 16, 424, 112, 48, "DECK", 0x284c56);
    objects.playing = text(screen, 144, 420, 200, 29, "", false, true);
    objects.footer_time = text(screen, 144, 452, 200, 24, "", false, false);
    objects.load = button(screen, category == DJLINK_UI_SETTINGS ? 328 : 360, 424,
        category == DJLINK_UI_SETTINGS ? 136 : 104, 48, "LOAD", 0x805d31);
    if (category == DJLINK_UI_SETTINGS) {
        objects.save = objects.load;
        lv_obj_add_flag(objects.playing, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.footer_time, LV_OBJ_FLAG_HIDDEN);
    }
    objects.modal = rectangle(screen, 32, 176, 416, 176, 0x304253, 8);
    objects.modal_prompt = text(objects.modal, 12, 12, 392, 24, "REPLACE PLAYING TRACK?", true, false);
    objects.modal_title = text(objects.modal, 12, 42, 392, 58, "", true, true);
    button(objects.modal, 0, 112, 192, 64, "CANCEL", 0x284c56);
    objects.modal_accept = button(objects.modal, 224, 112, 192, 64, "LOAD", 0x805d31);
    lv_obj_add_flag(objects.modal, LV_OBJ_FLAG_HIDDEN);
}

static void cues(lv_obj_t *screen)
{
    wave(screen, true);
    for (unsigned slot = 0; slot < 6; slot++)
        objects.pads[slot] = button(screen, slot % 2 ? 248 : 16, 112 + (int)(slot / 2) * 96, 216, 80, "", 0x304253);
    for (unsigned slot = 0; slot < 6; slot++) {
        objects.trash[slot] = rectangle(objects.pads[slot], 184, 8, 24, 24, 0, LV_RADIUS_CIRCLE);
        lv_obj_set_style_bg_opa(objects.trash[slot], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(objects.trash[slot], lv_color_hex(0xffffff), 0);
        lv_obj_set_style_border_width(objects.trash[slot], 2, 0);
        lv_obj_add_event_cb(objects.trash[slot], draw_delete_cross, LV_EVENT_DRAW_MAIN, NULL);
        lv_obj_add_flag(objects.trash[slot], LV_OBJ_FLAG_HIDDEN);
    }
    button(screen, 16, 416, 288, 48, "RETURN TO JOG", 0x284c56);
    objects.cue_edit = button(screen, 320, 416, 144, 48, "EDIT", 0x284c56);
}

static const char *audio_state(const djlink_ui_snapshot_t *view)
{
    if (view->busy && !view->hotcue_committed) return "WORKING";
    if (view->audio.fault) return "FAULT";
    if (view->cue_sampling) return "CUE PLAY";
    if (!view->audio.ready) return "NO STREAM";
    if (view->audio.scratching) return "SCRATCH";
    return "";
}

void djlink_gui_scene_update(lv_obj_t *screen, const djlink_ui_snapshot_t *view)
{
    bool rebuild = !objects.built || objects.mock != view->mock_scene || objects.screen != view->model.screen ||
        (view->model.screen == DJLINK_UI_BROWSER && (objects.category != view->model.category ||
            objects.settings_page != view->model.settings_page));
    if (rebuild) {
        wave_separator=NULL;wave_composed=false;
        grid_overlay = NULL;
        cue_overlay = NULL;
        preview_shape = NULL;
        preview_missing = NULL;
        lv_obj_clean(screen);
        objects = (scene_objects_t){.built = true, .screen = view->model.screen, .category = view->model.category,
            .settings_page = view->model.settings_page, .mock = view->mock_scene};
        lv_obj_set_style_bg_color(screen, lv_color_hex(0x101720), 0);
        if (view->mock_scene) djlink_gui_mock_draw(screen, view->mock_scene);
        else if (view->model.screen == DJLINK_UI_DECK) deck(screen);
        else if (view->model.screen == DJLINK_UI_BROWSER) browser(screen, view->model.category, view->model.settings_page);
        else if (view->model.screen == DJLINK_UI_LIBRARY) {
            text(screen,32,64,416,48,"LIBRARY PREPARATION",true,false);
            objects.status=text(screen,32,144,416,128,"",true,false);
            objects.playing=text(screen,32,264,416,40,"",true,false);
            objects.prepare_retry=button(screen,32,320,416,60,"RETRY PREPARATION",0x805d31);
            objects.prepare_usb=button(screen,32,400,416,60,"USB STORAGE",0x314c60);
        }
        else if (view->model.screen == DJLINK_UI_USB) {
            text(screen, 32, 64, 416, 40, "MSC MODE", true, false);
            text(screen, 32, 144, 416, 160, "Eject the drive on your PC\nbefore leaving this mode.\nThen commit and return.\nAudio playback is stopped.", true, false);
            button(screen, 32, 336, 416, 64, "COMMIT & RETURN TO DECK", 0x805d31);
            objects.status = text(screen, 32, 416, 416, 48, "", true, false);
        } else cues(screen);
    }
    if (view->mock_scene) return;
    if(view->model.screen==DJLINK_UI_LIBRARY) {
        char progress[160];
        if(view->library_phase==5) snprintf(progress,sizeof(progress),"Preparation failed: 0x%X\nRetry or update tracks over USB.",view->last_error);
        else snprintf(progress,sizeof(progress),"%s\nTrack %u / %u",view->library_phase==3?"Saving indexes...":view->library_phase==2?"Scanning tracks...":view->library_phase==4?"Preparing first track...":"Checking library...",view->library_done,view->library_total);
        lv_obj_set_style_bg_color(objects.prepare_retry,lv_color_hex(view->busy?0x36424b:0x805d31),0);
        update_text(lv_obj_get_child(objects.prepare_retry,0),view->busy?"PREPARING...":"RETRY PREPARATION");
        update_text(lv_obj_get_child(objects.prepare_usb,0),view->busy?"CANCEL & OPEN USB":"USB STORAGE");
        update_text(objects.status,progress);
        snprintf(progress,sizeof(progress),"Read: %lu KiB",(unsigned long)(view->library_bytes/1024));update_text(objects.playing,progress);
        return;
    }
    if (view->model.pair_confirming && !objects.pair_modal) {
        objects.pair_modal = rectangle(screen, 32, 176, 416, 176, 0x304253, 8);
        text(objects.pair_modal, 12, 12, 392, 24, "CONNECT TO THIS DECK?", true, false);
        objects.pair_title = text(objects.pair_modal, 12, 42, 392, 58, "", true, false);
        button(objects.pair_modal, 0, 112, 192, 64, "CANCEL", 0x284c56);
        button(objects.pair_modal, 224, 112, 192, 64, "CONNECT", 0x805d31);
    }
    if (objects.pair_modal) {
        if (view->model.pair_confirming) {
            char peer[48];
            snprintf(peer, sizeof(peer), "DECK %02X:%02X:%02X:%02X:%02X:%02X",
                view->link_peer[0], view->link_peer[1], view->link_peer[2],
                view->link_peer[3], view->link_peer[4], view->link_peer[5]);
            update_text(objects.pair_title, peer);
            lv_obj_remove_flag(objects.pair_modal, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(objects.pair_modal, LV_OBJ_FLAG_HIDDEN);
    }
    if (objects.link) update_text(objects.link, djlink_ui_link_text(view->link_state, view->sync_state));
    if (objects.sync) {
        if (objects.sync_on != view->sync_requested) {
            lv_obj_set_style_bg_color(objects.sync_button,
                lv_color_hex(view->sync_requested?0x167ad6:0x244c86),0);
            if (objects.jog_image) djlink_gui_jog_sync(view->sync_requested);
            objects.sync_on = view->sync_requested;
        }
    }
    char value[96];
    if (view->last_error) snprintf(value, sizeof(value), "ERR 0x%X%s", (unsigned)view->last_error, view->busy ? " / WORKING" : "");
    else snprintf(value, sizeof(value), "%s", audio_state(view));
    if (view->seek_preview) {
        unsigned seconds = view->seek_frames / 48000;
        snprintf(value, sizeof(value), "SEEK %02u:%02u%s", seconds / 60, seconds % 60, view->busy ? " / WORKING" : "");
    }
    if (view->model.screen == DJLINK_UI_CUES && !view->seek_preview && !view->last_error) {
        char quantum[16];
        if (!view->setting_quantize) snprintf(quantum, sizeof(quantum), "OFF");
        else if (!view->audio.quantize_available) snprintf(quantum, sizeof(quantum), "--");
        else if (view->setting_quantize_divisor == 1) snprintf(quantum, sizeof(quantum), "1");
        else snprintf(quantum, sizeof(quantum), "1/%u", view->setting_quantize_divisor);
        snprintf(value, sizeof(value), "%s%sQ %s", audio_state(view), *audio_state(view) ? " / " : "", quantum);
    }
    if (view->model.screen == DJLINK_UI_BROWSER && view->model.category == DJLINK_UI_SETTINGS && !view->last_error)
        snprintf(value, sizeof(value), "%s", view->busy ? "WORKING" : view->audio.output_backend == 1 ? "ONBOARD" :
            view->audio.output_backend == 2 ? "EXTERNAL" : "NO OUTPUT");
    update_text(objects.status, value);
    if (view->model.screen == DJLINK_UI_USB) {
        update_text(objects.status, view->last_error ? "USB MODE ERROR - RETRY RETURN" : view->busy ? "PLEASE WAIT..." : "EJECT ON PC FIRST");
        return;
    }
    if (objects.volume) {
        snprintf(value, sizeof(value), "%u%%", view->setting_volume);
        update_text(objects.volume, value);
        snprintf(value, sizeof(value), "%u%%", view->setting_brightness);
        update_text(objects.brightness, value);
        for (unsigned index = 0; index < 2; index++)
            lv_obj_set_style_bg_color(objects.output_choices[index], lv_color_hex(view->audio.output_backend == index + 1 ? 0x315a68 : 0x263a4c), 0);
    }
    if (objects.save) update_text(lv_obj_get_child(objects.save, 0), view->settings_dirty ? "SAVE SETTINGS *" : "SETTINGS SAVED");
    if (objects.settings_content) {
        lv_obj_set_y(objects.settings_content, -(int)view->model.settings_scroll);
        lv_obj_set_y(objects.settings_scroll_thumb, 184 + (int)(82 * view->model.settings_scroll / 128));
        lv_obj_set_style_bg_color(objects.snap, lv_color_hex(view->setting_snap ? 0x315a68 : 0x263a4c), 0);
        lv_obj_set_style_bg_color(objects.snap_off, lv_color_hex(!view->setting_snap ? 0x315a68 : 0x263a4c), 0);
        for (unsigned index = 0; index < 4; index++)
            lv_obj_set_style_bg_color(objects.snap_units[index], lv_color_hex(view->setting_snap_divisor == (1u << index) ? 0x315a68 : 0x263a4c), 0);
    }
    if (objects.quantize) {
        lv_obj_set_style_bg_color(objects.quantize, lv_color_hex(view->setting_quantize ? 0x315a68 : 0x263a4c), 0);
        lv_obj_set_style_bg_color(objects.quantize_off, lv_color_hex(!view->setting_quantize ? 0x315a68 : 0x263a4c), 0);
        lv_obj_set_style_bg_color(objects.quantize, lv_color_hex(view->setting_quantize ? 0x315a68 : 0x263a4c), 0);
        for (unsigned index = 0; index < 4; index++)
            lv_obj_set_style_bg_color(objects.quantize_units[index], lv_color_hex(view->setting_quantize_divisor == (1u << index) ? 0x315a68 : 0x263a4c), 0);
    }
    if (preview_shape && preview_smooth != view->model.wave_scroll) {
        preview_smooth = view->model.wave_scroll;
        wave_composite_dirty=true;
        lv_obj_invalidate(preview_shape);
    }
    if (preview_missing) {
        bool valid = view->audio.preview_valid && view->audio.preview_count && view->audio.preview_count <= sizeof(preview_values);
        if (valid) lv_obj_add_flag(preview_missing, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(preview_missing, LV_OBJ_FLAG_HIDDEN);
        if (valid) {
            if (preview_count != view->audio.preview_count || memcmp(preview_values, view->audio.preview, sizeof(preview_values))) {
                preview_count = view->audio.preview_count;
                memcpy(preview_values, view->audio.preview, sizeof(preview_values));
                wave_composite_dirty=true;
                lv_obj_invalidate(preview_shape);
            }
            lv_obj_remove_flag(preview_shape, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(preview_shape, LV_OBJ_FLAG_HIDDEN);
    }
    if (grid_overlay) {
        uint8_t columns[DJLINK_UI_WAVE_CUE_WIDTH] = {0};
        if (view->model.wave_scroll && view->audio.ready && !view->audio.fault && !view->model.loading &&
            view->audio.beatgrid.valid && view->audio.beatgrid.count <= DJLINK_AUDIO_GRID_POINTS) {
            for (unsigned beat = 0; beat < view->audio.beatgrid.count; beat++) {
                unsigned x;
                if (!djlink_ui_wave_x(view->audio.beatgrid.frames[beat], view->audio.duration_frames,
                    view->model.wave_start, view->model.wave_end, objects.head_width, &x)) continue;
                uint8_t weight = view->audio.beatgrid.phases[beat] == 1 ? 2 : 1;
                if (columns[x] < weight) columns[x] = weight;
            }
        }
        if (memcmp(columns, grid_columns, sizeof(columns))) {
            memcpy(grid_columns, columns, sizeof(columns));
            wave_composite_dirty=true;
            if(!wave_composed) lv_obj_invalidate(grid_overlay);
        }
    }
    if (cue_overlay) {
        bool changed = false;
        bool valid = view->audio.ready && !view->audio.fault && !view->model.loading;
        for (unsigned marker = 0; marker < 9; marker++) {
            unsigned offset = 0;
            bool present = !marker || (view->audio.hotcue_mask & (1U << (marker - 1)));
            uint32_t position = marker ? view->audio.hotcue_positions[marker - 1] : view->cue_position;
            int16_t x = valid && present && djlink_ui_wave_x(position, view->audio.duration_frames,
                view->model.wave_start, view->model.wave_end, objects.head_width, &offset) ? (int16_t)offset : -1;
            if (cue_x[marker] != x) { cue_x[marker] = x; changed = true; }
        }
        if (changed) {
            update_cue_groups((int)objects.head_width);
            wave_composite_dirty=true;
            if(!wave_composed) lv_obj_invalidate(cue_overlay);
        }
    }
    if(wave_separator) lv_obj_set_style_bg_opa(wave_separator,wave_composed && view->audio.preview_valid?LV_OPA_TRANSP:LV_OPA_COVER,0);
    if(wave_composed && preview_shape && lv_obj_has_flag(preview_shape,LV_OBJ_FLAG_HIDDEN)) {
        if(grid_overlay) lv_obj_invalidate(grid_overlay);
        if(cue_overlay) lv_obj_invalidate(cue_overlay);
    }
    int next_head=-1;
    if (objects.head) {
        lv_obj_set_style_bg_opa(objects.head,wave_composed && view->audio.preview_valid?LV_OPA_TRANSP:LV_OPA_COVER,0);
        lv_obj_set_y(objects.head, view->audio.preview_valid ? DJLINK_UI_WAVE_TOP : 82);
        lv_obj_set_height(objects.head, view->audio.preview_valid ? 72 : 10);
        bool valid = view->audio.ready && (!view->busy || view->seek_preview || view->hotcue_committed) && view->audio.duration_frames;
        if (valid) {
            uint32_t position = view->seek_preview ? view->seek_frames : view->audio.position_frames;
            lv_obj_set_style_bg_color(objects.head, lv_color_hex(view->seek_preview ? 0xf9c55b : 0xedf4fa), 0);
            unsigned offset = 0;
            bool inside = djlink_ui_playhead_x(&view->model,position,view->audio.duration_frames,
                objects.head_width,view->seek_preview,&offset);
            lv_obj_set_x(objects.head, 24 + (int)offset);
            if(inside && view->audio.preview_valid) next_head=(int)offset;
            if (inside) lv_obj_remove_flag(objects.head, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(objects.head, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(objects.head, LV_OBJ_FLAG_HIDDEN);
    }
    uint32_t display_rate=view->display_rate_ppm?view->display_rate_ppm:
        view->audio.requested_rate_ppm?view->audio.requested_rate_ppm:view->audio.requested_rate*1000;
    if (!display_rate) display_rate=1000000;
    unsigned seconds = view->audio.position_frames / 48000, duration = view->audio.duration_frames / 48000;
    snprintf(value, sizeof(value), "%02u:%02u / %02u:%02u", seconds / 60, seconds % 60, duration / 60, duration % 60);
    update_text(objects.time, value);
    update_text(objects.footer_time, value);
    update_text(objects.playing, view->playing_title);
    update_text(objects.play, view->audio.paused ? "PLAY" : "PAUSE");
    unsigned bpm = view->audio.ready ? djlink_ui_bpm_x100_ppm(view->audio.native_bpm_x100,display_rate) : 0;
    if (bpm) snprintf(value, sizeof(value), "%u.%02u", bpm / 100, bpm % 100);
    else snprintf(value, sizeof(value), "--.--");
    update_text(objects.bpm, value);
    if (objects.tempo) {
        int rate = (int)((display_rate+500)/1000);
        if (!rate) rate = 1000;
        if (rate < 840) rate = 840;
        if (rate > 1160) rate = 1160;
        if (objects.tempo_rate != rate) {
            lv_obj_set_y(objects.thumb, 40 + (1160 - rate) * 252 / 320);
            objects.tempo_rate = rate;
        }
        snprintf(value, sizeof(value), "%+.2f%%",((double)display_rate-1000000)/10000);
        update_text(objects.tempo, value);

    }
    if(next_head!=wave_head) {wave_head=next_head;wave_composite_dirty=true;}
    if(preview_shape && wave_composed && wave_composite_dirty) lv_obj_invalidate(preview_shape);
    if (objects.jog_image)
        djlink_gui_jog_update(view->audio.ready && !view->audio.fault && !view->model.loading,
            djlink_ui_jog_angle(view->audio.position_frames));
    if (objects.jog_marker) {
        if (view->audio.ready && !view->audio.fault && !view->model.loading) {
            int angle = (int)djlink_ui_jog_angle(view->audio.position_frames);
            if (objects.jog_angle != angle) {
                int32_t sine = lv_trigo_sin((int16_t)angle);
                int32_t cosine = lv_trigo_sin((int16_t)(angle + 90));
                lv_point_t inner = {188 + sine * 138 / LV_TRIGO_SIN_MAX, 292 - cosine * 138 / LV_TRIGO_SIN_MAX};
                lv_point_t outer = {188 + sine * 158 / LV_TRIGO_SIN_MAX, 292 - cosine * 158 / LV_TRIGO_SIN_MAX};
                int left = (inner.x + outer.x) / 2 - 16, top = (inner.y + outer.y) / 2 - 16;
                objects.jog_inner = (lv_point_t){inner.x - left, inner.y - top};
                objects.jog_outer = (lv_point_t){outer.x - left, outer.y - top};
                objects.jog_angle = angle;
                lv_obj_set_pos(objects.jog_marker, left, top);
                lv_obj_invalidate(objects.jog_marker);
            }
            lv_obj_remove_flag(objects.jog_marker, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(objects.jog_marker, LV_OBJ_FLAG_HIDDEN);
    }
    if (objects.load) {
        update_text(objects.library, view->model.category == DJLINK_UI_PLAYLIST ? view->playlist_title :
            view->model.category == DJLINK_UI_SETTINGS ? "SETTINGS" : "LIBRARY");
        bool enabled = view->model.category == DJLINK_UI_SETTINGS ? !view->model.confirming : (view->model.category == DJLINK_UI_TRACKS ||
            (view->model.category == DJLINK_UI_PLAYLIST && view->model.playlist_tracks)) &&
            !view->busy && view->model.selected < view->model.total;
        lv_obj_set_style_bg_color(objects.load, lv_color_hex(enabled ? 0x805d31 : 0x36424b), 0);
        update_text(lv_obj_get_child(objects.load, 0), view->model.category == DJLINK_UI_SETTINGS ?
            (view->settings_dirty ? "SAVE *" : "SAVED") : view->busy ? "WAIT" : "LOAD");
        if (view->model.confirming) lv_obj_remove_flag(objects.modal, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(objects.modal, LV_OBJ_FLAG_HIDDEN);
        update_text(objects.modal_title, view->model.msc_confirming ? "Playback stops. Enter USB storage mode?" : view->selected_title);
        update_text(objects.modal_prompt, view->model.msc_confirming ? "ENTER USB STORAGE?" : "REPLACE PLAYING TRACK?");
        update_text(lv_obj_get_child(objects.modal_accept, 0), view->model.msc_confirming ? "ENTER" : "LOAD");
    }
    if (objects.scroll_rail) {
        djlink_ui_scroll_indicator_t indicator = djlink_ui_scroll_indicator(djlink_ui_browser_count(&view->model), view->model.scroll);
        if (indicator.visible) {
            lv_obj_set_height(objects.scroll_thumb, (int)indicator.height);
            lv_obj_set_y(objects.scroll_thumb, (int)indicator.top);
            lv_obj_remove_flag(objects.scroll_rail, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(objects.scroll_rail, LV_OBJ_FLAG_HIDDEN);
    }
    for (unsigned row = 0; row < 4; row++) {
        if (!objects.rows[row]) continue;
        bool playlist = view->model.category == DJLINK_UI_PLAYLIST;
        uint32_t track = playlist ? view->row_tracks[row] : view->model.scroll + row;
        bool is_track = playlist ? view->row_kinds[row] == 1 : track < view->model.total;
        update_text(objects.names[row], view->rows[row]);
        update_text(objects.markers[row], is_track && track == view->model.loaded && view->audio.ready ? ">" : "");
        if (is_track) djlink_ui_track_details(value, sizeof(value), view->row_bpm_x100[row], view->row_keys[row]);
        else snprintf(value, sizeof(value), "%s", view->row_kinds[row] == 2 ? "FOLDER" :
            view->row_kinds[row] == 3 ? "PLAYLIST" : view->row_kinds[row] == 4 ? "PARENT" :
            playlist && !view->model.playlist_total && !row ? "NO PLAYLISTS" :
            playlist && view->model.playlist_node && view->model.playlist_total == 1 && row == 1 ?
                (view->model.playlist_tracks ? "EMPTY PLAYLIST" : "EMPTY FOLDER") : "");
        update_text(objects.details[row], value);
        lv_obj_set_style_bg_color(objects.rows[row], lv_color_hex(is_track && track == view->model.selected ? 0x314c60 : 0x1b2c3b), 0);
    }
    for (unsigned slot = 0; slot < 6; slot++) {
        if (!objects.pads[slot]) continue;
        if (slot == 0) update_text(lv_obj_get_child(objects.cue_edit, 0), view->model.cue_edit ? "DONE" : "EDIT");
        if (view->model.cue_edit && (view->audio.hotcue_mask & (1U << slot)))
            lv_obj_remove_flag(objects.trash[slot], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(objects.trash[slot], LV_OBJ_FLAG_HIDDEN);
        unsigned position = view->audio.hotcue_positions[slot] / 4800;
        bool present = (view->audio.hotcue_mask & (1U << slot)) != 0;
        bool prepared = (view->audio.hotcue_ready_mask & (1U << slot)) != 0;
        if(present && !prepared && !view->model.cue_edit) snprintf(value,sizeof(value),"%c  WAIT",'A'+slot);
        else if (present) snprintf(value, sizeof(value), "%c  %02u:%02u.%u", 'A' + slot, position / 600, position / 10 % 60, position % 10);
        else snprintf(value, sizeof(value), "%c  EMPTY", 'A' + slot);
        update_text(lv_obj_get_child(objects.pads[slot], 0), value);
        uint32_t color = present ? (view->model.cue_edit ? 0x803b40 : prepared ? 0x805d31 : 0x5a4a37) : 0x304253;
        if (objects.pad_colors[slot] != color) {
            lv_obj_set_style_bg_color(objects.pads[slot], lv_color_hex(color), 0);
            objects.pad_colors[slot] = color;
        }
    }
}
