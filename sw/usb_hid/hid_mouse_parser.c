/*
    Generic USB HID mouse report-descriptor parser for PicoGUS

    Copyright (c) 2026 PicoGUS contributors

    See hid_mouse_parser.h for an overview and license.
*/

#include "hid_mouse_parser.h"

// ----------------------------------------------------------------------------
// HID item / usage constants

// Short-item prefix: bits[1:0]=size code, bits[3:2]=type, bits[7:4]=tag
#define HID_ITEM_TYPE_MAIN      0
#define HID_ITEM_TYPE_GLOBAL    1
#define HID_ITEM_TYPE_LOCAL     2

// Main item tags
#define HID_MAIN_INPUT          0x8
#define HID_MAIN_OUTPUT         0x9
#define HID_MAIN_FEATURE        0xB
#define HID_MAIN_COLLECTION     0xA
#define HID_MAIN_END_COLLECTION 0xC

// Global item tags
#define HID_GLOBAL_USAGE_PAGE   0x0
#define HID_GLOBAL_LOGICAL_MIN  0x1
#define HID_GLOBAL_LOGICAL_MAX  0x2
#define HID_GLOBAL_REPORT_SIZE  0x7
#define HID_GLOBAL_REPORT_ID    0x8
#define HID_GLOBAL_REPORT_COUNT 0x9
#define HID_GLOBAL_PUSH         0xA
#define HID_GLOBAL_POP          0xB

// Local item tags
#define HID_LOCAL_USAGE         0x0
#define HID_LOCAL_USAGE_MIN     0x1
#define HID_LOCAL_USAGE_MAX     0x2

// Input main-item data flags
#define HID_INPUT_CONSTANT      0x01
#define HID_INPUT_VARIABLE      0x02
#define HID_INPUT_RELATIVE      0x04

// Usage pages of interest
#define HID_UP_GENERIC_DESKTOP  0x01
#define HID_UP_BUTTON           0x09
#define HID_UP_CONSUMER         0x0C

// Generic Desktop usages
#define HID_GD_X                0x30
#define HID_GD_Y                0x31
#define HID_GD_WHEEL            0x38

// Consumer usage
#define HID_CONSUMER_AC_PAN     0x0238

// ----------------------------------------------------------------------------
// Bounded working limits (no dynamic allocation; runs in USB callback context)

#define MAX_LAYOUTS     8   // distinct mouse report IDs tracked while parsing
#define MAX_USAGES      16  // local usages buffered per main item
#define MAX_TRACKED_IDS 8   // input bit-cursors tracked per report ID
#define GLOBAL_STACK    4   // Push/Pop depth

typedef struct {
    uint16_t usage_page;
    int32_t  logical_min;
    int32_t  logical_max;
    uint16_t report_size;
    uint16_t report_count;
    uint8_t  report_id;     // 0 == none
} hid_global_state_t;

typedef struct {
    uint8_t  report_id;
    uint16_t cursor;        // running input-report bit offset for this report ID
} id_cursor_t;

typedef struct {
    // provisional layouts (kept for any report ID that shows mouse-ish fields,
    // pruned to those with relative X+Y at the end)
    hid_mouse_layout_t layouts[MAX_LAYOUTS];
    bool               xy_relative[MAX_LAYOUTS];
    uint8_t            layout_count;

    // per-report-ID input bit cursors
    id_cursor_t        cursors[MAX_TRACKED_IDS];
    uint8_t            cursor_count;
} parser_ctx_t;

// ----------------------------------------------------------------------------
// Helpers

static hid_mouse_layout_t* ctx_layout(parser_ctx_t* ctx, uint8_t report_id) {
    for (uint8_t i = 0; i < ctx->layout_count; i++) {
        if (ctx->layouts[i].report_id == report_id) return &ctx->layouts[i];
    }
    if (ctx->layout_count >= MAX_LAYOUTS) return 0;
    hid_mouse_layout_t* l = &ctx->layouts[ctx->layout_count];
    *l = (hid_mouse_layout_t){0};
    l->report_id = report_id;
    ctx->xy_relative[ctx->layout_count] = false;
    ctx->layout_count++;
    return l;
}

static bool* ctx_xy_relative_flag(parser_ctx_t* ctx, hid_mouse_layout_t* l) {
    return &ctx->xy_relative[l - ctx->layouts];
}

static uint16_t* ctx_cursor(parser_ctx_t* ctx, uint8_t report_id) {
    for (uint8_t i = 0; i < ctx->cursor_count; i++) {
        if (ctx->cursors[i].report_id == report_id) return &ctx->cursors[i].cursor;
    }
    if (ctx->cursor_count >= MAX_TRACKED_IDS) {
        // out of slots: reuse slot 0 (degrades gracefully on pathological descriptors)
        return &ctx->cursors[0].cursor;
    }
    ctx->cursors[ctx->cursor_count].report_id = report_id;
    ctx->cursors[ctx->cursor_count].cursor = 0;
    return &ctx->cursors[ctx->cursor_count++].cursor;
}

