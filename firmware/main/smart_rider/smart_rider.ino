#include <Wire.h>
#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include <addons/TokenHelper.h>  // prints token status / errors to Serial
#include <Preferences.h>
#include <U8g2lib.h>
#include "phone_remote.h"
#include "jaw_gesture.h"

// ======================= SETTINGS =======================

#define WIFI_SSID ""
#define WIFI_PASSWORD ""

#define API_KEY ""
#define DATABASE_URL ""
#define USER_EMAIL ""
#define USER_PASSWORD ""

// Paths in the database. The helmet writes its readings to TELEMETRY_PATH, and the web page
// writes a test command ("buzzer") to COMMAND_PATH.
#define TELEMETRY_PATH "/helmet/latest"
#define COMMAND_PATH "/helmet/command"

// Firebase objects
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;

// Time tracking
unsigned long lastPollMillis = 0;
const unsigned long POLL_INTERVAL = 1000; // ms

// Pins
constexpr int PIN_SDA1 = 8;
constexpr int PIN_SCL1 = 9;
constexpr int PIN_SDA2 = 17;
constexpr int PIN_SCL2 = 18;
constexpr int PIN_MQ3 = 4;
constexpr int PIN_BUZZER = 7;
constexpr int PIN_HALL = 1;
constexpr int PIN_EYE = 2;
constexpr int PIN_WORN = 14;
constexpr int PIN_BUTTON = 21;

// Hardware options
constexpr bool BUZZER_PASSIVE = false;      // false = active buzzer module (on/off), true = passive (tone)
constexpr bool BUZZER_ACTIVE_LOW = true;    // true if the module buzzes when its I/O pin is LOW
constexpr int  BUZZER_FREQ = 2500;          // Hz, used for a passive buzzer only
constexpr bool HALL_ACTIVE_LOW = true;      // Hall module output goes LOW when the magnet is near
constexpr bool WORN_ACTIVE_LOW = true;      // proximity module output goes LOW when it sees the head
constexpr bool EYE_CLOSED_IS_HIGH = true;   // true if a closed eye gives a higher analogue reading
constexpr int  EYE_THRESHOLD = 2000;        // 0 to 4095, set it from the Serial Monitor readings

// Alert limits (keep the same as in server.js)
constexpr int      ALCOHOL_WARN = 1200;
constexpr int      ALCOHOL_DANGER = 2000;
constexpr float    IMPACT_G = 3.0f;
constexpr uint32_t DROWSY_WARN_MS = 800;
constexpr uint32_t DROWSY_DANGER_MS = 2000;

constexpr uint32_t MQ_WARMUP_MS = 60000;    // the MQ-3 heater needs time to warm up
constexpr uint32_t IMPACT_HOLD_MS = 10000;  // keep the impact alert on for this long
constexpr uint32_t MUTE_MS = 30000;         // the button silences the buzzer and motor for this long
constexpr bool     DEBUG_SERIAL = true;

// Jaw control. Pair the phone with "Helmet Remote" (Bluetooth settings).
// What each number of clenches does (set a number to 0 to switch that action off):
//   3 clenches = accept the order     (taps the Accept button on the phone screen)
//   2 clenches = decline the order    (taps the Decline button on the phone screen)
//   4 clenches = play / pause         (some phones also use it to answer or end a call)
//   5 clenches = next track
// Accept and Decline tap fixed points on the screen. Find those points once with the Serial
// Monitor commands (type "help" at 115200 baud). Until you do, they only show a reminder.
// Tune JAW_ON_G and JAW_OFF_G with the "jawMax" value in the Serial Monitor:
// clench a few times and note jawMax, then ride or talk and note it again. Set JAW_ON_G
// between the two, and JAW_OFF_G at about half of JAW_ON_G.
constexpr int GESTURE_ACCEPT = 3;
constexpr int GESTURE_DECLINE = 2;
constexpr int GESTURE_PLAY_PAUSE = 4;
constexpr int GESTURE_NEXT = 5;
constexpr int GESTURE_PREVIOUS = 0;
const char* BLE_NAME = "Helmet Remote";
constexpr float JAW_ON_G = 0.06f;
constexpr float JAW_OFF_G = 0.03f;
constexpr uint32_t BUTTON_LONG_MS = 1500;   // hold the button this long to toggle jaw control
constexpr bool JAW_DEBUG_PRINT = true;      // print every jaw gesture in the Serial Monitor

