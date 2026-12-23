#include "hid_report.h"
#include <string.h>

#define MAX_LOCAL_USAGES 32
#define MAX_REPORT_IDS   16

// Bit position bookkeeping per report ID, so interleaved IDs stay correct.
typedef struct { uint8_t id; uint16_t bits; } report_bits_t;

typedef struct {
  // globals
  uint16_t usage_page;
  int32_t  logical_min, logical_max;
  uint8_t  report_size, report_count, report_id;
  // locals (cleared after every Main item)
  uint32_t usages[MAX_LOCAL_USAGES];  // (page << 16) | usage; page 0 = use the global page
  uint8_t  usage_count;
  uint32_t usage_min, usage_max;
  bool     has_usage_range;
  // collection tracking
  uint8_t    depth;
  hid_kind_t top_kind;
  report_bits_t bits[MAX_REPORT_IDS];
  uint8_t  bits_count;
} parser_t;

static uint16_t *bits_for(parser_t *p, uint8_t id) {
  for (uint8_t i = 0; i < p->bits_count; i++)
    if (p->bits[i].id == id) return &p->bits[i].bits;
  if (p->bits_count < MAX_REPORT_IDS) {
    p->bits[p->bits_count].id = id;
    p->bits[p->bits_count].bits = 0;
    return &p->bits[p->bits_count++].bits;
  }
  return &p->bits[MAX_REPORT_IDS - 1].bits;  // table full: share the last slot
}

static hid_kind_t kind_from_usage(uint16_t page, uint16_t usage) {
  if (page != 0x01) return HID_KIND_OTHER;
  switch (usage) {
    case 0x02: return HID_KIND_MOUSE;
    case 0x04: case 0x05: case 0x08: return HID_KIND_JOYSTICK;
    case 0x06: case 0x07: return HID_KIND_KEYBOARD;
    default: return HID_KIND_OTHER;
  }
}

static void clear_locals(parser_t *p) {
  p->usage_count = 0;
  p->has_usage_range = false;
}

static void handle_input(parser_t *p, hid_map_t *map, uint32_t flags) {
  uint16_t *bits = bits_for(p, p->report_id);
  if ((flags & HID_FLAG_CONSTANT) || !(flags & HID_FLAG_VARIABLE)) {
    *bits = (uint16_t)(*bits + p->report_size * p->report_count);  // padding or array: no fields
    return;
  }
  for (uint8_t n = 0; n < p->report_count; n++) {
    uint32_t u = 0;
    if (p->usage_count) {
      u = p->usages[n < p->usage_count ? n : p->usage_count - 1];
    } else if (p->has_usage_range) {
      u = p->usage_min + n;
      if (u > p->usage_max) u = p->usage_max;
    }
    if (map->field_count < HID_MAX_FIELDS) {
      hid_field_t *f = &map->fields[map->field_count++];
      f->report_id = p->report_id;
      f->usage_page = (u >> 16) ? (uint16_t)(u >> 16) : p->usage_page;
      f->usage = (uint16_t)u;
      f->bit_offset = *bits;
      f->bit_size = p->report_size;
      f->logical_min = p->logical_min;
      f->logical_max = p->logical_max;
      f->flags = (uint8_t)(flags & (HID_FLAG_CONSTANT | HID_FLAG_VARIABLE | HID_FLAG_RELATIVE));
      f->kind = p->top_kind;
    }
    *bits = (uint16_t)(*bits + p->report_size);
  }
}

