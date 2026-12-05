#include <SPI.h>
#include <MFRC522.h>
#include <Servo.h>
#include <EEPROM.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include <avr/pgmspace.h>

// ================== CAU HINH ==================
#define MAX_CARDS 20

// --- OTP (1 lan, het han 30 giay) ---
#define OTP_LEN 6
#define OTP_TTL_MS 30000UL // 30s
#define MAX_OTPS 10

// ⚠️ DOI VI TRI OTP LEN CAO de KHONG DE len PASS_* (PASS o ~140)
#define OTP_COUNT_ADDR 200
#define OTP_START_ADDR 201

// Layout 1 record OTP:
// [0..5] : 6 ky tu OTP
// [6] : used flag (0/1)
// [7..10]: timestamp (uint32_t millis khi tao)
#define OTP_USED_OFF (OTP_LEN)
#define OTP_TIME_OFF (OTP_LEN + 1)
#define OTP_REC_SIZE (OTP_LEN + 1 + 4) // 11 bytes/record

// --- Admin password (bao mat hon) ---
#define PASS_SALT_ADDR 140
#define PASS_HASH_ADDR 144
#define PASS_INIT_FLAG_ADDR 148
#define PASS_INIT_FLAG_VAL 0xA5
#define PASS_MIN_LEN 8 // DOI MK: bat buoc >= 8 khi doi

// --- Lockout ---
#define FAIL_LIMIT_1 3
#define FAIL_LIMIT_2 6
#define LOCK_MS_1 30000UL  // 30s
#define LOCK_MS_2 120000UL // 2m

// --- BUZZER ---
#define BUZZER_PIN A3 // coi (+)->5V, coi (-)->A3

// --- NUT VAT LY DONG CUA ---
#define BTN_CLOSE_PIN A2

// ================== RFID ==================
#define SS_PIN 10
#define RST_PIN A0
MFRC522 rfid(SS_PIN, RST_PIN);

// ================== SERVO ==================
#define SERVO_PIN A1
Servo myServo;

// ================== LCD ==================
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ================== KEYPAD ==================
const byte ROWS = 4;
const byte COLS = 4;

char keys[ROWS][COLS] = {
  {'1','2','3','A'},
  {'4','5','6','B'},
  {'7','8','9','C'},
  {'*','0','#','D'}
};

byte rowPins[ROWS] = {9, 8, 7, 6};
byte colPins[COLS] = {5, 4, 3, 2};

Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ================== MAN HINH ==================
enum ScreenState { HOME, DUNG, SAI };
ScreenState manHinh = HOME;

// ================== BIEN LOCKOUT ==================
uint8_t failCount = 0;
unsigned long lockUntil = 0;

// ================== SERIAL GATEWAY (UNO <-> ESP32) ==================
void sendLog(const String& msg) {
  Serial.print(F("LOG "));
  Serial.println(msg);
}

void sendLogDyn(const String& msg) {
  Serial.print(F("LOG "));
  Serial.println(msg);
}

void sendLogF(const __FlashStringHelper* msg) {
  Serial.print(F("LOG "));
  Serial.println(msg);
}

void sendLogPrefixNum(const __FlashStringHelper* prefix, long num) {
  Serial.print(F("LOG "));
  Serial.print(prefix);
  Serial.println(num);
}

void sendLogPrefixStr(const __FlashStringHelper* prefix, const String& s) {
  Serial.print(F("LOG "));
  Serial.print(prefix);
  Serial.println(s);
}

String _cmdLine;

bool webEnrollMode = false; // true: web đã gửi ENROLL, UNO sẽ add thẻ khi quẹt tiếp theo

// ================== DOOR SCHEDULE (WEB) ==================
bool doorSchedActive = false;
unsigned long doorSchedAt = 0;      // millis() thời điểm phải mở
unsigned long doorSchedDelayMs = 0; // để log/debug

static inline bool timeReached(unsigned long now, unsigned long target) {
  return (long)(now - target) >= 0;
}

// ================== HELPER UID ==================
String uid4ToHex(const byte uid[4]) {
  const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(8);
  for (int i = 0; i < 4; i++) {
    out += hex[(uid[i] >> 4) & 0x0F];
    out += hex[uid[i] & 0x0F];
  }
  return out;
}

// ================== EEPROM U32 ==================
static inline void eepromWriteU32(int addr, uint32_t v) {
  EEPROM.write(addr + 0, (uint8_t)(v & 0xFF));
  EEPROM.write(addr + 1, (uint8_t)((v >> 8) & 0xFF));
  EEPROM.write(addr + 2, (uint8_t)((v >> 16) & 0xFF));
  EEPROM.write(addr + 3, (uint8_t)((v >> 24) & 0xFF));
}
static inline uint32_t eepromReadU32(int addr) {
  uint32_t v = 0;
  v |= (uint32_t)EEPROM.read(addr + 0);
  v |= (uint32_t)EEPROM.read(addr + 1) << 8;
  v |= (uint32_t)EEPROM.read(addr + 2) << 16;
  v |= (uint32_t)EEPROM.read(addr + 3) << 24;
  return v;
}