// ======================= OBJECTS =======================

// If your OLED is a 1.3 inch SH1106 use: U8G2_SH1106_128X64_NONAME_F_HW_I2C
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);

struct Adxl345 {
  TwoWire* bus = nullptr;
  uint8_t addr = 0;
  bool ok = false;

  void writeReg(uint8_t reg, uint8_t value) {
    bus->beginTransmission(addr);
    bus->write(reg);
    bus->write(value);
    bus->endTransmission();
  }

  bool probe(uint8_t candidate) {
    bus->beginTransmission(candidate);
    bus->write((uint8_t)0x00);
    if (bus->endTransmission(false) != 0) return false;
    if (bus->requestFrom((int)candidate, 1) != 1) return false;
    return bus->read() == 0xE5;  // ADXL345 device ID
  }

  bool begin(TwoWire& wire) {
    bus = &wire;
    if (probe(0x53)) addr = 0x53;
    else if (probe(0x1D)) addr = 0x1D;
    else { ok = false; return false; }
    writeReg(0x31, 0x0B);  // full resolution, +/-16 g
    writeReg(0x2C, 0x0C);  // 400 Hz output rate
    writeReg(0x38, 0x80);  // FIFO in stream mode: keeps the newest 32 samples
    writeReg(0x2D, 0x08);  // measurement mode
    ok = true;
    return true;
  }

  // How many samples are waiting in the FIFO (0 to 32).
  int fifoCount() {
    bus->beginTransmission(addr);
    bus->write((uint8_t)0x39);
    if (bus->endTransmission(false) != 0) return 0;
    if (bus->requestFrom((int)addr, 1) != 1) return 0;
    return bus->read() & 0x3F;
  }

  // Reads every waiting sample (oldest first) into out[][3], in g. Returns how many.
  int readFifo(float (*out)[3], int maxSamples) {
    if (!ok) return 0;
    int n = fifoCount();
    if (n > maxSamples) n = maxSamples;
    int got = 0;
    for (int i = 0; i < n; i++) {
      bus->beginTransmission(addr);
      bus->write((uint8_t)0x32);
      if (bus->endTransmission(false) != 0) break;
      if (bus->requestFrom((int)addr, 6) != 6) break;
      uint8_t b[6];
      for (int k = 0; k < 6; k++) b[k] = bus->read();
      out[got][0] = (int16_t)(b[0] | (b[1] << 8)) * 0.0039f;
      out[got][1] = (int16_t)(b[2] | (b[3] << 8)) * 0.0039f;
      out[got][2] = (int16_t)(b[4] | (b[5] << 8)) * 0.0039f;
      got++;
    }
    return got;
  }
};

struct Debounced {
  bool state = false;
  bool pending = false;
  uint32_t since = 0;
  bool update(bool raw, uint32_t now, uint32_t holdMs) {
    if (raw != pending) { pending = raw; since = now; }
    if (pending != state && now - since >= holdMs) state = pending;
    return state;
  }
};

Adxl345 headSensor;
Adxl345 chinSensor;
Debounced wornFilter;
Debounced strapFilter;

// Values shared between the sensor loop (core 1) and the Wi-Fi task (core 0)
struct Shared {
  bool worn = false;
  bool strap = false;
  uint32_t eyeClosedMs = 0;
  int alcohol = 0;
  float head[3] = {0, 0, 1};
  float chin[3] = {0, 0, 1};
  float peakG = 0;
  bool button = false;
  bool phone = false;
  bool jawControl = true;
  char gesture[16] = {0};
};
Shared shared;
SemaphoreHandle_t sharedLock;
volatile uint8_t pendingCommand = 0;  // 1 = buzzer test
volatile bool wifiOnline = false;

