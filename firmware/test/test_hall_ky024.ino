/*
  TEST: KY-024 linear hall sensor module
  Wiring: + -> 3V3, G -> GND, A0 -> GPIO1, D0 not connected
  Expected: with the magnet away the voltage is steady (around 1600 mV at 3.3 V).
            Bring the magnet to 1-3 cm: it shows MOVED and the change is 150 mV or more.
            Flip the magnet over: the change goes the other way.
  Type  c  in the Serial Monitor and press Send to recalibrate (magnet away).
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>

#define PIN_HALL 1
#define MOVE_MV 150

int base = 0, minMv = 9999, maxMv = 0;

int avgMv() {
  long s = 0;
  for (int i = 0; i < 16; i++) { s += analogReadMilliVolts(PIN_HALL); delayMicroseconds(200); }
  return s / 16;
}

void calibrate() {
  base = avgMv();
  minMv = 9999; maxMv = 0;
  Serial.printf("Calibrated: base = %d mV (keep the magnet away)\n", base);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);
  Serial.println("=== KY-024 hall test ===");
  calibrate();
}

void loop() {
  if (Serial.available()) { char c = Serial.read(); if (c == 'c' || c == 'C') calibrate(); }
  int mv = avgMv();
  int d = mv - base;
  if (mv < minMv) minMv = mv;
  if (mv > maxMv) maxMv = mv;
  const char *state;
  if (mv < 50 || mv > 3250) state = "WIRE? (stuck at 0 or 3300 mV - check A0 to GPIO1, + and G)";
  else if (abs(d) >= MOVE_MV) state = (d > 0) ? "MOVED (up)" : "MOVED (down)";
  else state = "idle";
  Serial.printf("hall = %4d mV | change = %+4d | min %d max %d | %s\n", mv, d, minMv, maxMv, state);
  delay(250);
}
