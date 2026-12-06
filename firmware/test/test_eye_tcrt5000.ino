/*
  TEST: TCRT5000 reflective IR module (eye sensor)
  Wiring: VCC -> 3V3, GND -> GND, AO -> GPIO2, DO not connected
  Expected: with nothing in front it shows a steady value.
            Cover the sensor with a finger about 1-2 cm away: it shows SEEN
            and the change is 100 mV or more.
  Type  c  in the Serial Monitor and press Send to recalibrate (nothing in front).
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>

#define PIN_EYE 2
#define MOVE_MV 100

int base = 0;

int avgMv() {
  long s = 0;
  for (int i = 0; i < 16; i++) { s += analogReadMilliVolts(PIN_EYE); delayMicroseconds(200); }
  return s / 16;
}

void calibrate() {
  base = avgMv();
  Serial.printf("Calibrated: base = %d mV (nothing in front of the sensor)\n", base);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);
  Serial.println("=== TCRT5000 eye sensor test ===");
  calibrate();
}

void loop() {
  if (Serial.available()) { char c = Serial.read(); if (c == 'c' || c == 'C') calibrate(); }
  int mv = avgMv();
  int d = mv - base;
  const char *state;
  if (mv < 50 || mv > 3250) state = "WIRE? (stuck at 0 or 3300 mV - check AO to GPIO2, VCC, GND)";
  else if (abs(d) >= MOVE_MV) state = "SEEN";
  else state = "idle";
  Serial.printf("eye = %4d mV | change = %+4d | %s\n", mv, d, state);
  delay(250);
}