// ================== HASH (FNV-1a + SALT) ==================
uint32_t fnv1a32_with_salt(const String &s, const uint8_t salt[4]) {
  uint32_t h = 2166136261UL;
  for (uint8_t i = 0; i < 4; i++) {
    h ^= salt[i];
    h *= 16777619UL;
  }
  for (uint16_t i = 0; i < s.length(); i++) {
    h ^= (uint8_t)s[i];
    h *= 16777619UL;
  }
  return h;
}

// ================== BUZZER (ACTIVE) ==================
void buzzerOff() { digitalWrite(BUZZER_PIN, HIGH); }
void buzzerOn() { digitalWrite(BUZZER_PIN, LOW); }

void bipMoCua() {
  buzzerOn(); delay(120); buzzerOff(); delay(80);
  buzzerOn(); delay(120); buzzerOff();
}

// ===== THEM MOI: COI TIT TIT TIT LIEN TUC NEU CUA MO QUA 30 GIAY =====
bool doorWarnActive = false;
unsigned long doorWarnAt = 0;
const unsigned long DOOR_WARN_MS = 30000UL; // 30 giây

bool alarmActive = false;
bool alarmState = false;
unsigned long lastAlarmToggle = 0;

void alarmStart() {
  alarmActive = true;
  alarmState = false;
  lastAlarmToggle = millis();
  buzzerOff();
}

void alarmStop() {
  alarmActive = false;
  alarmState = false;
  buzzerOff();
}

void alarmUpdate() {
  if (!alarmActive) return;

  unsigned long now = millis();

  if (alarmState) {
    if (now - lastAlarmToggle >= 150UL) {
      alarmState = false;
      lastAlarmToggle = now;
      buzzerOff();
    }
  } else {
    if (now - lastAlarmToggle >= 150UL) {
      alarmState = true;
      lastAlarmToggle = now;
      buzzerOn();
    }
  }
}

// ================== LCD ==================
void hienHome() {
  lcd.clear();
  lcd.print(F("Quet the..."));
  lcd.setCursor(0, 1);
  lcd.print(F("OTP:* Admin:A"));
  manHinh = HOME;
}
void hienDung() { lcd.clear(); lcd.print(F("The dung")); manHinh = DUNG; }
void hienSai()  { lcd.clear(); lcd.print(F("The sai"));  manHinh = SAI;  }

// ================== SERVO ==================
bool doorIsOpen = false;

// THEM MOI: auto close khong chan
bool autoCloseActive = false;
unsigned long autoCloseAt = 0;

void moCua() {
  bipMoCua();
  myServo.write(90);
  autoCloseActive = true;
  autoCloseAt = millis() + 60000UL; // 1 phut
  sendLog(F("DOOR_OPEN_RFID"));

  // THEM MOI: bat dau dem 2 phut de canh bao neu chua dong
  alarmStop();
  doorWarnActive = true;
  doorWarnAt = millis() + DOOR_WARN_MS;
}

void moCua999() {
  bipMoCua();
  myServo.write(90);
  autoCloseActive = false; // mo va giu
  sendLog(F("DOOR_OPEN_RFID"));

  // THEM MOI: bat dau dem 2 phut de canh bao neu chua dong
  alarmStop();
  doorWarnActive = true;
  doorWarnAt = millis() + DOOR_WARN_MS;
}

void dongCua() {
  myServo.write(0);
  autoCloseActive = false;

  // THEM MOI: tat canh bao khi dong cua
  alarmStop();
  doorWarnActive = false;

  sendLog(F("DOOR_CLOSED_LOCAL"));
}

// ================== INPUT HELPER ==================
bool isAllowedAdminChar(char k) {
  return (k >= '0' && k <= '9') || (k >= 'A' && k <= 'D');
}
bool isAllowedOtpChar(char k) {
  return (k >= '0' && k <= '9');
}

// - Enter: '#'
// - Cancel: 'C'
// - Backspace: 'D'
bool readMaskedInput(String &out, uint8_t maxLen, bool (*allowed)(char), bool showMask = true) {
  out = "";

  auto redraw = [&]() {
    lcd.setCursor(0, 1);
    lcd.print(F("                "));
    lcd.setCursor(0, 1);

    int start = 0;
    if (out.length() > 16) start = out.length() - 16;

    for (int i = start; i < (int)out.length(); i++) {
      if (showMask) lcd.print('*');
      else lcd.print(out[i]);
    }
  };

  redraw();

  while (true) {
    char k = keypad.getKey();
    if (!k) continue;

    if (k == 'C') return false;
    if (k == '#') return true;

    if (k == 'D' && out.length() > 0) {
      out.remove(out.length() - 1);
      redraw();
      continue;
    }

    if (allowed(k) && out.length() < maxLen) {
      out += k;
      redraw();
    }
  }
}

// ================== LIVE INPUT ==================
typedef bool (*InputValidator)(const String &cur, String &err);

