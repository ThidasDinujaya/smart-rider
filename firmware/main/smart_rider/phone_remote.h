#pragma once
// Bluetooth remote for the phone. The ESP32-S3 shows up as a Bluetooth input device called
// "Helmet Remote" and can do two things:
//   1. Media keys: play/pause, next track, previous track.
//   2. Mouse pointer: tap a fixed spot on the screen (used for Accept and Decline order buttons).
//
// No extra hardware: it uses the Bluetooth radio inside the ESP32-S3 and only the BLE library
// that comes with the Arduino-ESP32 core.
//
// How the screen tap works: phones accept a Bluetooth mouse, but only as relative movement.
// So tapAt() first slams the pointer into the top-left corner (it cannot go further), then moves
// it a calibrated number of mouse counts right and down, and clicks. The counts for the Accept
// and Decline buttons are found once with the Serial Monitor commands in smart_rider.ino.
// iPhone: Settings > Accessibility > Touch > AssistiveTouch must be ON (a click then acts as a tap).
// Android: a Bluetooth mouse click acts as a tap with no setting needed.
//
// Pairing: open the phone's Bluetooth settings and choose "Helmet Remote". If you paired an
// older version of this firmware, "Forget" the helmet on the phone first and pair again.

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLEHIDDevice.h>
#include <string.h>

// USB HID "Consumer" usage codes. The phone treats them like the buttons on a headset.
namespace MediaKey {
constexpr uint16_t PLAY_PAUSE = 0x00CD;
constexpr uint16_t NEXT_TRACK = 0x00B5;
constexpr uint16_t PREVIOUS_TRACK = 0x00B6;
constexpr uint16_t VOLUME_UP = 0x00E9;
constexpr uint16_t VOLUME_DOWN = 0x00EA;
constexpr uint16_t MUTE = 0x00E2;
}  // namespace MediaKey

class PhoneRemote : public BLEServerCallbacks {
 public:
  // Pointer speed. The phone speeds the pointer up depending on how fast the reports come,
  // so keep these the same while you calibrate and while you ride.
  int moveStep = 20;               // mouse counts per report while moving
  uint32_t reportIntervalMs = 15;  // time between mouse reports
  int homeReports = 30;            // reports of full-speed up-left movement to reach the corner
  uint32_t settleMs = 150;         // wait after arriving, before the click
  uint32_t holdMs = 70;            // how long the click is held

  // Call once in setup(), before Wi-Fi is started.
  void begin(const char* deviceName) {
    BLEDevice::init(deviceName);

    // Bonding with "just works" pairing: the phone asks once, then remembers the helmet.
    BLESecurity* security = new BLESecurity();
    security->setAuthenticationMode(ESP_LE_AUTH_BOND);
    security->setCapability(ESP_IO_CAP_NONE);
    security->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);

    server_ = BLEDevice::createServer();
    server_->setCallbacks(this);

    hid_ = new BLEHIDDevice(server_);
    mediaIn_ = hid_->inputReport(MEDIA_REPORT_ID);
    mouseIn_ = hid_->inputReport(MOUSE_REPORT_ID);

    const char* maker = "Smart Rider";
    hid_->manufacturer()->setValue((uint8_t*)maker, strlen(maker));
    hid_->pnp(0x02, 0xE502, 0xA111, 0x0211);  // vendor source, vendor id, product id, version
    hid_->hidInfo(0x00, 0x01);

    hid_->reportMap((uint8_t*)REPORT_MAP, sizeof(REPORT_MAP));
    hid_->startServices();
    hid_->setBatteryLevel(100);

