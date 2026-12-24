// A second serial port on the same USB plug, for DF1. The TinyUSB that comes ready-made with the Arduino core has
// memory for one, so this is a small driver of our own next to it. Everything here runs in TinyUSB's task, or under
// the lock of the drives.
#pragma once
#include "tusb.h"
#include "device/usbd_pvt.h"

namespace SecondPort {
static constexpr uint8_t NOTE = 0x83, OUT = 0x02, IN = 0x82;    // the mouse has 1, the first port 3, 4 and 5
struct Tell {
  void (*received)(const uint8_t *, uint32_t);
  void (*sent)();                   // room for more
  void (*line)(bool dtr);
  void (*speed)(uint32_t bits);
};
static Tell tell;
static uint8_t first = 0xFF;        // the number of its first interface
static bool open_ = false;
static uint8_t in[64], filling[64], sending[64]; static uint32_t filled = 0;
static cdc_line_coding_t coding = {115200, 0, 0, 8};

static uint32_t room() { return open_ ? sizeof filling - filled : 0; }
static void write(const uint8_t *p, uint32_t n) { if (n > room()) n = room(); memcpy(filling + filled, p, n); filled += n; }
static void clear() { filled = 0; }
static void flush() {
  if (!open_ || !filled || !usbd_edpt_claim(0, IN)) return;     // busy: once that packet is gone we come back here
  const uint32_t n = filled;
  memcpy(sending, filling, n); filled = 0;
  usbd_edpt_xfer(0, IN, sending, n);
}
static void reset(uint8_t) { open_ = false; filled = 0; coding = {115200, 0, 0, 8}; if (tell.line) tell.line(false); }
static uint16_t open(uint8_t port, tusb_desc_interface_t const *d, uint16_t max) {
  if (d->bInterfaceNumber != first || d->bInterfaceClass != TUSB_CLASS_CDC) return 0;
  const uint8_t *p = (const uint8_t *)d, *end = p + max;
  uint16_t len = 0; int found = 0;
  while (p < end && found < 3) {
    if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) { if (!usbd_edpt_open(port, (tusb_desc_endpoint_t const *)p)) return 0; found++; }
    len += tu_desc_len(p); p = tu_desc_next(p);
  }
  if (found < 3) return 0;
  open_ = true;
  usbd_edpt_xfer(port, OUT, in, sizeof in);
  return len;
}
static bool control(uint8_t port, uint8_t stage, tusb_control_request_t const *r) {
  if (r->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS || r->wIndex != first) return false;
  switch (r->bRequest) {
    case CDC_REQUEST_SET_LINE_CODING:
      if (stage == CONTROL_STAGE_SETUP) return tud_control_xfer(port, r, &coding, sizeof coding);
      if (stage == CONTROL_STAGE_ACK) tell.speed(coding.bit_rate);
      return true;
    case CDC_REQUEST_GET_LINE_CODING: return stage != CONTROL_STAGE_SETUP || tud_control_xfer(port, r, &coding, sizeof coding);
    case CDC_REQUEST_SET_CONTROL_LINE_STATE:
      if (stage == CONTROL_STAGE_SETUP) return tud_control_status(port, r);
      if (stage == CONTROL_STAGE_ACK) tell.line(r->wValue & 1);
      return true;
    case CDC_REQUEST_SEND_BREAK: return stage != CONTROL_STAGE_SETUP || tud_control_status(port, r);
    default: return false;
  }
}
static bool done(uint8_t port, uint8_t ep, xfer_result_t, uint32_t n) {
  if (ep == OUT) { if (n) tell.received(in, n); return usbd_edpt_xfer(port, OUT, in, sizeof in); }
  if (ep != IN) return true;
  tell.sent();
  // a whole packet and nothing after it: an empty one tells the host that this was all
  if (n == sizeof sending && !filled && usbd_edpt_claim(port, IN)) usbd_edpt_xfer(port, IN, sending, 0);
  return true;
}
static void nothing() {}
static usbd_class_driver_t driver() {
  usbd_class_driver_t d = {};
  d.init = nothing; d.reset = reset; d.open = open; d.control_xfer_cb = control; d.xfer_cb = done;
  return d;
}
static uint16_t descriptor(uint8_t *dst, uint8_t *itf) {
  first = *itf;
  const uint8_t name = tinyusb_add_string_descriptor("Greaseweazle DF1");
  const uint8_t d[TUD_CDC_DESC_LEN] = {TUD_CDC_DESCRIPTOR(*itf, name, NOTE, 64, OUT, IN, 64)};
  *itf += 2;
  memcpy(dst, d, sizeof d);
  return sizeof d;
}
static usbd_class_driver_t ours;
static void begin(const Tell &t) { tell = t; ours = driver(); tinyusb_enable_interface(USB_INTERFACE_CUSTOM, TUD_CDC_DESC_LEN, descriptor); }
}
extern "C" usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) { *count = SecondPort::tell.sent ? 1 : 0; return &SecondPort::ours; }