bool readMaskedInputLive(
  String &out,
  uint8_t maxLen,
  bool (*allowed)(char),
  const __FlashStringHelper *promptLine0,
  bool showMask,
  InputValidator validator
) {
  out = "";

  auto drawPrompt = [&]() {
    lcd.setCursor(0, 0);
    lcd.print(F("                "));
    lcd.setCursor(0, 0);
    lcd.print(promptLine0);
  };

  auto drawInput = [&]() {
    lcd.setCursor(0, 1);
    lcd.print(F("                "));
    lcd.setCursor(0, 1);

    int start = 0;
    if (out.length() > 16) start = out.length() - 16;

    for (int i = start; i < (int)out.length(); i++) {
      if (showMask) lcd.print('*');
      else lcd.print(out[i]);
    }
  };

  auto flashError = [&](const String &msg) {
    lcd.setCursor(0, 0);
    lcd.print(F("                "));
    lcd.setCursor(0, 0);
    String m = msg;
    if (m.length() > 16) m = m.substring(0, 16);
    lcd.print(m);
    delay(900);
    drawPrompt();
    drawInput();
  };

  drawPrompt();
  drawInput();

  while (true) {
    char k = keypad.getKey();
    if (!k) continue;

    if (k == 'C') return false;

    if (k == 'D') {
      if (out.length() > 0) {
        out.remove(out.length() - 1);
        drawInput();
      }
      continue;
    }

    if (k == '#') {
      if (!validator) return true;

      String err;
      bool ok = validator(out, err);
      if (ok) return true;

      if (err.length() == 0) err = F("Mat khau yeu");
      flashError(err);

      out = "";
      drawInput();
      continue;
    }

    if (allowed(k) && out.length() < maxLen) {
      out += k;
      drawInput();
    }
  }
}

// ================== ADMIN PASS ==================
void readSalt(uint8_t salt[4]) {
  for (uint8_t i = 0; i < 4; i++) salt[i] = EEPROM.read(PASS_SALT_ADDR + i);
}
void writeSalt(const uint8_t salt[4]) {
  for (uint8_t i = 0; i < 4; i++) EEPROM.write(PASS_SALT_ADDR + i, salt[i]);
}
uint32_t readPassHash() { return eepromReadU32(PASS_HASH_ADDR); }
void writePassHash(uint32_t h) { eepromWriteU32(PASS_HASH_ADDR, h); }

// ================== FILTER MAT KHAU YEU ==================
bool isAllSameChar(const String &s) {
  if (s.length() == 0) return false;
  for (uint16_t i = 1; i < s.length(); i++) if (s[i] != s[0]) return false;
  return true;
}
bool isMonotonicStep(const String &s, int step) {
  if (s.length() < 4) return false;
  for (uint16_t i = 1; i < s.length(); i++) {
    if ((int)s[i] - (int)s[i - 1] != step) return false;
  }
  return true;
}
bool isRepeatedPattern(const String &s) {
  uint16_t n = s.length();
  if (n < 4) return false;

  for (uint16_t p = 1; p <= n / 2; p++) {
    if (n % p != 0) continue;
    bool ok = true;
    for (uint16_t i = p; i < n; i++) {
      if (s[i] != s[i % p]) { ok = false; break; }
    }
    if (ok) return true;
  }
  return false;
}

const char w0[] PROGMEM = "12345678";
const char w1[] PROGMEM = "00000000";
const char w2[] PROGMEM = "11111111";
const char w3[] PROGMEM = "22222222";
const char w4[] PROGMEM = "AAAAAAAA";
const char w5[] PROGMEM = "ABCD1234";
const char w6[] PROGMEM = "ABCDABCD";
const char w7[] PROGMEM = "12341234";
const char w8[] PROGMEM = "12121212";
const char w9[] PROGMEM = "ABABABAB";
const char w10[] PROGMEM = "87654321";
const char w11[] PROGMEM = "01234567";

const char* const weakList[] PROGMEM = {
  w0,w1,w2,w3,w4,w5,w6,w7,w8,w9,w10,w11
};

bool isTooCommonWeak(const String &s) {
  char buf[17];
  s.toCharArray(buf, sizeof(buf));

  for (uint8_t i = 0; i < (sizeof(weakList)/sizeof(weakList[0])); i++) {
    const char* p = (const char*)pgm_read_ptr(&weakList[i]);
    if (strcmp_P(buf, p) == 0) return true;
  }
  return false;
}

bool isStrongAdminPass(const String &s) {
  if (s.length() < PASS_MIN_LEN) return false;

  bool hasDigit = false, hasLetter = false;
  for (uint16_t i = 0; i < s.length(); i++) {
    if (s[i] >= '0' && s[i] <= '9') hasDigit = true;
    if (s[i] >= 'A' && s[i] <= 'D') hasLetter = true;
    if (!isAllowedAdminChar(s[i])) return false;
  }
  if (!hasDigit || !hasLetter) return false;

  if (isTooCommonWeak(s)) return false;
  if (isAllSameChar(s)) return false;
  if (isMonotonicStep(s, +1) || isMonotonicStep(s, -1)) return false;
  if (isRepeatedPattern(s)) return false;

  return true;
}