// ======================= STATE =======================

enum Level { LV_OK, LV_WARN, LV_DANGER };

float hx = 0, hy = 0, hz = 1, cx = 0, cy = 0, cz = 1;
bool worn = false, strapFastened = false, eyeWasClosed = false, buttonDown = false;
uint32_t eyeClosedSince = 0, eyeClosedMs = 0;
int eyeRaw = 0, mqRaw = 0, alcohol = 0;
bool impactSeen = false;
uint32_t impactAt = 0, mutedUntil = 0;
uint32_t testBuzzUntil = 0;
Level level = LV_OK;
const char* title = "Starting";

JawGesture jaw;
PhoneRemote phone;
bool jawEnabled = true;
bool longHandled = false;
uint32_t buttonDownAt = 0, tickUntil = 0, toastUntil = 0;
char toastText[24] = "";
float jawPeakWindow = 0;
uint32_t tick2From = 0, tick2Until = 0;     // second pulse for the decline feedback
Preferences prefs;
int acceptX = 0, acceptY = 0, declineX = 0, declineY = 0;   // mouse counts from the top-left corner
bool acceptSet = false, declineSet = false;
bool debugPrint = DEBUG_SERIAL;

void showToast(const char* text, uint32_t now) {
  strncpy(toastText, text, sizeof(toastText) - 1);
  toastText[sizeof(toastText) - 1] = '\0';
  toastUntil = now + 1500;
}

// ======================= SENSORS =======================

int readAnalogAverage(int pin, int samples) {
  long sum = 0;
  for (int i = 0; i < samples; i++) sum += analogRead(pin);
  return (int)(sum / samples);
}

// A jaw gesture was finished: 'clenches' is how many clenches were counted in a row.
void handleClenches(int clenches, uint32_t now) {
  enum Action { NONE, ACCEPT, DECLINE, PLAY_PAUSE, NEXT, PREVIOUS } act = NONE;
  if (clenches == GESTURE_ACCEPT) act = ACCEPT;
  else if (clenches == GESTURE_DECLINE) act = DECLINE;
  else if (clenches == GESTURE_PLAY_PAUSE) act = PLAY_PAUSE;
  else if (clenches == GESTURE_NEXT) act = NEXT;
  else if (clenches == GESTURE_PREVIOUS) act = PREVIOUS;
  if (act == NONE) {
    if (JAW_DEBUG_PRINT) Serial.printf("Jaw: %d clench(es) ignored\n", clenches);
    return;
  }

  const char* name = "";
  const char* label = "";
  bool sent = false;

  if (act == ACCEPT || act == DECLINE) {
    bool isAccept = (act == ACCEPT);
    name = isAccept ? "accept" : "decline";
    label = isAccept ? "Accept tapped" : "Decline tapped";
    if (!(isAccept ? acceptSet : declineSet)) {
      showToast(isAccept ? "Set Accept point" : "Set Decline point", now);
      if (JAW_DEBUG_PRINT) Serial.printf("Jaw: %d clenches -> %s, but its screen point is not set (type help)\n", clenches, name);
      return;
    }
    sent = phone.tapAt(isAccept ? acceptX : declineX, isAccept ? acceptY : declineY);
    if (!sent && phone.connected()) {
      showToast("Busy, try again", now);
      return;
    }
    // Feedback: one beep for accept, two for decline.
    tickUntil = now + 120;
    if (!isAccept) { tick2From = now + 300; tick2Until = now + 420; }
  } else {
    uint16_t key = MediaKey::PLAY_PAUSE;
    if (act == PLAY_PAUSE) { key = MediaKey::PLAY_PAUSE; name = "play_pause"; label = "Play / pause"; }
    else if (act == NEXT) { key = MediaKey::NEXT_TRACK; name = "next"; label = "Next track"; }
    else { key = MediaKey::PREVIOUS_TRACK; name = "previous"; label = "Previous track"; }
    sent = phone.send(key);
    tickUntil = now + 120;
  }

  showToast(sent ? label : "Phone not linked", now);
  if (JAW_DEBUG_PRINT) Serial.printf("Jaw: %d clenches -> %s (%s)\n", clenches, label, sent ? "sent" : "no phone");
  if (sent) {
    xSemaphoreTake(sharedLock, portMAX_DELAY);
    strncpy(shared.gesture, name, sizeof(shared.gesture) - 1);
    xSemaphoreGive(sharedLock);
  }
}