static void record_field(hid_mouse_field_t* f, uint16_t offset, uint16_t size, bool is_signed) {
    if (f->present) return;  // keep first occurrence
    f->present = true;
    f->is_signed = is_signed;
    f->bit_offset = offset;
    f->bit_size = size;
}

// ----------------------------------------------------------------------------
// Main item (Input) handling

static void process_input(parser_ctx_t* ctx,
                          const hid_global_state_t* g,
                          uint8_t input_flags,
                          const uint32_t* usages, uint8_t usage_count,
                          bool have_range, uint32_t usage_min, uint32_t usage_max) {
    uint16_t* cursor = ctx_cursor(ctx, g->report_id);
    uint16_t start = *cursor;
    uint32_t total_bits = (uint32_t)g->report_size * g->report_count;

    // Constant (padding) fields occupy space but carry no usage.
    if (input_flags & HID_INPUT_CONSTANT) {
        *cursor = start + (uint16_t)total_bits;
        return;
    }
    // Array items (e.g. keyboard keycodes) are not mouse axes; skip but advance.
    if (!(input_flags & HID_INPUT_VARIABLE)) {
        *cursor = start + (uint16_t)total_bits;
        return;
    }

    const bool relative = (input_flags & HID_INPUT_RELATIVE) != 0;
    const bool is_signed = (g->logical_min < 0);

    for (uint16_t i = 0; i < g->report_count; i++) {
        uint16_t field_off = start + (uint16_t)(i * g->report_size);

        // Resolve this field's (usage page, usage).
        uint16_t pg;
        uint32_t use;
        if (usage_count > 0) {
            uint32_t u = (i < usage_count) ? usages[i] : usages[usage_count - 1];
            pg  = (uint16_t)(u >> 16);
            use = u & 0xFFFF;
        } else if (have_range) {
            uint32_t u = usage_min + i;
            if (u > usage_max) u = usage_max;
            pg  = (uint16_t)(u >> 16);
            use = u & 0xFFFF;
        } else {
            pg = g->usage_page;
            use = 0;
        }
        if (pg == 0) pg = g->usage_page;  // page-relative usage stored without page

        if (pg == HID_UP_GENERIC_DESKTOP) {
            if (use == HID_GD_X || use == HID_GD_Y) {
                hid_mouse_layout_t* l = ctx_layout(ctx, g->report_id);
                if (l) {
                    record_field(use == HID_GD_X ? &l->x : &l->y,
                                 field_off, g->report_size, is_signed);
                    if (relative) *ctx_xy_relative_flag(ctx, l) = true;
                }
            } else if (use == HID_GD_WHEEL) {
                hid_mouse_layout_t* l = ctx_layout(ctx, g->report_id);
                if (l) record_field(&l->wheel, field_off, g->report_size, is_signed);
            }
        } else if (pg == HID_UP_CONSUMER && use == (HID_CONSUMER_AC_PAN & 0xFFFF)) {
            hid_mouse_layout_t* l = ctx_layout(ctx, g->report_id);
            if (l) record_field(&l->pan, field_off, g->report_size, is_signed);
        } else if (pg == HID_UP_BUTTON && use >= 1) {
            hid_mouse_layout_t* l = ctx_layout(ctx, g->report_id);
            if (l) {
                if (!l->buttons.present) {
                    l->buttons.present = true;
                    l->buttons.is_signed = false;
                    l->buttons.bit_offset = field_off;
                    l->buttons.bit_size = 1;
                } else {
                    // extend the contiguous button block (cap width to 8 bits)
                    uint16_t span = (field_off + 1) - l->buttons.bit_offset;
                    if (span <= 8 && (field_off + 1) > (l->buttons.bit_offset + l->buttons.bit_size)) {
                        l->buttons.bit_size = span;
                    }
                }
            }
        }
    }

    *cursor = start + (uint16_t)total_bits;
}

// ----------------------------------------------------------------------------
// Descriptor walk