bool validateNewAdminPass(const String &cur, String &err) {
  err = "";

  if (cur.length() < PASS_MIN_LEN) { err = F(">=8 ky tu"); return false; }
  if (cur == "REPLACE_WITH_LOCAL_PASSWORD") { err = F("Khong dung 1234"); return false; }

  if (!isStrongAdminPass(cur)) {
    if (isAllSameChar(cur)) err = F("Lap 1 ky tu");
    else if (isMonotonicStep(cur, +1) || isMonotonicStep(cur, -1)) err = F("Tranh tang/giam");
    else if (isRepeatedPattern(cur)) err = F("Tranh lap chuoi");
    else if (isTooCommonWeak(cur)) err = F("MK qua pho bien");
    else err = F("MK yeu");
    return false;
  }
  return true;
}

void initAdminPassIfNeeded() {
  if (EEPROM.read(PASS_INIT_FLAG_ADDR) == PASS_INIT_FLAG_VAL) return;

  randomSeed(micros());
  uint8_t salt[4];
  for (uint8_t i = 0; i < 4; i++) salt[i] = (uint8_t)random(0, 256);
  writeSalt(salt);

  String defPass = "REPLACE_WITH_LOCAL_PASSWORD";
  uint32_t h = fnv1a32_with_salt(defPass, salt);
  writePassHash(h);

  EEPROM.write(PASS_INIT_FLAG_ADDR, PASS_INIT_FLAG_VAL);
}

void showLockRemaining() {
  unsigned long now = millis();
  if (now >= lockUntil) return;
  unsigned long ms = lockUntil - now;
  unsigned long sec = (ms + 999) / 1000;

  lcd.clear();
  lcd.print(F("Bi khoa!"));
  lcd.setCursor(0, 1);
  lcd.print(F("Con "));
  lcd.print(sec);
  lcd.print(F("s"));
  delay(800);
}

bool kiemTraMK() {
  if (millis() < lockUntil) {
    showLockRemaining();
    return false;
  }

  uint8_t salt[4];
  readSalt(salt);
  uint32_t storedHash = readPassHash();

  while (true) {
    if (millis() < lockUntil) {
      showLockRemaining();
      return false;
    }

    lcd.clear();
    lcd.print(F("MK admin:"));
    lcd.setCursor(0, 1);

    String in;
    bool ok = readMaskedInput(in, 16, isAllowedAdminChar, true);
    if (!ok) return false;

    if (in != "REPLACE_WITH_LOCAL_PASSWORD" && in.length() < PASS_MIN_LEN) {
      lcd.clear();
      lcd.print(F("MK qua ngan"));
      delay(1200);
      continue;
    }

    uint32_t h = fnv1a32_with_salt(in, salt);

    if (h == storedHash) {
      failCount = 0;
      lockUntil = 0;
      lcd.clear();
      lcd.print(F("MK dung"));
      delay(800);
      return true;
    } else {
      failCount++;
      lcd.clear();
      lcd.print(F("MK sai"));
      delay(900);

      if (failCount >= FAIL_LIMIT_2) lockUntil = millis() + LOCK_MS_2;
      else if (failCount >= FAIL_LIMIT_1) lockUntil = millis() + LOCK_MS_1;
    }
  }
}

void doiMK() {
  if (!kiemTraMK()) return;

  String moi;
  bool ok1 = readMaskedInputLive(
    moi,
    16,
    isAllowedAdminChar,
    F("MK moi:"),
    true,
    validateNewAdminPass
  );
  if (!ok1) return;

  lcd.clear();
  lcd.print(F("Nhap lai:"));
  lcd.setCursor(0, 1);

  String xn;
  bool ok2 = readMaskedInput(xn, 16, isAllowedAdminChar, true);
  if (!ok2) return;

  if (moi != xn) {
    lcd.clear();
    lcd.print(F("Khong khop"));
    delay(1500);
    return;
  }

  randomSeed(micros());
  uint8_t salt[4];
  for (uint8_t i = 0; i < 4; i++) salt[i] = (uint8_t)random(0, 256);
  writeSalt(salt);

  uint32_t h = fnv1a32_with_salt(moi, salt);
  writePassHash(h);

  lcd.clear();
  lcd.print(F("Da doi MK"));
  delay(1500);

  sendLog(F("PASS_CHANGED_LOCAL"));
}

// ================== THE (4 BYTE) ==================
bool coThe(byte *uid) {
  byte dem = EEPROM.read(0);
  for (byte i = 0; i < dem; i++) {
    int a = 1 + i * 4;
    bool ok = true;
    for (byte j = 0; j < 4; j++)
      if (EEPROM.read(a + j) != uid[j]) { ok = false; break; }
    if (ok) return true;
  }
  return false;
}

