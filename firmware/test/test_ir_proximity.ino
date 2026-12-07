/*
  TEST: IR proximity module
  Wiring: VCC -> 3V3, GND -> GND, OUT -> GPIO14
  Expected: the value flips between 0 and 1 when you put your hand in front of the module
            and take it away. Many modules give 0 when something is detected, others give 1;
            what matters is that it changes. A trimmer on the module sets the range.
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>

#define PIN_WORN 14

int last = -1;
int changes = 0;

void setup() {
  Serial.begin(115200);
  delay(1500);
  pinMode(PIN_WORN, INPUT);
  Serial.println("=== IR proximity test ===");
  Serial.println("Wave your hand in front of the module...");
}

void loop() {
  int v = digitalRead(PIN_WORN);
  if (v != last) {
    if (last != -1) changes++;
    last = v;
    Serial.printf("[%lu ms] OUT = %d | changes so far: %d%s\n", millis(), v, changes,
                  changes >= 2 ? "  <- it changes, module works" : "");
  }
  delay(20);
}
