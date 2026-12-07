/*
  TEST: buzzer module
  Wiring: VCC -> 3V3, GND -> GND, signal pin (S / I/O) -> GPIO7
  Expected: a repeating pattern: 1 short beep, 2 short beeps, 1 long beep, then a pause.
  Options (set below):
    BUZZER_ACTIVE_LOW = 1 if it beeps all the time when idle, or only beeps when the pin is LOW
    BUZZER_PASSIVE    = 1 if it is a passive module (needs a tone, a beep sweep is played)
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>

#define PIN_BUZZER 7
#define BUZZER_ACTIVE_LOW 0
#define BUZZER_PASSIVE    0

void idle() {
#if !BUZZER_PASSIVE
  digitalWrite(PIN_BUZZER, BUZZER_ACTIVE_LOW ? HIGH : LOW);
#endif
}

void beep(int ms) {
#if BUZZER_PASSIVE
  tone(PIN_BUZZER, 2000, ms);
  delay(ms);
  noTone(PIN_BUZZER);
#else
  digitalWrite(PIN_BUZZER, BUZZER_ACTIVE_LOW ? LOW : HIGH);
  delay(ms);
  digitalWrite(PIN_BUZZER, BUZZER_ACTIVE_LOW ? HIGH : LOW);
#endif
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  pinMode(PIN_BUZZER, OUTPUT);
  idle();
  Serial.println("=== Buzzer test ===");
  Serial.printf("Mode: %s, %s\n", BUZZER_PASSIVE ? "passive" : "active",
                BUZZER_ACTIVE_LOW ? "active-low" : "active-high");
}

void loop() {
  Serial.println("1 short beep");
  beep(150); delay(1000);
  Serial.println("2 short beeps");
  beep(150); delay(150); beep(150); delay(1000);
  Serial.println("1 long beep");
  beep(700); delay(2000);
}