int hid_parse(const uint8_t *desc, size_t len, hid_map_t *map) {
  parser_t p;
  memset(map, 0, sizeof *map);
  memset(&p, 0, sizeof p);
  p.top_kind = HID_KIND_NONE;

  size_t i = 0;
  while (i < len) {
    uint8_t prefix = desc[i++];
    if (prefix == 0xFE) {  // long item: skip by its length byte
      if (i + 2 > len) return -1;
      i += 2u + desc[i];
      if (i > len) return -1;
      continue;
    }
    uint8_t dsize = prefix & 3;
    if (dsize == 3) dsize = 4;
    uint8_t type = (prefix >> 2) & 3;
    uint8_t tag = prefix >> 4;
    if (i + dsize > len) return -1;
    uint32_t udata = 0;
    for (uint8_t k = 0; k < dsize; k++) udata |= (uint32_t)desc[i + k] << (8 * k);
    int32_t sdata = 0;
    switch (dsize) {
      case 1: sdata = (int8_t)udata; break;
      case 2: sdata = (int16_t)udata; break;
      case 4: sdata = (int32_t)udata; break;
      default: break;
    }
    i += dsize;

    switch (type) {
      case 0:  // Main
        switch (tag) {
          case 0x8: handle_input(&p, map, udata); break;
          case 0xA:
            if (p.depth == 0) {
              uint32_t u = p.usage_count ? p.usages[p.usage_count - 1] : 0;
              uint16_t page = (u >> 16) ? (uint16_t)(u >> 16) : p.usage_page;
              p.top_kind = kind_from_usage(page, (uint16_t)u);
            }
            p.depth++;
            break;
          case 0xC:
            if (p.depth) p.depth--;
            if (p.depth == 0) p.top_kind = HID_KIND_NONE;
            break;
          default: break;  // Output / Feature consume no input bits
        }
        clear_locals(&p);
        break;
      case 1:  // Global
        switch (tag) {
          case 0x0: p.usage_page = (uint16_t)udata; break;
          case 0x1: p.logical_min = sdata; break;
          case 0x2:
            // "25 FF" with a non-negative minimum means 255, not -1 (common in descriptors).
            p.logical_max = (sdata < 0 && p.logical_min >= 0) ? (int32_t)udata : sdata;
            break;
          case 0x7: p.report_size = (uint8_t)udata; break;
          case 0x8: p.report_id = (uint8_t)udata; map->has_report_ids = true; break;
          case 0x9: p.report_count = (uint8_t)udata; break;
          default: break;  // physical min/max, unit, push/pop: ignored
        }
        break;
      case 2:  // Local
        switch (tag) {
          case 0x0:
            if (p.usage_count < MAX_LOCAL_USAGES) p.usages[p.usage_count++] = udata;
            break;
          case 0x1: p.usage_min = udata; p.has_usage_range = true; break;
          case 0x2: p.usage_max = udata; p.has_usage_range = true; break;
          default: break;
        }
        break;
      default:
        break;
    }
  }
  return map->field_count;
}

const hid_field_t *hid_find(const hid_map_t *map, uint8_t report_id, uint16_t usage_page, uint16_t usage) {
  for (uint8_t i = 0; i < map->field_count; i++) {
    const hid_field_t *f = &map->fields[i];
    if (f->report_id == report_id && f->usage_page == usage_page && f->usage == usage) return f;
  }
  return NULL;
}

int32_t hid_field_value(const hid_field_t *f, const uint8_t *data, size_t len) {
  if (!f || f->bit_size == 0 || f->bit_size > 32) return 0;
  uint32_t end_bit = (uint32_t)f->bit_offset + f->bit_size;
  if ((end_bit + 7) / 8 > len) return 0;
  uint32_t v = 0;
  for (uint8_t b = 0; b < f->bit_size; b++) {
    uint32_t bit = f->bit_offset + b;
    v |= (uint32_t)((data[bit >> 3] >> (bit & 7)) & 1) << b;
  }
  if (f->logical_min < 0 && f->bit_size < 32 && (v & (1u << (f->bit_size - 1))))
    v |= ~((1u << f->bit_size) - 1u);
  return (int32_t)v;
}

hid_kind_t hid_report_kind(const hid_map_t *map, uint8_t report_id) {
  for (uint8_t i = 0; i < map->field_count; i++)
    if (map->fields[i].report_id == report_id) return map->fields[i].kind;
  return HID_KIND_NONE;
}

hid_kind_t hid_map_kind(const hid_map_t *map) {
  bool joy = false;
  for (uint8_t i = 0; i < map->field_count; i++) {
    if (map->fields[i].kind == HID_KIND_MOUSE) return HID_KIND_MOUSE;
    if (map->fields[i].kind == HID_KIND_JOYSTICK) joy = true;
  }
  return joy ? HID_KIND_JOYSTICK : HID_KIND_NONE;
}
