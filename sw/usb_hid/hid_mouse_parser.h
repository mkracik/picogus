/*
    Generic USB HID mouse report-descriptor parser for PicoGUS

    Copyright (c) 2026 PicoGUS contributors

    Parses a raw HID report descriptor and builds, per report ID, a field map
    describing where the X / Y / wheel / horizontal-wheel / button fields live
    (bit offset, bit width, sign). This lets the firmware decode reports from
    arbitrary modern USB mice - including ones behind wireless receivers such as
    the Logitech Lightspeed dongle, which use report IDs and wide (12/16-bit)
    motion deltas - instead of assuming the fixed USB boot-protocol layout.

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.
*/

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// A single field located within a HID input report.
typedef struct {
    bool     present;       // field was found in the descriptor
    bool     is_signed;     // logical minimum < 0 (relative axes are signed)
    uint16_t bit_offset;    // bit offset from the start of the report payload
                            // (payload = report bytes *after* the report-ID byte
                            //  when report_id != 0)
    uint16_t bit_size;      // field width in bits
} hid_mouse_field_t;

// Decoded layout for one mouse input report (identified by report_id).
typedef struct {
    bool              valid;      // X and Y relative axes were found
    uint8_t           report_id;  // 0 = reports carry no report-ID prefix
    hid_mouse_field_t x;
    hid_mouse_field_t y;
    hid_mouse_field_t wheel;      // vertical wheel (Generic Desktop, usage 0x38)
    hid_mouse_field_t pan;        // horizontal wheel (Consumer, AC Pan 0x0238)
    hid_mouse_field_t buttons;    // contiguous button block (bit_size capped to 8)
} hid_mouse_layout_t;

// Parse a raw HID report descriptor.
//   desc/desc_len : the descriptor bytes (as handed to tuh_hid_mount_cb)
//   out/max       : caller-provided array receiving up to `max` mouse layouts
// Returns the number of valid mouse layouts written (0 if the device is not a
// mouse or the descriptor could not be parsed). Each returned layout has
// valid == true and at least relative X and Y fields populated.
uint8_t hidmouse_parse(const uint8_t* desc, uint16_t desc_len,
                       hid_mouse_layout_t* out, uint8_t max);

// Extract a field from a received report payload.
//   payload/len : report bytes *after* any report-ID prefix has been stripped
// Returns 0 if the field is absent or runs past the payload. Signed fields are
// sign-extended.
int32_t hidmouse_extract(const uint8_t* payload, uint16_t len,
                         const hid_mouse_field_t* field);

#ifdef __cplusplus
}
#endif
