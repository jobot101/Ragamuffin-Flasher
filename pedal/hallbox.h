#pragma once
// Hall BOX link (Ragamuffin addition): the pedal joins the hall Wi-Fi and drives the chimes BOX's
// stored shows over HTTP, so it works on a plain USB charger with no computer.
//   Button 1  start / stop show A (default "Run Rudolph Run")
//   Button 2  start / stop show B (default "Freak Out")
//   Button 3  start / stop show C (default "Hard Swells")
//   Button 4  stop everything
// Wi-Fi over USB serial: wifi<TAB>ssid<TAB>password. Settings (Wi-Fi, BOX address, show names, on/off) live in NVS namespace "hall"; page at /hall.
// MIDI over USB keeps working as before.
#include <Arduino.h>
#include <WebServer.h>

void hall_init(WebServer& web);   // load settings, join the hall Wi-Fi, start the worker, add /hall routes
bool hall_enabled();              // on, and a hall Wi-Fi is set
void hall_press(uint8_t btn);     // queue a button for the BOX (never blocks)
// The four lights (0xRRGGBB, light 1..4); false = hall link off, normal LED behaviour
bool hall_lights(uint32_t c[4]);
// Light hardware (NVS): WS2812 data pin + count, or plain LEDs one pin per light (-1 = WS2812 mode)
int  hall_led_pin();
int  hall_led_count();
int  hall_plain_pin(int i);
// "Find the lights": true once per request (page button or serial "findlights"); the main loop runs the
// search and reports back. neoPin >= 0 = WS2812 found there; else plain[] = pin per light (-1 = none).
bool hall_take_scan();
void hall_scan_result(int neoPin, const int8_t plain[4], const char* text);
// USB serial commands: wifi<TAB>ssid<TAB>password, status, findlights, lights
void hall_command(String line, Print& out);
