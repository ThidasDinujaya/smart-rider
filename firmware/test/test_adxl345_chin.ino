/*
  TEST: ADXL345 accelerometer - chin board
  Wiring: VCC -> 3V3, GND -> GND, CS -> 3V3, SDO -> GND (address 0x53),
          SDA -> GPIO17, SCL -> GPIO18, INT1/INT2 not connected
  Expected: "ADXL345 found" and x, y, z values in g.
            Lying flat and still, z is about 1.00 g and the total is about 1.00 g.
            Tilt the board: x and y change and the tilt angles change.
  Serial Monitor: 115200 (USB CDC On Boot = Enabled)
*/
#include <Arduino.h>
#include <Wire.h>

#define SDA_PIN 17
#define SCL_PIN 18

uint8_t addr = 0;

bool initAdxl() {
  const uint8_t tryAddr[2] = {0x53, 0x1D};   // SDO low = 0x53, SDO high = 0x1D
  for (int t = 0; t < 2; t++) {
    uint8_t a = tryAddr[t];
    Wire.beginTransmission(a); Wire.write(0x00);
    if (Wire.endTransmission(false) != 0) continue;
    if (Wire.requestFrom((int)a, 1) != 1) continue;
    int id = Wire.read();
    if (id != 0xE5) { Serial.printf("Device at 0x%02X has ID 0x%02X, expected 0xE5\n", a, id); continue; }
    Wire.beginTransmission(a); Wire.write(0x31); Wire.write(0x08); Wire.endTransmission();  // full res, +-2 g
    Wire.beginTransmission(a); Wire.write(0x2D); Wire.write(0x08); Wire.endTransmission();  // measure on
    addr = a;
    return true;
  }
  return false;
}

bool readXyz(float &x, float &y, float &z) {
  Wire.beginTransmission(addr); Wire.write(0x32);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, 6) != 6) return false;
  uint8_t b[6];
  for (int i = 0; i < 6; i++) b[i] = Wire.read();
  x = (int16_t)(b[0] | (b[1] << 8)) * 0.0039f;
  y = (int16_t)(b[2] | (b[3] << 8)) * 0.0039f;
  z = (int16_t)(b[4] | (b[5] << 8)) * 0.0039f;
  return true;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  Serial.println("=== ADXL345 chin test ===");
}

void loop() {
  if (!addr) {
    if (initAdxl()) Serial.printf("ADXL345 found at 0x%02X\n", addr);
    else {
      Serial.println("ADXL345 NOT FOUND - check VCC, GND, CS (3V3), SDO (GND), SDA, SCL");
      delay(1500);
      return;
    }
  }
  float x, y, z;
  if (readXyz(x, y, z)) {
    float mag = sqrtf(x * x + y * y + z * z);
    float pitch = atan2f(x, sqrtf(y * y + z * z)) * 57.2958f;
    float roll  = atan2f(y, z) * 57.2958f;
    Serial.printf("x=%+.2f y=%+.2f z=%+.2f g | total=%.2f g | pitch=%+.0f roll=%+.0f deg%s\n",
                  x, y, z, mag, pitch, roll,
                  (fabsf(mag - 1.0f) < 0.15f) ? "  [still, reads ~1 g: OK]" : "");
  } else {
    Serial.println("Read failed - sensor lost, will retry");
    addr = 0;
  }
  delay(300);
}