void themThe() {
  lcd.clear();
  lcd.print(F("Quet the moi"));
  lcd.setCursor(0, 1);
  lcd.print(F("C=Huy"));

  while (true) {
    char k = keypad.getKey();
    if (k == 'C') return;
    if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) break;
  }

  if (coThe(rfid.uid.uidByte)) {
    lcd.clear();
    lcd.print(F("The da co"));
    delay(1500);
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
    return;
  }

  byte dem = EEPROM.read(0);
  if (dem >= MAX_CARDS) {
    lcd.clear();
    lcd.print(F("Bo nho day"));
    delay(1500);
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
    return;
  }

  int a = 1 + dem * 4;
  for (byte i = 0; i < 4; i++) EEPROM.write(a + i, rfid.uid.uidByte[i]);
  EEPROM.write(0, dem + 1);

  lcd.clear();
  lcd.print(F("Da them the"));
  delay(1500);

  sendLog(F("CARD_ADDED_LOCAL"));

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

void xoaThe() {
  byte dem = EEPROM.read(0);
  if (dem == 0) {
    lcd.clear();
    lcd.print(F("Khong co the"));
    delay(1500);
    return;
  }

  byte vt = 0, cu = 255;

  while (true) {
    if (vt != cu) {
      lcd.clear();
      lcd.print(F("The "));
      lcd.print(vt + 1);
      lcd.print(F("/"));
      lcd.print(dem);
      lcd.setCursor(0, 1);
      int a = 1 + vt * 4;
      for (byte i = 0; i < 4; i++) {
        byte b = EEPROM.read(a + i);
        if (b < 16) lcd.print(F("0"));
        lcd.print(b, HEX);
        lcd.print(' ');
      }
      cu = vt;
    }

    char k = keypad.getKey();
    if (!k) continue;

    if (k == '#') vt = (vt + 1) % dem;
    if (k == '*') vt = (vt == 0) ? dem - 1 : vt - 1;

    if (k == 'D') {
      if (!kiemTraMK()) return;

      for (byte i = vt; i < dem - 1; i++)
        for (byte j = 0; j < 4; j++)
          EEPROM.write(1 + i * 4 + j, EEPROM.read(1 + (i + 1) * 4 + j));

      EEPROM.write(0, dem - 1);
      lcd.clear();
      lcd.print(F("Da xoa"));
      delay(1500);

      sendLogPrefixNum(F("CARD_DELETED_LOCAL idx="), vt);

      return;
    }

    if (k == 'C') return;
  }
}

// ================== OTP ==================
uint8_t otpCount() {
  uint8_t c = EEPROM.read(OTP_COUNT_ADDR);
  if (c > MAX_OTPS) c = 0;
  return c;
}
void otpSetCount(uint8_t c) { EEPROM.write(OTP_COUNT_ADDR, c); }
int otpAddrByIndex(uint8_t idx) { return OTP_START_ADDR + idx * OTP_REC_SIZE; }

bool otpIsExpiredByTs(uint32_t createdTs, uint32_t nowTs) {
  return (uint32_t)(nowTs - createdTs) > OTP_TTL_MS;
}

void otpRemoveIndex(uint8_t idx) {
  uint8_t c = otpCount();
  if (idx >= c) return;

  for (uint8_t i = idx; i < c - 1; i++) {
    int dst = otpAddrByIndex(i);
    int src = otpAddrByIndex(i + 1);
    for (uint8_t j = 0; j < OTP_REC_SIZE; j++) {
      EEPROM.write(dst + j, EEPROM.read(src + j));
    }
  }
  otpSetCount(c - 1);
}

void otpCleanup() {
  uint32_t nowTs = millis();
  uint8_t i = 0;
  while (i < otpCount()) {
    int a = otpAddrByIndex(i);
    uint32_t createdTs = eepromReadU32(a + OTP_TIME_OFF);
    if (otpIsExpiredByTs(createdTs, nowTs)) otpRemoveIndex(i);
    else i++;
  }
}

bool otpExistsNotExpired(const String &otp) {
  otpCleanup();
  uint8_t c = otpCount();
  uint32_t nowTs = millis();

  for (uint8_t i = 0; i < c; i++) {
    int a = otpAddrByIndex(i);
    uint32_t createdTs = eepromReadU32(a + OTP_TIME_OFF);
    if (otpIsExpiredByTs(createdTs, nowTs)) continue;

    bool ok = true;
    for (uint8_t j = 0; j < OTP_LEN; j++) {
      if ((char)EEPROM.read(a + j) != otp[j]) { ok = false; break; }
    }
    if (ok) return true;
  }
  return false;
}

bool otpConsume(const String &otp) {
  otpCleanup();
  uint8_t c = otpCount();
  uint32_t nowTs = millis();

  for (uint8_t i = 0; i < c; i++) {
    int a = otpAddrByIndex(i);
    uint32_t createdTs = eepromReadU32(a + OTP_TIME_OFF);
    if (otpIsExpiredByTs(createdTs, nowTs)) continue;

    bool ok = true;
    for (uint8_t j = 0; j < OTP_LEN; j++) {
      if ((char)EEPROM.read(a + j) != otp[j]) { ok = false; break; }
    }
    if (ok) { otpRemoveIndex(i); return true; }
  }
  return false;
}

