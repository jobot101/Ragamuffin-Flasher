// servo.cpp: servo shaker hits to the hexapod servo board (hexapod/hexapod.ino) over WiFi. Core 0 only.
// Core 1 (serviceShow) drops {ch, vel} in servoQ at the hit's time and never waits. This task sends each one as a
// UDP datagram "hit <ch> <vel>\n" to servoHost:servoPort, where the servo board picks the motion (its own page).
// The host is an IP or an mDNS name; a name is looked up when needed (and again after a change or a miss).
// Nothing here touches a coil or the driver bus.
#include "chimes.h"
#include <WiFiUdp.h>
#include <ESPmDNS.h>

QueueHandle_t     servoQ = nullptr;
String            servoHost = "hexapod";
uint16_t          servoPort = SERVO_PORT;
volatile bool     servoReconf = true;
volatile uint32_t servoSent = 0, servoLost = 0;

namespace {
IPAddress ip;
bool      found = false;
uint32_t  lookedAt = 0;                 // millis() of the last lookup
SemaphoreHandle_t mux = nullptr;        // servoHost / servoPort are changed by the web handler

String hostCopy(uint16_t* port) {
  xSemaphoreTake(mux, portMAX_DELAY);
  String h = servoHost; *port = servoPort;
  xSemaphoreGive(mux);
  h.trim();
  return h;
}

// An IP is used as is; a name goes to mDNS (".local" optional). Blocks up to ~1.5 s, on this task only.
bool lookUp() {
  uint16_t port;
  String h = hostCopy(&port);
  lookedAt = millis() | 1;
  found = false;
  if (!h.length()) return false;
  IPAddress a;
  if (a.fromString(h)) { ip = a; found = true; return true; }
  if (h.endsWith(".local")) h.remove(h.length() - 6);
  a = MDNS.queryHost(h.c_str(), 1500);
  if (a != IPAddress((uint32_t)0)) { ip = a; found = true; evlog("servos: %s is %s", h.c_str(), a.toString().c_str()); }
  else evlog("servos: %s not found", h.c_str());
  return found;
}

void task(void*) {
  WiFiUDP udp;
  for (;;) {
    ServoMsg m;
    if (xQueueReceive(servoQ, &m, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
    if (WiFi.status() != WL_CONNECTED) { servoLost = servoLost + 1; continue; }
    if (servoReconf) { servoReconf = false; found = false; lookedAt = 0; }
    // look up on the first hit, then again at most every 10 s while it isn't found (hits meanwhile are lost)
    if (!found && (!lookedAt || millis() - lookedAt > 10000)) lookUp();
    if (!found) { servoLost = servoLost + 1; continue; }
    uint16_t port;
    hostCopy(&port);
    char b[24];
    int n = snprintf(b, sizeof b, "hit %u %u\n", (unsigned)m.ch, (unsigned)m.vel);
    if (udp.beginPacket(ip, port) && udp.write((const uint8_t*)b, n) == (size_t)n && udp.endPacket()) servoSent = servoSent + 1;
    else { servoLost = servoLost + 1; found = false; }   // look it up again next time (it may have a new IP)
  }
}
}  // namespace

void servoInit() {
  mux = xSemaphoreCreateMutex();
  servoQ = xQueueCreate(64, sizeof(ServoMsg));
  xTaskCreatePinnedToCore(task, "servos", 4096, nullptr, 1, nullptr, 0);
}

bool servoHit(uint8_t ch, uint8_t vel) {
  if (!servoQ || ch >= SERVO_CH) return false;
  ServoMsg m = {ch, (uint8_t)(vel ? vel : 100)};
  return xQueueSend(servoQ, &m, 0) == pdTRUE;
}

// web handler side: change the host under the lock, then let the task look it up again
void servoSet(const String& host, uint16_t port) {
  xSemaphoreTake(mux, portMAX_DELAY);
  servoHost = host; servoHost.trim();
  servoPort = port ? port : SERVO_PORT;
  xSemaphoreGive(mux);
  servoReconf = true;
}

String servoJson() {
  uint16_t port;
  String h = hostCopy(&port);
  String s = "{\"host\":\"";
  for (char c : h) if (c != '"' && c != '\\' && c >= 0x20) s += c;
  char b[112];
  snprintf(b, sizeof b, "\",\"port\":%u,\"ip\":\"%s\",\"found\":%d,\"sent\":%lu,\"lost\":%lu}", (unsigned)port,
           found ? ip.toString().c_str() : "", found ? 1 : 0, (unsigned long)servoSent, (unsigned long)servoLost);
  s += b;
  return s;
}