uint8_t hidmouse_parse(const uint8_t* desc, uint16_t desc_len,
                       hid_mouse_layout_t* out, uint8_t max) {
    if (!desc || desc_len == 0 || !out || max == 0) return 0;

    parser_ctx_t ctx = {0};

    hid_global_state_t g = {0};
    hid_global_state_t gstack[GLOBAL_STACK];
    uint8_t gstack_depth = 0;

    uint32_t usages[MAX_USAGES];
    uint8_t  usage_count = 0;
    bool     have_range = false;
    uint32_t usage_min = 0, usage_max = 0;

    const uint8_t* p = desc;
    const uint8_t* end = desc + desc_len;

    while (p < end) {
        uint8_t prefix = *p++;

        // Long item: 0xFE, data-size byte, tag byte, then data. Skip entirely.
        if (prefix == 0xFE) {
            if (p >= end) break;
            uint8_t data_size = *p++;
            if (p >= end) break;
            p++;                      // tag
            p += data_size;           // data
            continue;
        }

        uint8_t size_code = prefix & 0x03;
        uint8_t item_size = (size_code == 3) ? 4 : size_code;
        uint8_t item_type = (prefix >> 2) & 0x03;
        uint8_t item_tag  = (prefix >> 4) & 0x0F;

        // Gather little-endian data payload.
        uint32_t udata = 0;
        for (uint8_t i = 0; i < item_size && p < end; i++) {
            udata |= ((uint32_t)(*p++)) << (8 * i);
        }
        // Sign-extended view (for logical min/max which may be negative).
        int32_t sdata = (int32_t)udata;
        if (item_size > 0 && item_size < 4) {
            uint32_t sign_bit = 1u << (item_size * 8 - 1);
            if (udata & sign_bit) sdata = (int32_t)(udata | (0xFFFFFFFFu << (item_size * 8)));
        }

        switch (item_type) {
        case HID_ITEM_TYPE_GLOBAL:
            switch (item_tag) {
            case HID_GLOBAL_USAGE_PAGE:   g.usage_page = (uint16_t)udata; break;
            case HID_GLOBAL_LOGICAL_MIN:  g.logical_min = sdata; break;
            case HID_GLOBAL_LOGICAL_MAX:  g.logical_max = sdata; break;
            case HID_GLOBAL_REPORT_SIZE:  g.report_size = (uint16_t)udata; break;
            case HID_GLOBAL_REPORT_ID:    g.report_id = (uint8_t)udata; break;
            case HID_GLOBAL_REPORT_COUNT: g.report_count = (uint16_t)udata; break;
            case HID_GLOBAL_PUSH:
                if (gstack_depth < GLOBAL_STACK) gstack[gstack_depth++] = g;
                break;
            case HID_GLOBAL_POP:
                if (gstack_depth > 0) g = gstack[--gstack_depth];
                break;
            default: break;
            }
            break;

        case HID_ITEM_TYPE_LOCAL:
            switch (item_tag) {
            case HID_LOCAL_USAGE:
                if (usage_count < MAX_USAGES) {
                    // 4-byte usage carries page in the high word; otherwise it is
                    // relative to the current usage page (page resolved at use).
                    uint32_t u = (item_size == 4) ? udata : (udata & 0xFFFF);
                    usages[usage_count++] = u;
                }
                break;
            case HID_LOCAL_USAGE_MIN:
                usage_min = (item_size == 4) ? udata : (udata & 0xFFFF);
                have_range = true;
                break;
            case HID_LOCAL_USAGE_MAX:
                usage_max = (item_size == 4) ? udata : (udata & 0xFFFF);
                have_range = true;
                break;
            default: break;
            }
            break;

        case HID_ITEM_TYPE_MAIN:
            if (item_tag == HID_MAIN_INPUT) {
                process_input(&ctx, &g, (uint8_t)udata,
                              usages, usage_count,
                              have_range, usage_min, usage_max);
            }
            // All main items reset local-item state.
            usage_count = 0;
            have_range = false;
            usage_min = usage_max = 0;
            break;

        default:
            break;
        }
    }

    // Keep only layouts that look like a real mouse: relative X and Y present.
    uint8_t n = 0;
    for (uint8_t i = 0; i < ctx.layout_count && n < max; i++) {
        hid_mouse_layout_t* l = &ctx.layouts[i];
        if (l->x.present && l->y.present && ctx.xy_relative[i]) {
            l->valid = true;
            out[n++] = *l;
        }
    }
    return n;
}

// ----------------------------------------------------------------------------
// Field extraction

int32_t hidmouse_extract(const uint8_t* payload, uint16_t len,
                         const hid_mouse_field_t* field) {
    if (!payload || !field || !field->present || field->bit_size == 0) return 0;

    uint16_t nbits = field->bit_size;
    if (nbits > 32) nbits = 32;

    uint32_t val = 0;
    for (uint16_t i = 0; i < nbits; i++) {
        uint16_t bitpos = field->bit_offset + i;
        uint16_t byteidx = bitpos >> 3;
        if (byteidx >= len) break;
        uint8_t bit = (payload[byteidx] >> (bitpos & 7)) & 1u;
        val |= ((uint32_t)bit) << i;
    }

    if (field->is_signed && nbits < 32) {
        uint32_t sign_bit = 1u << (nbits - 1);
        if (val & sign_bit) val |= (0xFFFFFFFFu << nbits);
    }
    return (int32_t)val;
}