String genOtp6() {
  randomSeed(micros());
  uint32_t n = (uint32_t)random(0, 1000000);
  char buf[OTP_LEN + 1];
  buf[OTP_LEN] = '\0';
  for (int i = OTP_LEN - 1; i >= 0; i--) {
    buf[i] = char('0' + (n % 10));
    n /= 10;
  }
  return String(buf);
}

void otpCreateAndShow() {
  otpCleanup();

  uint8_t c = otpCount();
  if (c >= MAX_OTPS) {
    lcd.clear();
    lcd.print(F("OTP day bo nho"));
    delay(1500);
    return;
  }

  String otp;
  do { otp = genOtp6(); } while (otpExistsNotExpired(otp));

  int a = otpAddrByIndex(c);
  for (uint8_t j = 0; j < OTP_LEN; j++) EEPROM.write(a + j, (uint8_t)otp[j]);
  EEPROM.write(a + OTP_USED_OFF, 0);
  eepromWriteU32(a + OTP_TIME_OFF, (uint32_t)millis());
  otpSetCount(c + 1);

  lcd.clear();
  lcd.print(F("OTP:"));
  lcd.print(otp);
  lcd.setCursor(0, 1);
  lcd.print(F("30s 1=New D=Exit"));

  sendLogPrefixStr(F("OTP_CREATED_LOCAL "), otp);

  while (true) {
    otpCleanup();
    char k = keypad.getKey();
    if (!k) continue;
    if (k == '1') { otpCreateAndShow(); return; }
    if (k == 'D' || k == 'C') return;
  }
}

void otpClearAll() {
  otpSetCount(0);
  lcd.clear();
  lcd.print(F("Da xoa OTP"));
  delay(1200);
  sendLogF(F("OTP_CLEAR_ALL_LOCAL"));
}

void menuOTP() {
  otpCleanup();

  lcd.clear();
  lcd.print(F("1 TaoOTP 2 Xoa"));
  lcd.setCursor(0, 1);
  lcd.print(F("D Thoat"));

  while (true) {
    otpCleanup();
    char k = keypad.getKey();
    if (!k) continue;

    if (k == '1') { otpCreateAndShow(); return; }
    if (k == '2') { otpClearAll(); return; }
    if (k == 'D' || k == 'C') return;
  }
}

void nhapOTP() {
  otpCleanup();

  lcd.clear();
  lcd.print(F("Nhap OTP:"));
  lcd.setCursor(0, 1);

  String in;
  bool ok = readMaskedInput(in, OTP_LEN, isAllowedOtpChar, false);
  if (!ok) return;

  otpCleanup();

  if (in.length() != OTP_LEN) {
    lcd.clear();
    lcd.print(F("OTP khong du"));
    delay(1200);
    return;
  }

  if (otpConsume(in)) {
    lcd.clear();
    lcd.print(F("OTP dung"));
    delay(600);
    sendLogF(F("OTP_OK_LOCAL"));
    moCua();
  } else {
    lcd.clear();
    lcd.print(F("OTP sai/het han"));
    delay(1500);
    sendLogF(F("OTP_FAIL_LOCAL"));
  }
}

// ================== MENU ADMIN ==================
void menuAdmin() {
  lcd.clear();
  lcd.print(F("1Them 2Xoa 3OTP"));
  lcd.setCursor(0, 1);
  lcd.print(F("B DoiMK D Thoat"));

  while (true) {
    char k = keypad.getKey();
    if (!k) continue;

    if (k == '1') { themThe(); return; }
    if (k == '2') { xoaThe(); return; }
    if (k == '3') { menuOTP(); return; }
    if (k == 'B') { doiMK(); return; }
    if (k == 'D' || k == 'C') return;
  }
}

// ================== GATEWAY COMMAND HELPER ==================
String otpCreateReturn() {
  otpCleanup();
  uint8_t c = otpCount();
  if (c >= MAX_OTPS) return "";

  String otp;
  do { otp = genOtp6(); } while (otpExistsNotExpired(otp));

  int a = otpAddrByIndex(c);
  for (uint8_t j = 0; j < OTP_LEN; j++) EEPROM.write(a + j, (uint8_t)otp[j]);
  EEPROM.write(a + OTP_USED_OFF, 0);
  eepromWriteU32(a + OTP_TIME_OFF, (uint32_t)millis());
  otpSetCount(c + 1);

  sendLogPrefixStr(F("OTP_CREATED_WEB "), otp);

  return otp;
}

bool addCardByUid4(const byte uid[4]) {
  if (coThe((byte*)uid)) return false;
  byte dem = EEPROM.read(0);
  if (dem >= MAX_CARDS) return false;

  int a = 1 + dem * 4;
  for (byte i = 0; i < 4; i++) EEPROM.write(a + i, uid[i]);
  EEPROM.write(0, dem + 1);
  sendLogF(F("CARD_ADDED_WEB"));
  return true;
}