    BLEAdvertising* adv = server_->getAdvertising();
    adv->setAppearance(0x03C2);  // HID mouse, so iPhones offer it to AssistiveTouch
    adv->addServiceUUID(hid_->hidService()->getUUID());
    adv->start();
    started_ = true;
  }

  bool connected() const { return connected_; }

  // Call every pass of loop(). Sends the next mouse report when it is due. Never blocks.
  void update(uint32_t now) {
    if (phase_ == IDLE) return;
    if (!connected_) { phase_ = IDLE; return; }
    if ((int32_t)(now - nextAt_) < 0) return;
    nextAt_ = now + reportIntervalMs;

    switch (phase_) {
      case HOMING:
        sendMouse(0, -127, -127);
        posX_ = 0;
        posY_ = 0;
        if (--homeLeft_ <= 0) phase_ = MOVING;
        break;
      case MOVING: {
        int dx = clampStep(movX_);
        int dy = clampStep(movY_);
        if (dx == 0 && dy == 0) {
          if (click_) { phase_ = PRESSING; nextAt_ = now + settleMs; }
          else phase_ = IDLE;
          break;
        }
        sendMouse(0, dx, dy);
        movX_ -= dx;
        movY_ -= dy;
        posX_ += dx;
        posY_ += dy;
        if (posX_ < 0) posX_ = 0;  // the pointer stops at the screen edge
        if (posY_ < 0) posY_ = 0;
        break;
      }
      case PRESSING:
        sendMouse(1, 0, 0);
        phase_ = RELEASING;
        nextAt_ = now + holdMs;
        break;
      case RELEASING:
        sendMouse(0, 0, 0);
        phase_ = IDLE;
        break;
      default:
        phase_ = IDLE;
        break;
    }
  }

  // True while a pointer action is still running.
  bool busy() const { return phase_ != IDLE; }

  // Tap the screen at (x, y) mouse counts from the top-left corner. Returns false if the
  // phone is not connected or the last action has not finished.
  bool tapAt(int x, int y) {
    if (!started_ || !connected_ || busy()) return false;
    homeLeft_ = homeReports;
    movX_ = x < 0 ? 0 : x;
    movY_ = y < 0 ? 0 : y;
    click_ = true;
    phase_ = HOMING;
    nextAt_ = millis();
    return true;
  }

  // Calibration helpers (used from the Serial Monitor).
  bool homePointer() {
    if (!started_ || !connected_ || busy()) return false;
    homeLeft_ = homeReports;
    movX_ = movY_ = 0;
    click_ = false;
    phase_ = HOMING;
    nextAt_ = millis();
    return true;
  }
  bool movePointer(int dx, int dy) {
    if (!started_ || !connected_ || busy()) return false;
    homeLeft_ = 0;
    movX_ = dx;
    movY_ = dy;
    click_ = false;
    phase_ = MOVING;
    nextAt_ = millis();
    return true;
  }
  bool clickPointer() {
    if (!started_ || !connected_ || busy()) return false;
    phase_ = PRESSING;
    nextAt_ = millis();
    return true;
  }
  // Where the pointer should be now, in counts from the top-left corner (an estimate).
  int pointerX() const { return posX_; }
  int pointerY() const { return posY_; }

  // Presses and releases one media key. Returns true if the phone was connected.
  bool send(uint16_t usage) {
    if (!started_ || !connected_) return false;
    uint8_t press[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
    uint8_t release[2] = {0, 0};
    mediaIn_->setValue(press, sizeof(press));
    mediaIn_->notify();
    delay(25);  // the phone needs to see the key held for a moment
    mediaIn_->setValue(release, sizeof(release));
    mediaIn_->notify();
    return true;
  }

  // Battery level shown by the phone (0 to 100).
  void setBattery(uint8_t percent) {
    if (started_) hid_->setBatteryLevel(percent);
  }

  // BLEServerCallbacks
  void onConnect(BLEServer*) override { connected_ = true; }
  void onDisconnect(BLEServer* server) override {
    connected_ = false;
    phase_ = IDLE;
    server->getAdvertising()->start();  // be visible again so the phone can reconnect
  }

 private:
  enum Phase : uint8_t { IDLE, HOMING, MOVING, PRESSING, RELEASING };

  static constexpr uint8_t MEDIA_REPORT_ID = 1;
  static constexpr uint8_t MOUSE_REPORT_ID = 2;

  // HID report map: a media-key input (report 1) and a relative mouse (report 2).
  static constexpr uint8_t REPORT_MAP[] = {
    // Consumer Control: one 16-bit usage code per report
    0x05, 0x0C,              // Usage Page (Consumer)
    0x09, 0x01,              // Usage (Consumer Control)
    0xA1, 0x01,              // Collection (Application)
    0x85, MEDIA_REPORT_ID,   //   Report ID 1
    0x15, 0x00,              //   Logical Minimum (0)
    0x26, 0xFF, 0x03,        //   Logical Maximum (0x03FF)
    0x19, 0x00,              //   Usage Minimum (0)
    0x2A, 0xFF, 0x03,        //   Usage Maximum (0x03FF)
    0x75, 0x10,              //   Report Size (16 bits)
    0x95, 0x01,              //   Report Count (1)
    0x81, 0x00,              //   Input (Data, Array, Absolute)
    0xC0,                    // End Collection
    // Mouse: 3 buttons, relative X and Y (one byte each)
    0x05, 0x01,              // Usage Page (Generic Desktop)
    0x09, 0x02,              // Usage (Mouse)
    0xA1, 0x01,              // Collection (Application)
    0x85, MOUSE_REPORT_ID,   //   Report ID 2
    0x09, 0x01,              //   Usage (Pointer)
    0xA1, 0x00,              //   Collection (Physical)
    0x05, 0x09,              //     Usage Page (Buttons)
    0x19, 0x01,              //     Usage Minimum (Button 1)
    0x29, 0x03,              //     Usage Maximum (Button 3)
    0x15, 0x00,              //     Logical Minimum (0)
    0x25, 0x01,              //     Logical Maximum (1)
    0x95, 0x03,              //     Report Count (3)
    0x75, 0x01,              //     Report Size (1)
    0x81, 0x02,              //     Input (Data, Variable, Absolute)
    0x95, 0x01,              //     Report Count (1)
    0x75, 0x05,              //     Report Size (5), padding
    0x81, 0x03,              //     Input (Constant)
    0x05, 0x01,              //     Usage Page (Generic Desktop)
    0x09, 0x30,              //     Usage (X)
    0x09, 0x31,              //     Usage (Y)
    0x15, 0x81,              //     Logical Minimum (-127)
    0x25, 0x7F,              //     Logical Maximum (127)
    0x75, 0x08,              //     Report Size (8)
    0x95, 0x02,              //     Report Count (2)
    0x81, 0x06,              //     Input (Data, Variable, Relative)
    0xC0,                    //   End Collection
    0xC0                     // End Collection
  };

  void sendMouse(uint8_t buttons, int dx, int dy) {
    uint8_t report[3] = {buttons, (uint8_t)(int8_t)dx, (uint8_t)(int8_t)dy};
    mouseIn_->setValue(report, sizeof(report));
    mouseIn_->notify();
  }

  int clampStep(int v) const {
    if (v > moveStep) return moveStep;
    if (v < -moveStep) return -moveStep;
    return v;
  }

  BLEServer* server_ = nullptr;
  BLEHIDDevice* hid_ = nullptr;
  BLECharacteristic* mediaIn_ = nullptr;
  BLECharacteristic* mouseIn_ = nullptr;
  volatile bool connected_ = false;
  bool started_ = false;

  volatile Phase phase_ = IDLE;
  uint32_t nextAt_ = 0;
  int homeLeft_ = 0;
  int movX_ = 0, movY_ = 0;
  int posX_ = 0, posY_ = 0;
  bool click_ = false;
};

// C++11/14 need an out-of-class definition for a static constexpr array that is used by address.
constexpr uint8_t PhoneRemote::REPORT_MAP[];