// Reads everything the two accelerometers collected since the last call (400 Hz FIFO).
void readAccelerometers(uint32_t now) {
  static float headBuf[32][3];
  static float chinBuf[32][3];
  int nh = headSensor.readFifo(headBuf, 32);
  int nc = chinSensor.readFifo(chinBuf, 32);

  float peak = 0;
  for (int i = 0; i < nh; i++) {
    float* v = headBuf[i];
    peak = max(peak, sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
  }
  for (int i = 0; i < nc; i++) {
    float* v = chinBuf[i];
    peak = max(peak, sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
  }
  if (nh > 0) { hx = headBuf[nh - 1][0]; hy = headBuf[nh - 1][1]; hz = headBuf[nh - 1][2]; }
  if (nc > 0) { cx = chinBuf[nc - 1][0]; cy = chinBuf[nc - 1][1]; cz = chinBuf[nc - 1][2]; }
  if (peak >= IMPACT_G) {
    impactSeen = true;
    impactAt = now;
  }

  // Jaw gestures: pair the newest samples of both sensors, oldest first.
  bool active = jawEnabled && worn && strapFastened;
  int pairs = min(nh, nc);
  for (int i = 0; i < pairs; i++) {
    int hi = nh - pairs + i;
    int ci = nc - pairs + i;
    uint32_t t = now - (uint32_t)(((pairs - 1 - i) * 5) / 2);  // 2.5 ms between samples
    int clenches = jaw.update(headBuf[hi], chinBuf[ci], t, active);
    if (jaw.signal() > jawPeakWindow) jawPeakWindow = jaw.signal();
    if (clenches > 0) handleClenches(clenches, now);
  }

  xSemaphoreTake(sharedLock, portMAX_DELAY);
  if (peak > shared.peakG) shared.peakG = peak;
  xSemaphoreGive(sharedLock);
}

void readDigitalInputs(uint32_t now) {
  bool wornRaw = digitalRead(PIN_WORN) == (WORN_ACTIVE_LOW ? LOW : HIGH);
  bool strapRaw = digitalRead(PIN_HALL) == (HALL_ACTIVE_LOW ? LOW : HIGH);
  worn = wornFilter.update(wornRaw, now, 300);
  strapFastened = strapFilter.update(strapRaw, now, 300);

  // Short press: silence the buzzer. Long press: jaw control on or off.
  bool pressed = digitalRead(PIN_BUTTON) == LOW;
  if (pressed && !buttonDown) { buttonDownAt = now; longHandled = false; }
  if (pressed && buttonDown && !longHandled && now - buttonDownAt >= BUTTON_LONG_MS) {
    longHandled = true;
    jawEnabled = !jawEnabled;
    jaw.reset();
    showToast(jawEnabled ? "Jaw control on" : "Jaw control off", now);
    tickUntil = now + 120;
  }
  if (!pressed && buttonDown && !longHandled) mutedUntil = now + MUTE_MS;
  buttonDown = pressed;

  eyeRaw = readAnalogAverage(PIN_EYE, 4);
  bool closed = EYE_CLOSED_IS_HIGH ? (eyeRaw > EYE_THRESHOLD) : (eyeRaw < EYE_THRESHOLD);
  if (closed && worn) {
    if (!eyeWasClosed) { eyeWasClosed = true; eyeClosedSince = now; }
    eyeClosedMs = now - eyeClosedSince;
  } else {
    eyeWasClosed = false;
    eyeClosedMs = 0;
  }
}

void readSlowInputs(uint32_t now) {
  mqRaw = readAnalogAverage(PIN_MQ3, 16);
  alcohol = (now >= MQ_WARMUP_MS) ? mqRaw : 0;
}

void publishToShared() {
  xSemaphoreTake(sharedLock, portMAX_DELAY);
  shared.worn = worn;
  shared.strap = strapFastened;
  shared.eyeClosedMs = eyeClosedMs;
  shared.alcohol = alcohol;
  shared.head[0] = hx; shared.head[1] = hy; shared.head[2] = hz;
  shared.chin[0] = cx; shared.chin[1] = cy; shared.chin[2] = cz;
  shared.button = buttonDown;
  shared.phone = phone.connected();
  shared.jawControl = jawEnabled;
  xSemaphoreGive(sharedLock);
}

// ======================= ALERT RULES =======================

void updateStatus(uint32_t now) {
  bool impactActive = impactSeen && (now - impactAt < IMPACT_HOLD_MS);
  bool warmingUp = now < MQ_WARMUP_MS;

  if (!worn) { level = LV_WARN; title = "Helmet not worn"; return; }
  if (impactActive) { level = LV_DANGER; title = "Impact detected"; return; }
  if (alcohol >= ALCOHOL_DANGER) { level = LV_DANGER; title = "Alcohol detected"; return; }
  if (eyeClosedMs >= DROWSY_DANGER_MS) { level = LV_DANGER; title = "Drowsiness"; return; }
  if (!strapFastened) { level = LV_WARN; title = "Chin strap open"; return; }
  if (alcohol >= ALCOHOL_WARN) { level = LV_WARN; title = "Possible alcohol"; return; }
  if (eyeClosedMs >= DROWSY_WARN_MS) { level = LV_WARN; title = "Eyes closing"; return; }
  level = LV_OK;
  title = warmingUp ? "Sensor warming up" : "Ready to ride";
}

// ======================= OUTPUTS =======================

void setBuzzer(bool on) {
  static bool last = false;
  if (on == last) return;
  last = on;
  if (BUZZER_PASSIVE) {
    if (on) tone(PIN_BUZZER, BUZZER_FREQ);
    else noTone(PIN_BUZZER);
  } else {
    digitalWrite(PIN_BUZZER, (on != BUZZER_ACTIVE_LOW) ? HIGH : LOW);
  }
}

void driveOutputs(uint32_t now) {
  // Take a test command from the dashboard, if there is one.
  uint8_t cmd = pendingCommand;
  if (cmd) {
    pendingCommand = 0;
    if (cmd == 1) testBuzzUntil = now + 1000;
  }

  bool buzz = false;
  if (worn) {
    if (level == LV_DANGER) buzz = (now / 200) % 2 == 0;
    else if (level == LV_WARN) buzz = (now % 4000) < 120;
  }
  if (now < mutedUntil) buzz = false;
  if (now < tickUntil || (now >= tick2From && now < tick2Until)) buzz = true;  // beep for jaw gestures, even when muted
  if (now < testBuzzUntil) buzz = true;
  setBuzzer(buzz);
}

void drawOled(uint32_t now) {
  char line[32];
  int pitch = (int)lroundf(atan2f(-hx, sqrtf(hy * hy + hz * hz)) * 180.0f / PI);

  oled.clearBuffer();
  oled.setFont(u8g2_font_7x13B_tr);
  oled.drawStr(0, 12, (now < toastUntil) ? toastText : title);
  oled.setFont(u8g2_font_6x12_tr);

  if (now < MQ_WARMUP_MS) snprintf(line, sizeof(line), "Alcohol: warm-up %lus", (unsigned long)((MQ_WARMUP_MS - now) / 1000));
  else snprintf(line, sizeof(line), "Alcohol: %d", alcohol);
  oled.drawStr(0, 27, line);

  snprintf(line, sizeof(line), "Tilt %d", pitch);
  oled.drawStr(0, 40, line);

  snprintf(line, sizeof(line), "Strap %s  Eyes %s", strapFastened ? "ok" : "open", eyeClosedMs >= 500 ? "closed" : "open");
  oled.drawStr(0, 53, line);

  oled.setFont(u8g2_font_5x8_tr);
  snprintf(line, sizeof(line), "Wi:%s BT:%s Jaw:%s%s", wifiOnline ? "ok" : "-",
           phone.connected() ? "ok" : "-", jawEnabled ? "on" : "off", now < mutedUntil ? " M" : "");
  oled.drawStr(0, 64, line);
  oled.sendBuffer();
}

// ======================= WI-FI TASK (core 0) =======================

// Writes all readings as one JSON object to TELEMETRY_PATH.
void sendTelemetry() {
  Shared s;
  xSemaphoreTake(sharedLock, portMAX_DELAY);
  s = shared;
  shared.peakG = 0;          // start a new peak window
  shared.gesture[0] = '\0';  // each gesture is reported once
  xSemaphoreGive(sharedLock);

  FirebaseJson json;
  json.set("worn", s.worn);
  json.set("strapFastened", s.strap);
  json.set("eyeClosedMs", (int)s.eyeClosedMs);
  json.set("alcohol", s.alcohol);
  json.set("head/x", s.head[0]);
  json.set("head/y", s.head[1]);
  json.set("head/z", s.head[2]);
  json.set("chin/x", s.chin[0]);
  json.set("chin/y", s.chin[1]);
  json.set("chin/z", s.chin[2]);
  json.set("peakG", s.peakG);
  json.set("button", s.button);
  json.set("phone", s.phone);
  json.set("jawControl", s.jawControl);
  json.set("gesture", s.gesture);
  json.set("uptimeS", (int)(millis() / 1000));  // changes every write, so the page can tell the helmet is alive

  if (Firebase.RTDB.setJSON(&fbdo, TELEMETRY_PATH, &json)) {
    wifiOnline = true;
  } else {
    wifiOnline = false;
    Serial.print("Failed to write telemetry: ");
    Serial.println(fbdo.errorReason());
  }
}

// The web page stores a text command at COMMAND_PATH. Run it once, then clear it.
void checkCommand() {
  if (Firebase.RTDB.getString(&fbdo, COMMAND_PATH)) {
    String cmd = fbdo.stringData();
    if (cmd == "buzzer") pendingCommand = 1;
    else return;
    Serial.print("Test command: ");
    Serial.println(cmd);
    Firebase.RTDB.setString(&fbdo, COMMAND_PATH, "");
  }
}

// Wi-Fi and Firebase run in their own task, so a slow network never delays the 400 Hz sensor reading.
void networkTask(void*) {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) {
    Serial.print(".");
    vTaskDelay(pdMS_TO_TICKS(500));
  }

  Serial.print("\nConnected with IP: ");
  Serial.println(WiFi.localIP());

  // Firebase configuration
  config.api_key = API_KEY;
  config.database_url = DATABASE_URL;
  auth.user.email = USER_EMAIL;
  auth.user.password = USER_PASSWORD;
  config.token_status_callback = tokenStatusCallback;
  config.timeout.serverResponse = 10 * 1000;

  Firebase.reconnectNetwork(true);
  fbdo.setResponseSize(2048);
  Firebase.begin(&config, &auth);

  uint8_t round = 0;
  for (;;) {
    if (Firebase.ready() && (millis() - lastPollMillis >= POLL_INTERVAL || lastPollMillis == 0)) {
      lastPollMillis = millis();
      sendTelemetry();
      if (++round % 3 == 0) checkCommand();   // look for a test command every third round
    } else if (!Firebase.ready()) {
      wifiOnline = false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// ======================= SCREEN POINTS AND SERIAL COMMANDS =======================

void loadCalibration() {
  prefs.begin("rider", false);
  acceptSet = prefs.isKey("ax") && prefs.isKey("ay");
  declineSet = prefs.isKey("dx") && prefs.isKey("dy");
  if (acceptSet) { acceptX = prefs.getShort("ax"); acceptY = prefs.getShort("ay"); }
  if (declineSet) { declineX = prefs.getShort("dx"); declineY = prefs.getShort("dy"); }
}

void printHelp() {
  Serial.println("--- Screen point setup (type a command and press Enter) ---");
  Serial.println("1. Pair the phone with \"Helmet Remote\". iPhone: turn AssistiveTouch on.");
  Serial.println("2. Open the driver app on the screen where the order pop-up shows its buttons.");
  Serial.println("home            move the pointer to the top-left corner");
  Serial.println("move X Y        move the pointer right X and down Y (counts), e.g. move 600 1800");
  Serial.println("click           click where the pointer is");
  Serial.println("save accept     remember the pointer position as the Accept button");
  Serial.println("save decline    remember the pointer position as the Decline button");
  Serial.println("test accept     go to the saved Accept point and tap it (same for decline)");
  Serial.println("show            print the saved points");
  Serial.println("clear           forget both points");
  Serial.println("debug on|off    turn the once-a-second sensor print on or off");
  Serial.println("Tip: do 'home', then 'move' in steps and look at the phone until the pointer is on the button.");
}

void printPoints() {
  Serial.printf("Accept:  %s", acceptSet ? "" : "not set\n");
  if (acceptSet) Serial.printf("x=%d y=%d\n", acceptX, acceptY);
  Serial.printf("Decline: %s", declineSet ? "" : "not set\n");
  if (declineSet) Serial.printf("x=%d y=%d\n", declineX, declineY);
}

void handleCommand(char* line) {
  while (*line == ' ') line++;
  int len = strlen(line);
  while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\r')) line[--len] = '\0';
  if (len == 0) return;
  int a = 0, b = 0;

  if (strcmp(line, "help") == 0) printHelp();
  else if (strcmp(line, "home") == 0) {
    if (!phone.homePointer()) Serial.println("Phone not linked, or the pointer is still moving.");
  } else if (sscanf(line, "move %d %d", &a, &b) == 2) {
    if (!phone.movePointer(a, b)) Serial.println("Phone not linked, or the pointer is still moving.");
  } else if (strcmp(line, "click") == 0) {
    if (!phone.clickPointer()) Serial.println("Phone not linked, or the pointer is still moving.");
  } else if (strcmp(line, "save accept") == 0) {
    acceptX = phone.pointerX(); acceptY = phone.pointerY(); acceptSet = true;
    prefs.putShort("ax", acceptX); prefs.putShort("ay", acceptY);
    Serial.printf("Accept point saved: x=%d y=%d\n", acceptX, acceptY);
  } else if (strcmp(line, "save decline") == 0) {
    declineX = phone.pointerX(); declineY = phone.pointerY(); declineSet = true;
    prefs.putShort("dx", declineX); prefs.putShort("dy", declineY);
    Serial.printf("Decline point saved: x=%d y=%d\n", declineX, declineY);
  } else if (strcmp(line, "test accept") == 0) {
    if (!acceptSet) Serial.println("Accept point is not set.");
    else if (!phone.tapAt(acceptX, acceptY)) Serial.println("Phone not linked, or the pointer is still moving.");
  } else if (strcmp(line, "test decline") == 0) {
    if (!declineSet) Serial.println("Decline point is not set.");
    else if (!phone.tapAt(declineX, declineY)) Serial.println("Phone not linked, or the pointer is still moving.");
  } else if (strcmp(line, "show") == 0) printPoints();
  else if (strcmp(line, "clear") == 0) {
    prefs.clear();
    acceptSet = declineSet = false;
    Serial.println("Both screen points cleared.");
  } else if (strcmp(line, "debug on") == 0) debugPrint = true;
  else if (strcmp(line, "debug off") == 0) debugPrint = false;
  else Serial.println("Unknown command. Type help.");
}

// Collects characters from the Serial Monitor until Enter, then runs the command.
void pollSerial() {
  static char buf[48];
  static int n = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      buf[n] = '\0';
      n = 0;
      handleCommand(buf);
    } else if (n < (int)sizeof(buf) - 1) {
      buf[n++] = c;
    }
  }
}

// ======================= SETUP AND LOOP =======================

void setup() {
  Serial.begin(115200);

  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, (BUZZER_ACTIVE_LOW && !BUZZER_PASSIVE) ? HIGH : LOW);  // buzzer off
  pinMode(PIN_HALL, INPUT_PULLUP);
  pinMode(PIN_WORN, INPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  analogReadResolution(12);

  Wire.setPins(PIN_SDA1, PIN_SCL1);
  oled.begin();                       // also starts the first I2C bus
  Wire.setClock(400000);
  Wire1.begin(PIN_SDA2, PIN_SCL2, 400000);

  oled.clearBuffer();
  oled.setFont(u8g2_font_7x13B_tr);
  oled.drawStr(0, 14, "Helmet monitor");
  oled.setFont(u8g2_font_6x12_tr);
  oled.drawStr(0, 32, "Starting...");
  oled.sendBuffer();

  bool headOk = headSensor.begin(Wire);
  bool chinOk = chinSensor.begin(Wire1);
  Serial.printf("Head ADXL345: %s, chin ADXL345: %s\n", headOk ? "found" : "NOT FOUND", chinOk ? "found" : "NOT FOUND");
  if (!headOk || !chinOk) {
    oled.clearBuffer();
    oled.setFont(u8g2_font_7x13B_tr);
    oled.drawStr(0, 14, "Jaw control off");
    oled.setFont(u8g2_font_6x12_tr);
    oled.drawStr(0, 32, headOk ? "Chin sensor missing" : "Head sensor missing");
    oled.drawStr(0, 46, "Check the wiring");
    oled.sendBuffer();
    delay(3000);
  }

  sharedLock = xSemaphoreCreateMutex();
  loadCalibration();
  jaw.cfg.onG = JAW_ON_G;
  jaw.cfg.offG = JAW_OFF_G;
  phone.begin(BLE_NAME);  // start Bluetooth before Wi-Fi
  xTaskCreatePinnedToCore(networkTask, "wifi", 24576, nullptr, 1, nullptr, 0);
  Serial.println("Type help for the Accept / Decline screen point setup.");
}

void loop() {
  static uint32_t tAccel = 0, tInputs = 0, tSlow = 0, tOut = 0, tOled = 0, tDebug = 0;
  uint32_t now = millis();

  phone.update(now);   // sends the next mouse report of a screen tap, if one is due
  pollSerial();
  static bool wasPointerBusy = false;
  if (wasPointerBusy && !phone.busy()) Serial.printf("Pointer at x=%d y=%d (counts from the top-left corner)\n", phone.pointerX(), phone.pointerY());
  wasPointerBusy = phone.busy();

  if (now - tAccel >= 10) { tAccel = now; readAccelerometers(now); }
  if (now - tInputs >= 50) { tInputs = now; readDigitalInputs(now); }
  if (now - tSlow >= 200) { tSlow = now; readSlowInputs(now); }
  if (now - tOut >= 50) {
    tOut = now;
    updateStatus(now);
    publishToShared();
    driveOutputs(now);
  }
  if (now - tOled >= 250) { tOled = now; drawOled(now); }

  if (debugPrint && now - tDebug >= 1000) {
    tDebug = now;
    Serial.printf("worn=%d strap=%d eyeRaw=%d eyeClosedMs=%lu mqRaw=%d head=(%.2f,%.2f,%.2f) chin=(%.2f,%.2f,%.2f) wifi=%d phone=%d jawMax=%.3f status=%s\n",
                  worn, strapFastened, eyeRaw, (unsigned long)eyeClosedMs, mqRaw,
                  hx, hy, hz, cx, cy, cz, (int)wifiOnline, (int)phone.connected(), jawPeakWindow, title);
    jawPeakWindow = 0;
  }
}