bool deleteCardByIndexWeb(byte idx) {
  byte dem = EEPROM.read(0);
  if (idx >= dem) return false;

  for (byte i = idx; i < dem - 1; i++)
    for (byte j = 0; j < 4; j++)
      EEPROM.write(1 + i * 4 + j, EEPROM.read(1 + (i + 1) * 4 + j));

  EEPROM.write(0, dem - 1);
  sendLogPrefixNum(F("CARD_DELETED_WEB idx="), idx);

  return true;
}

bool verifyAdminPassDirect(const String& in) {
  uint8_t salt[4];
  readSalt(salt);
  uint32_t storedHash = readPassHash();
  uint32_t h = fnv1a32_with_salt(in, salt);
  return (h == storedHash);
}

// Giữ lại hàm cũ nếu sau này cần
bool changeAdminPassDirect(const String& oldPass, const String& newPass) {
  if (!verifyAdminPassDirect(oldPass)) return false;
  if (!isStrongAdminPass(newPass)) return false;

  randomSeed(micros());
  uint8_t salt[4];
  for (uint8_t i = 0; i < 4; i++) salt[i] = (uint8_t)random(0, 256);
  writeSalt(salt);

  uint32_t h = fnv1a32_with_salt(newPass, salt);
  writePassHash(h);

  sendLogF(F("PASS_CHANGED_WEB"));
  return true;
}

// ===== THÊM MỚI: SET PASS KHÔNG CẦN PASS CŨ =====
bool setAdminPassDirect(const String& newPass) {
  if (!isStrongAdminPass(newPass)) return false;

  randomSeed(micros());
  uint8_t salt[4];
  for (uint8_t i = 0; i < 4; i++) salt[i] = (uint8_t)random(0, 256);
  writeSalt(salt);

  uint32_t h = fnv1a32_with_salt(newPass, salt);
  writePassHash(h);

  return true;
}

void handleCmdLine(String line) {
  line.trim();
  if (line.length() == 0) return;

  if (line == "PING") {
    Serial.println(F("OK PONG"));
    return;
  }

  if (line == "OTP NEW") {
    String otp = otpCreateReturn();
    if (otp.length() == 0) Serial.println(F("ERR OTP_FULL"));
    else {
      Serial.print(F("OK OTP "));
      Serial.println(otp);
    }
    return;
  }

  if (line == "CARD ENROLL") {
    webEnrollMode = true;

    lcd.clear();
    lcd.print(F("ENROLL WEB"));
    lcd.setCursor(0, 1);
    lcd.print(F("Quet the moi"));

    Serial.println(F("OK ENROLL"));
    sendLogF(F("ENROLL_MODE_WEB_ON"));
    return;
  }

  if (line.startsWith("CARD DELIDX ")) {
    String s = line.substring(12);
    s.trim();
    int idx = s.toInt();
    bool ok = deleteCardByIndexWeb((byte)idx);
    Serial.println(ok ? F("OK") : F("ERR DEL_FAIL"));
    return;
  }

  // ===== THÊM MỚI: ĐỔI MẬT KHẨU TỪ WEB, KHÔNG CẦN PASS CŨ =====
  if (line.startsWith("PASS SET ")) {
    String newPass = line.substring(9);
    newPass.trim();

    if (newPass.length() == 0) {
      Serial.println(F("ERR ARG"));
      return;
    }

    if (!isStrongAdminPass(newPass)) {
      Serial.println(F("ERR WEAK_PASS"));
      sendLogF(F("PASS_SET_WEB_WEAK"));
      return;
    }

    bool ok = setAdminPassDirect(newPass);
    if (ok) {
      Serial.println(F("OK"));
      sendLogF(F("PASS_SET_WEB_OK"));
    } else {
      Serial.println(F("ERR CHANGE_FAIL"));
      sendLogF(F("PASS_SET_WEB_FAIL"));
    }
    return;
  }

  if (line == "DOOR OPENNOW") {
    Serial.println(F("OK"));
    sendLog(F("DOOR_OPENNOW_WEB"));
    moCua999();
    return;
  }

  if (line.startsWith("DOOR SCHED ")) {
    String rest = line.substring(10);
    rest.trim();

    long m = 0, s = 0;
    int sp = rest.indexOf(' ');

    if (sp < 0) {
      m = rest.toInt();
    } else {
      m = rest.substring(0, sp).toInt();
      s = rest.substring(sp + 1).toInt();
    }

    if (m < 0) m = 0;
    if (s < 0) s = 0;

    unsigned long ms = (unsigned long)m * 60000UL + (unsigned long)s * 1000UL;

    if (ms == 0) {
      Serial.println(F("ERR ARG"));
      sendLog(F("DOOR_SCHED_BADARG"));
      return;
    }

    doorSchedActive = true;
    doorSchedDelayMs = ms;
    doorSchedAt = millis() + ms;

    Serial.println(F("OK"));
    sendLog(F("DOOR_SCHED_SET"));
    return;
  }

  if (line == "DOOR CANCEL") {
    doorSchedActive = false;
    Serial.println(F("OK"));
    sendLog(F("DOOR_SCHED_CANCEL"));
    return;
  }

  if (line == "DOOR CLOSE") {
    dongCua();
    Serial.println(F("OK"));
    sendLog(F("DOOR_CLOSE_WEB"));
    return;
  }

  Serial.println(F("ERR UNKNOWN"));
}

