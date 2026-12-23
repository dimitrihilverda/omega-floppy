// HID report-descriptor parser: turns a report map into a flat list of input
// fields (one per element) and reads field values out of raw reports.
// Shared by the USB host and the BLE host. Pure C, no allocation.
#ifndef AMIHID_HID_REPORT_H
#define AMIHID_HID_REPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HID_MAX_FIELDS 96

typedef enum {
  HID_KIND_NONE = 0,
  HID_KIND_MOUSE,     // top-level collection usage Generic Desktop / Mouse
  HID_KIND_JOYSTICK,  // Joystick, Gamepad or Multi-axis controller
  HID_KIND_KEYBOARD,  // Keyboard or Keypad
  HID_KIND_OTHER
} hid_kind_t;

enum { HID_FLAG_CONSTANT = 1, HID_FLAG_VARIABLE = 2, HID_FLAG_RELATIVE = 4 };

typedef struct {
  uint8_t  report_id;     // 0 when the descriptor uses no report IDs
  uint16_t usage_page;
  uint16_t usage;
  uint16_t bit_offset;    // in the report data AFTER the report-ID byte
  uint8_t  bit_size;
  int32_t  logical_min;
  int32_t  logical_max;
  uint8_t  flags;         // HID_FLAG_* from the Input item
  hid_kind_t kind;        // kind of the enclosing top-level collection
} hid_field_t;

typedef struct {
  hid_field_t fields[HID_MAX_FIELDS];
  uint8_t field_count;
  bool has_report_ids;
} hid_map_t;

// Parses desc into map. Returns the number of fields (>= 0), or -1 when an item
// runs past len; fields parsed before that point stay valid. Only variable
// Input items produce fields; constants and arrays just advance the bit offset.
int hid_parse(const uint8_t *desc, size_t len, hid_map_t *map);

// First field matching (report_id, usage_page, usage), or NULL.
const hid_field_t *hid_find(const hid_map_t *map, uint8_t report_id, uint16_t usage_page, uint16_t usage);

// Value of one field from report data (LSB-first bits). Sign-extended over
// bit_size when logical_min < 0. Returns 0 when f is NULL or does not fit in len.
int32_t hid_field_value(const hid_field_t *f, const uint8_t *data, size_t len);

// Kind of the first field carrying report_id, HID_KIND_NONE when there is none.
hid_kind_t hid_report_kind(const hid_map_t *map, uint8_t report_id);

// MOUSE if any mouse field exists, else JOYSTICK if any, else NONE.
hid_kind_t hid_map_kind(const hid_map_t *map);

#ifdef __cplusplus
}
#endif

#endif
