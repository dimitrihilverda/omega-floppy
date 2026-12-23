// A Bluetooth LE mouse or trackball: pairs on request, reconnects by itself, hands every movement on.
#pragma once
#include <Arduino.h>
namespace BleMouse {
  using Moved = void (*)(int dx, int dy, int wheel, uint8_t buttons);
  void begin(const char *name, Moved moved);
  void pair();                       // looks for a new one for a minute
  void forget();                     // all known ones
  const char *state();               // off, none (nothing paired), pairing, searching, connected
  String name();                     // of the connected one
  extern volatile uint32_t reports;  // movements received
  extern volatile int lastError;
  extern volatile int lastCode;
  extern volatile uint32_t seen, tries;
}