void pollSerialCommands() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n') {
      _cmdLine.trim();
      if (_cmdLine.length() > 0) handleCmdLine(_cmdLine);
      _cmdLine = "";
    } else if (c != '\r') {
      _cmdLine += c;
      if (_cmdLine.length() > 180) _cmdLine = "";
    }
  }
}

// ================== SETUP ==================
void setup() {
  Serial.begin(9600);
  sendLogF(F("UNO_BOOT"));

  SPI.begin();
  rfid.PCD_Init();

  myServo.attach(SERVO_PIN);
  myServo.write(0);

  lcd.init();
  lcd.backlight();

  pinMode(BUZZER_PIN, OUTPUT);
  buzzerOff();

  pinMode(BTN_CLOSE_PIN, INPUT_PULLUP);

  initAdminPassIfNeeded();
  otpCleanup();
  hienHome();
}

// ================== LOOP ==================
void loop() {
  pollSerialCommands();
  alarmUpdate();

  // THEM MOI: nut vat ly dong cua ngay
  static bool lastBtnReading = HIGH;
  static bool btnStableState = HIGH;
  static unsigned long lastBtnChangeMs = 0;

  bool btnReading = digitalRead(BTN_CLOSE_PIN);

  if (btnReading != lastBtnReading) {
    lastBtnChangeMs = millis();
    lastBtnReading = btnReading;
  }

  if ((millis() - lastBtnChangeMs) > 30) {
    if (btnStableState != btnReading) {
      btnStableState = btnReading;

      if (btnStableState == LOW) {
        doorSchedActive = false;
        dongCua();
        sendLogF(F("DOOR_CLOSE_BUTTON"));
        lcd.clear();
        lcd.print(F("Dong cua ngay"));
        lcd.setCursor(0, 1);
        lcd.print(F("Bang nut vat ly"));
        delay(800);
        hienHome();
      }
    }
  }

  // THEM MOI: tu dong dong cua sau 1 phut
  if (autoCloseActive && timeReached(millis(), autoCloseAt)) {
    dongCua();
    sendLogF(F("DOOR_AUTO_CLOSED"));
    hienHome();
  }

  // ===== THEM MOI: SAU 30 GIAY CHUA DONG THI COI KEU TIT TIT =====
  if (doorWarnActive && timeReached(millis(), doorWarnAt)) {
    doorWarnActive = false;
    alarmStart();

    sendLog(F("DOOR_TOO_LONG_ALARM"));

    lcd.clear();
    lcd.print(F("Canh bao!"));
    lcd.setCursor(0, 1);
    lcd.print(F("Cua mo qua lau"));
  }

  if (doorSchedActive && timeReached(millis(), doorSchedAt)) {
    doorSchedActive = false;
    sendLog(F("DOOR_SCHED_FIRE"));
    moCua999();
    hienHome();
  }

  static unsigned long lastOtpClean = 0;
  if (millis() - lastOtpClean >= 500UL) {
    otpCleanup();
    lastOtpClean = millis();
  }

  char key = keypad.getKey();

  if (key == '*') {
    nhapOTP();
    hienHome();
  }

  if (key == 'A') {
    if (kiemTraMK()) menuAdmin();
    hienHome();
  }

  if (!rfid.PICC_IsNewCardPresent()) return;
  if (!rfid.PICC_ReadCardSerial()) return;

  byte uid4[4];
  uid4[0] = rfid.uid.uidByte[0];
  uid4[1] = rfid.uid.uidByte[1];
  uid4[2] = rfid.uid.uidByte[2];
  uid4[3] = rfid.uid.uidByte[3];
  String uidHex = uid4ToHex(uid4);

  if (webEnrollMode) {
    bool ok = addCardByUid4(uid4);
    if (ok) {
      lcd.clear();
      lcd.print(F("Da them the"));
      lcd.setCursor(0, 1);
      lcd.print(uidHex);

      sendLogF(F("CARD_ADDED_WEB"));
      Serial.print(F("OK UID "));
      Serial.println(uidHex);
    } else {
      lcd.clear();
      lcd.print(F("The da co"));
      Serial.println(F("ERR ADD_FAIL"));
    }

    webEnrollMode = false;
    sendLogF(F("ENROLL_MODE_WEB_OFF"));

    delay(1500);
    hienHome();

    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
    return;
  }

  if (coThe(rfid.uid.uidByte)) {
    hienDung();
    sendLogPrefixStr(F("RFID_OK UID="), uidHex);
    moCua();
  } else {
    hienSai();
    sendLogPrefixStr(F("RFID_FAIL UID="), uidHex);
    delay(1500);
  }

  hienHome();
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}
