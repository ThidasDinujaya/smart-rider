/*
  TEST: 0.96 inch OLED (SSD1306)
  Wiring: VCC -> 3V3, GND -> GND, SCL -> GPIO9, SDA -> GPIO8
  Library: U8g2 (by olikraus)
  Expected: the screen shows a box, a title and a counter that goes up each second.
  If the screen is a 1.3 inch SH1106, replace the constructor with:
    U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
bool found = false;
int counter = 0;

bool present() {
  for (uint8_t a = 0x3C; a <= 0x3D; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { Serial.printf("OLED answers at 0x%02X\n", a); return true; }
  }
  return false;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Wire.begin(8, 9);
  Wire.setClock(100000);
  Serial.println("=== OLED test ===");
  if (present()) {
    oled.setBusClock(100000);
    oled.begin();
    oled.setFont(u8g2_font_6x10_tr);
    found = true;
  } else {
    Serial.println("OLED NOT FOUND - check VCC, GND, SCL (GPIO9), SDA (GPIO8)");
  }
}

void loop() {
  if (!found && present()) {
    oled.setBusClock(100000);
    oled.begin();
    oled.setFont(u8g2_font_6x10_tr);
    found = true;
    Serial.println("OLED connected");
  }
  if (found) {
    char l[24];
    snprintf(l, sizeof l, "count = %d", counter);
    oled.clearBuffer();
    oled.drawFrame(0, 0, 128, 64);
    oled.drawStr(8, 20, "OLED TEST OK");
    oled.drawStr(8, 40, l);
    oled.sendBuffer();
    Serial.printf("OLED drawing, count = %d\n", counter);
  }
  counter++;
  delay(1000);
}
