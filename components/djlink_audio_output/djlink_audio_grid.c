#include "djlink_audio_grid.h"

#include "djlink_audio_hotcue.h"
#include "rekordbox_anlz.h"

static bool jump_frame(const struct anlz_metadata *metadata, unsigned index,
    unsigned rate, unsigned metadata_frames, uint32_t *frame)
{
    return djlink_audio_hotcue_import_position(metadata->beats[index].time_ms,
        rate,metadata_frames,UINT32_MAX,frame);
}

// Find an adjacent distinct frame, ignoring duplicate PQTZ entries.
static bool jump_neighbor(const struct anlz_metadata *metadata, unsigned index, int direction,
    unsigned rate, unsigned metadata_frames, unsigned *neighbor, uint32_t *frame)
{
    uint32_t origin;
    if (!jump_frame(metadata,index,rate,metadata_frames,&origin)) return false;
    while (direction<0 ? index>0 : index+1<metadata->beat_count) {
        if (direction<0) --index; else ++index;
        if (!jump_frame(metadata,index,rate,metadata_frames,frame)) return false;
        if (*frame!=origin) { *neighbor=index;return true; }
    }
    return false;
}

bool djlink_audio_grid_jump(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position, int direction, uint32_t *target)
{
    if (!target) return false;
    *target=position;
    if (!metadata || !ordered || !metadata->beats || !metadata->beat_count || !duration || position>=duration ||
        (direction!=-1 && direction!=1) || (rate!=44100 && rate!=48000) || metadata_frames>1) return false;
    unsigned lower=0,upper=metadata->beat_count;
    while (lower<upper) {
        unsigned middle=lower+(upper-lower)/2;uint32_t frame;
        if (!jump_frame(metadata,middle,rate,metadata_frames,&frame)) return false;
        if (frame<=position) lower=middle+1; else upper=middle;
    }
    if (!lower) return false;
    unsigned left_index=lower-1,neighbor;
    uint32_t left,right,destination_left,destination_right;
    if (!jump_frame(metadata,left_index,rate,metadata_frames,&left)) return false;
    if (position==left) {
        if (!jump_neighbor(metadata,left_index,direction,rate,metadata_frames,&neighbor,&destination_left) ||
            destination_left>=duration) return false;
        *target=destination_left;return true;
    }
    if (lower>=metadata->beat_count || !jump_frame(metadata,lower,rate,metadata_frames,&right) || right<=left) return false;
    if (direction<0) {
        if (!jump_neighbor(metadata,left_index,-1,rate,metadata_frames,&neighbor,&destination_left)) return false;
        destination_right=left;
    } else {
        destination_left=right;
        if (!jump_neighbor(metadata,lower,1,rate,metadata_frames,&neighbor,&destination_right)) return false;
    }
    // Retain fractional beat phase even across a tempo change. Round only once to a source frame.
    uint64_t result=destination_left+((uint64_t)(position-left)*(destination_right-destination_left)+
        (right-left)/2)/(right-left);
    if (result>=duration) return false;
    *target=(uint32_t)result;return true;
}

static bool quantize(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position,
    unsigned divisor, uint32_t *target, bool future)
{
    if (!target) return false;
    *target = position;
    if (!metadata || !ordered || !metadata->beats || metadata->beat_count < 2 ||
        metadata->beats[0].time_ms >= metadata->beats[metadata->beat_count - 1].time_ms ||
        !duration || position >= duration || (divisor != 1 && divisor != 2 && divisor != 4 && divisor != 8) ||
        (rate != 44100 && rate != 48000) || metadata_frames > 1) return false;
    uint32_t first_frame, last_frame;
    if (!djlink_audio_hotcue_import_position(metadata->beats[0].time_ms, rate, metadata_frames, UINT32_MAX, &first_frame) ||
        !djlink_audio_hotcue_import_position(metadata->beats[metadata->beat_count - 1].time_ms, rate, metadata_frames, UINT32_MAX, &last_frame) ||
        last_frame <= first_frame) return false;
    unsigned lower = 0, limit = metadata->beat_count;
    while (lower < limit) {
        unsigned middle = lower + (limit - lower) / 2;
        uint32_t frame;
        if (djlink_audio_hotcue_import_position(metadata->beats[middle].time_ms, rate,
            metadata_frames, UINT32_MAX, &frame) && frame <= position) lower = middle + 1;
        else limit = middle;
    }
    uint32_t left = 0, right = 0;
    bool has_left = lower && djlink_audio_hotcue_import_position(metadata->beats[lower - 1].time_ms,
        rate, metadata_frames, UINT32_MAX, &left);
    bool has_right = lower < metadata->beat_count && djlink_audio_hotcue_import_position(metadata->beats[lower].time_ms,
        rate, metadata_frames, UINT32_MAX, &right);
    uint64_t best_distance = UINT64_MAX;
    unsigned points = has_left && has_right && right > left ? divisor : 0;
    for (unsigned point = 0; point <= points; point++) {
        uint64_t candidate = points ? left + ((uint64_t)(right - left) * point + divisor / 2) / divisor :
            has_left ? left : has_right ? right : duration;
        if (candidate >= duration || (future && candidate < position)) continue;
        uint64_t distance = candidate > position ? candidate - position : position - candidate;
        if (distance < best_distance) { best_distance = distance; *target = (uint32_t)candidate; }
    }
    return best_distance != UINT64_MAX;
}

bool djlink_audio_grid_quantize(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position,
    unsigned divisor, uint32_t *target)
{
    return quantize(metadata, ordered, rate, metadata_frames, duration, position, divisor, target, false);
}

bool djlink_audio_grid_after(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position,
    unsigned divisor, uint32_t *target)
{
    return quantize(metadata, ordered, rate, metadata_frames, duration, position, divisor, target, true);
}

bool djlink_audio_grid_window(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t first, uint32_t last,
    djlink_audio_grid_t *grid)
{
    if (!grid) return false;
    *grid = (djlink_audio_grid_t){0};
    if (!metadata || !ordered || !metadata->beats || !metadata->beat_count || !duration ||
        first > last || last >= duration || (rate != 44100 && rate != 48000) || metadata_frames > 1) return false;
    unsigned lower = 0, limit = metadata->beat_count;
    while (lower < limit) {
        unsigned middle = lower + (limit - lower) / 2;
        uint32_t frame;
        bool converted = djlink_audio_hotcue_import_position(metadata->beats[middle].time_ms,
            rate, metadata_frames, UINT32_MAX, &frame);
        if (converted && frame < first) lower = middle + 1;
        else limit = middle;
    }
    for (unsigned index = lower; index < metadata->beat_count; index++) {
        uint32_t frame;
        if (!djlink_audio_hotcue_import_position(metadata->beats[index].time_ms,
            rate, metadata_frames, duration, &frame) || frame > last) break;
        if (grid->count == DJLINK_AUDIO_GRID_POINTS) {
            *grid = (djlink_audio_grid_t){0};
            return false;
        }
        grid->frames[grid->count] = frame;
        unsigned phase = metadata->beats[index].beat_phase;
        grid->phases[grid->count++] = phase >= 1 && phase <= 4 ? (uint8_t)phase : 0;
    }
    grid->valid = true;
    return true;
}
