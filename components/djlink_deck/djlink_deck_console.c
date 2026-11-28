#include <string.h>
#include "djlink_deck.h"

bool djlink_deck_parse_line(const char *line, size_t length, uint32_t sender,
                            djlink_deck_request_t *request, bool *status)
{
    if (line == NULL || request == NULL || status == NULL || length == 0 || length > 80 || sender < 1 || sender > 2) { return false; }
    if (line[length - 1] == '\r') { --length; }
    char text[81];
    for (size_t index = 0; index < length; ++index) {
        if (line[index] < 32 || line[index] > 126) { return false; }
        text[index] = line[index];
    }
    text[length] = 0;
    djlink_deck_request_t parsed = {.target = sender};
    bool query = false;
    if (strcmp(text, "deck status") == 0) { query = true; }
    else if (strcmp(text, "deck play") == 0) { parsed.opcode = DJLINK_DECK_PLAY; }
    else if (strcmp(text, "deck pause") == 0) { parsed.opcode = DJLINK_DECK_PAUSE; }
    else if (strcmp(text, "deck cue set") == 0) { parsed.opcode = DJLINK_DECK_CUE_SET; }
    else if (strcmp(text, "deck cue goto") == 0) { parsed.opcode = DJLINK_DECK_CUE_GOTO; }
    else if (strcmp(text, "deck quantize on") == 0) { parsed.opcode = DJLINK_DECK_QUANTIZE; parsed.argument = 1; }
    else if (strcmp(text, "deck quantize off") == 0) { parsed.opcode = DJLINK_DECK_QUANTIZE; }
    else if (strcmp(text, "deck master 1") == 0 || strcmp(text, "deck master 2") == 0) {
        parsed.opcode = DJLINK_DECK_MASTER; parsed.target = 0; parsed.argument = (uint64_t)(text[12] - '0');
    } else if (strncmp(text, "deck tempo ", 11) == 0) {
        uint32_t whole = 0, fraction = 0; unsigned whole_digits = 0, fractional_digits = 0;
        size_t index = 11;
        while (text[index] >= '0' && text[index] <= '9') {
            if (++whole_digits > 3) { return false; }
            whole = whole * 10 + (uint32_t)(text[index++] - '0');
        }
        if (text[index] == '.') {
            ++index;
            while (text[index] >= '0' && text[index] <= '9') {
                if (++fractional_digits > 3) { return false; }
                fraction = fraction * 10 + (uint32_t)(text[index++] - '0');
            }
            if (fractional_digits == 0) { return false; }
        }
        if (whole_digits == 0 || text[index] != 0) { return false; }
        while (fractional_digits++ < 3) { fraction *= 10; }
        uint32_t bpm = whole * 1000 + fraction;
        if (bpm < DJLINK_DECK_MIN_BPM || bpm > DJLINK_DECK_MAX_BPM) { return false; }
        parsed.opcode = DJLINK_DECK_TEMPO; parsed.target = 0; parsed.argument = bpm;
    } else { return false; }
    *request = parsed; *status = query;
    return true;
}
