#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <SPIFFS.h>
#include <time.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <SinricPro.h>
#include <SinricProSwitch.h>

// ================= CẤU HÌNH =================
const char* WIFI_SSID = "REPLACE_WIFI_SSID";
const char* WIFI_PASS = "REPLACE_WIFI_PASS";
const char* WEB_USER  = "REPLACE_WEB_USER";
const char* WEB_PASS  = "REPLACE_WEB_PASS";

// ================= SINRIC PRO =================
#define APP_KEY        "REPLACE_APP_KEY"
#define APP_SECRET     "REPLACE_APP_SECRET"

#define DOOR_DEVICE_ID  "REPLACE_DOOR_DEVICE_ID"
#define FAN_DEVICE_ID   "REPLACE_FAN_DEVICE_ID"
#define LIGHT_DEVICE_ID "REPLACE_LIGHT_DEVICE_ID"

// ================= FIREBASE =================
const char* FIREBASE_HOST = "https://example.invalid";

// UART2 kết nối UNO (RX2=16, TX2=17)
HardwareSerial& UNO = Serial2;
AsyncWebServer server(80);
bool hasTime = false;

// ✅ CHỐNG RACE UART: khi API đang chờ response UNO -> loop KHÔNG được đọc UART
volatile bool serialBusy = false;

// ================= RELAY ĐÈN =================
#define RELAY_LIGHT 4

bool lightSchedOnActive = false;
bool lightSchedOffActive = false;
unsigned long lightSchedOnAt = 0;
unsigned long lightSchedOffAt = 0;

// ================= QUẠT MOTOR DC QUA L298 =================
#define FAN_IN1 26   // IN A
#define FAN_IN2 27   // IN B

bool fanRunning = false;
int fanSpeedPercent = 70; // 0..100

const unsigned long FAN_PWM_PERIOD_MS = 20; // giả PWM 20ms

// ================= NÚT VẬT LÝ =================
#define BTN_LIGHT 32
#define BTN_FAN   33

bool lastBtnLightReading = HIGH;
bool lastBtnFanReading   = HIGH;

bool btnLightStableState = HIGH;
bool btnFanStableState   = HIGH;

unsigned long lastDebounceLight = 0;
unsigned long lastDebounceFan   = 0;

const unsigned long DEBOUNCE_MS = 50;

// ================= TRẠNG THÁI CỬA =================
String doorStateText = "UNKNOWN";

// ================= PROTOTYPE =================
void appendLog(const String& msg);
String nowTimestamp();
bool isLightOn();
String pageHtml(String ip);
String filterLogs(time_t fromE, time_t toE, String q, bool hF, bool hT);

String jsonEscape(String s);
void firebasePushLog(const String& msg);
void firebaseUpdateStatus();

void toggleLight();
void toggleFan();
void handlePhysicalButtons();

void fanPinsOff();
void fanOnRaw();
void lightOn();
void lightOff();
void fanOn();
void fanOff();
void fanSetSpeed(int percent);

void reportSinricDoorState(bool isOpen);
void reportSinricLightState(bool isOn);
void reportSinricFanState(bool isOn);
void setupSinricPro();

// ================= FIREBASE HELPERS =================
String jsonEscape(String s) {
  s.replace("\\", "\\\\");
  s.replace("\"", "\\\"");
  s.replace("\n", "\\n");
  s.replace("\r", "");
  return s;
}

void firebasePushLog(const String& msg) {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String url = String(FIREBASE_HOST) + "/logs.json";

  String json = "{";
  json += "\"time\":\"" + jsonEscape(nowTimestamp()) + "\",";
  json += "\"message\":\"" + jsonEscape(msg) + "\",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\"";
  json += "}";

  http.begin(client, url);
  http.addHeader("Content-Type", "application/json");

  int httpCode = http.POST(json);
  Serial.print("[FB] push log code: ");
  Serial.println(httpCode);

  if (httpCode <= 0) {
    Serial.print("[FB] push log error: ");
    Serial.println(http.errorToString(httpCode));
  }

  http.end();
}

void firebaseUpdateStatus() {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String url = String(FIREBASE_HOST) + "/device_status.json";

  String json = "{";
  json += "\"light\":" + String(isLightOn() ? 1 : 0) + ",";
  json += "\"fanRunning\":" + String(fanRunning ? 1 : 0) + ",";
  json += "\"fanSpeed\":" + String(fanSpeedPercent) + ",";
  json += "\"doorState\":\"" + jsonEscape(doorStateText) + "\",";
  json += "\"lightSchedOnActive\":" + String(lightSchedOnActive ? 1 : 0) + ",";
  json += "\"lightSchedOffActive\":" + String(lightSchedOffActive ? 1 : 0) + ",";
  json += "\"wifiIp\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"updatedAt\":\"" + jsonEscape(nowTimestamp()) + "\"";
  json += "}";

  http.begin(client, url);
  http.addHeader("Content-Type", "application/json");

  int httpCode = http.PATCH(json);
  Serial.print("[FB] update status code: ");
  Serial.println(httpCode);

  if (httpCode <= 0) {
    Serial.print("[FB] update status error: ");
    Serial.println(http.errorToString(httpCode));
  }

  http.end();
}

// ================= SINRIC HELPERS =================
void reportSinricDoorState(bool isOpen) {
  if (WiFi.status() != WL_CONNECTED) return;
  SinricProSwitch &doorSwitch = SinricPro[DOOR_DEVICE_ID];
  doorSwitch.sendPowerStateEvent(isOpen);
}

void reportSinricLightState(bool isOn) {
  if (WiFi.status() != WL_CONNECTED) return;
  SinricProSwitch &lightSwitch = SinricPro[LIGHT_DEVICE_ID];
  lightSwitch.sendPowerStateEvent(isOn);
}

void reportSinricFanState(bool isOn) {
  if (WiFi.status() != WL_CONNECTED) return;
  SinricProSwitch &fanSwitch = SinricPro[FAN_DEVICE_ID];
  fanSwitch.sendPowerStateEvent(isOn);
}

// ================= ĐÈN =================
void lightOn() {
  digitalWrite(RELAY_LIGHT, HIGH);
  appendLog("LIGHT_ON");
  reportSinricLightState(true);
  firebaseUpdateStatus();
}

void lightOff() {
  digitalWrite(RELAY_LIGHT, LOW);
  appendLog("LIGHT_OFF");
  reportSinricLightState(false);
  firebaseUpdateStatus();
}

bool isLightOn() {
  return digitalRead(RELAY_LIGHT) == HIGH;
}

void toggleLight() {
  lightSchedOnActive = false;
  lightSchedOffActive = false;

  if (isLightOn()) lightOff();
  else lightOn();

  firebaseUpdateStatus();
}

// ================= QUẠT =================
void fanPinsOff() {
  digitalWrite(FAN_IN1, LOW);
  digitalWrite(FAN_IN2, LOW);
}

void fanOnRaw() {
  digitalWrite(FAN_IN1, HIGH);
  digitalWrite(FAN_IN2, LOW);
}

void fanOff() {
  fanRunning = false;
  fanPinsOff();
  appendLog("FAN_OFF");
  reportSinricFanState(false);
  firebaseUpdateStatus();
}

void fanOn() {
  fanRunning = true;
  appendLog("FAN_ON");
  reportSinricFanState(true);
  firebaseUpdateStatus();
}

void fanSetSpeed(int percent) {
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  fanSpeedPercent = percent;
  appendLog("FAN_SPEED=" + String(fanSpeedPercent));
  firebaseUpdateStatus();
}

void toggleFan() {
  if (fanRunning) fanOff();
  else fanOn();

  firebaseUpdateStatus();
}

// ================= NÚT VẬT LÝ =================
void handlePhysicalButtons() {
  // ===== NÚT ĐÈN =====
  bool readingLight = digitalRead(BTN_LIGHT);

  if (readingLight != lastBtnLightReading) {
    lastDebounceLight = millis();
    lastBtnLightReading = readingLight;
  }

  if ((millis() - lastDebounceLight) > DEBOUNCE_MS) {
    if (readingLight != btnLightStableState) {
      btnLightStableState = readingLight;

      if (btnLightStableState == LOW) {
        appendLog("BTN_LIGHT_PRESS");
        toggleLight();
      }
    }
  }

  // ===== NÚT QUẠT =====
  bool readingFan = digitalRead(BTN_FAN);

  if (readingFan != lastBtnFanReading) {
    lastDebounceFan = millis();
    lastBtnFanReading = readingFan;
  }

  if ((millis() - lastDebounceFan) > DEBOUNCE_MS) {
    if (readingFan != btnFanStableState) {
      btnFanStableState = readingFan;

      if (btnFanStableState == LOW) {
        appendLog("BTN_FAN_PRESS");
        toggleFan();
      }
    }
  }
}

// ================= HỆ THỐNG THỜI GIAN =================
void initTimeNTP() {
  setenv("TZ", "ICT-7", 1);
  tzset();
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");
  struct tm t;
  if (getLocalTime(&t, 5000)) hasTime = true;
}

String nowTimestamp() {
  struct tm t;
  if (getLocalTime(&t, 50)) {
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &t);
    return String(buf);
  }
  return "2026-01-01 00:00:00";
}

// ================= QUẢN LÝ LOG =================
void appendLog(const String& msg) {
  File f = SPIFFS.open("/log.txt", FILE_APPEND);
  if (f) {
    f.print(nowTimestamp());
    f.print(" | ");
    f.println(msg);
    f.flush();
    f.close();
  }

  Serial.println("[LOG] " + msg);
  firebasePushLog(msg);
}

String filterLogs(time_t fromE, time_t toE, String q, bool hF, bool hT) {
  File f = SPIFFS.open("/log.txt", FILE_READ);
  if (!f) return "Không có dữ liệu log.";
  q.toUpperCase();
  String out = "";

  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() < 19) continue;

    if (q.length() > 0) {
      String uline = line;
      uline.toUpperCase();
      if (uline.indexOf(q) < 0) continue;
    }

    if (hF || hT) {
      struct tm t;
      memset(&t, 0, sizeof(t));
      int Y, MO, D, H, MI, S;
      if (sscanf(line.c_str(), "%d-%d-%d %d:%d:%d", &Y, &MO, &D, &H, &MI, &S) == 6) {
        t.tm_year = Y - 1900;
        t.tm_mon  = MO - 1;
        t.tm_mday = D;
        t.tm_hour = H;
        t.tm_min  = MI;
        t.tm_sec  = S;
        time_t e = mktime(&t);
        if (hF && e < fromE) continue;
        if (hT && e > toE) continue;
      } else continue;
    }

    out += line + "\n";
  }

  f.close();
  return (out == "") ? "Không tìm thấy kết quả phù hợp." : out;
}

// ================= GIAO DIỆN WEB =================
String pageHtml(String ip) {
  return R"rawliteral(
<!DOCTYPE html><html><head><meta charset='utf-8'>
<meta name='viewport' content='width=device-width,initial-scale=1'>
<title>DOOR GATEWAY</title>
<link href='https://fonts.googleapis.com/css2?family=Inter:wght@400;600&display=swap' rel='stylesheet'>
<style>
  :root { --bg:#0d1117; --card:#161b22; --border:#30363d; --text:#c9d1d9; --accent:#2f81f7; --danger:#f85149;}
  body { font-family:'Inter',sans-serif; background:var(--bg); color:var(--text); margin:0; padding:15px; }
  .container { max-width:800px; margin:auto; }
  .card { background:var(--card); border:1px solid var(--border); border-radius:12px; padding:20px; margin-bottom:15px; }
  h2 { margin:0 0 10px 0; color:#fff; }
  .grid { display:grid; grid-template-columns:1fr 1fr; gap:10px; margin-bottom:10px; }
  input, button { width:100%; padding:12px; border-radius:8px; border:1px solid var(--border); background:#0d1117; color:#fff; box-sizing:border-box; outline:none; }
  button { background:var(--accent); border:none; font-weight:600; cursor:pointer; }
  button:hover { opacity:0.85; }
  .btn-dark { background:#30363d !important; }
  .btn-danger { background:var(--danger) !important; }
  pre { background:#010409; padding:15px; border-radius:8px; border:1px solid var(--border); color:#7ee787; font-size:13px; max-height:450px; overflow:auto; white-space:pre-wrap; }
  .status-row { display:flex; justify-content:space-between; font-size:12px; color:#8b949e; margin-bottom:15px; }
</style></head>
<body>
<div class='container'>
  <h2>Gateway Dashboard</h2>
  <div class='status-row'>
    <span>IP: )rawliteral" + ip + R"rawliteral(</span>
    <span id='sync-status'>Đã đồng bộ</span>
  </div>

  <div class='card'>
    <div style='display:flex; gap:10px; flex-wrap:wrap'>
      <button onclick="cmd('/api/card/enroll','enroll')">Enroll New Card</button>
      <button onclick="cmd('/api/otp/new','otp')" class="btn-dark">Tạo OTP</button>
      <button onclick="deleteCard()" class="btn-danger">Xóa thẻ RFID</button>
    </div>

    <div style="margin-top:12px; display:grid; grid-template-columns:1fr 1fr; gap:10px;">
      <div>
        <label style="font-size:11px">Hẹn sau (phút)</label>
        <input type="number" id="delayMin" min="0" value="0">
      </div>
      <div>
        <label style="font-size:11px">Mở trong (phút)</label>
        <input type="number" id="holdMin" min="1" value="1">
      </div>
    </div>

    <div style="margin-top:10px; display:flex; gap:10px; flex-wrap:wrap">
      <button class="btn-dark" onclick="doorSchedule()">Đặt hẹn mở cửa</button>
      <button class="btn-dark" onclick="doorCancel()">Hủy hẹn</button>
      <button class="btn-dark" onclick="doorOpenNow()">Mở ngay</button>
      <button class="btn-danger" onclick="doorClose()">Đóng ngay</button>
    </div>

    <div id='res' style='margin-top:10px; color:#58a6ff; font-weight:600'></div>
    <div style='margin-top:6px; font-size:12px; color:#8b949e'>
      Gợi ý: Xóa thẻ theo <b>số thứ tự</b> (1 = thẻ đầu tiên). UNO dùng idx = số-1.
    </div>
  </div>

  <div class='card'>
    <h2 style="font-size:18px; margin-bottom:12px;">Điều khiển đèn</h2>

    <div style='display:flex; gap:10px; flex-wrap:wrap; margin-bottom:12px;'>
      <button onclick="lightCmd('/api/light/on','✅ Đã bật đèn')">Bật đèn</button>
      <button class="btn-dark" onclick="lightCmd('/api/light/off','✅ Đã tắt đèn')">Tắt đèn</button>
      <button class="btn-dark" onclick="lightCancel()">Hủy hẹn đèn</button>
    </div>

    <div class='grid'>
      <div>
        <label style='font-size:11px'>Hẹn bật sau (phút)</label>
        <input type='number' id='lightOnDelay' min='0' value='1'>
      </div>
      <div>
        <label style='font-size:11px'>Hẹn tắt sau (phút)</label>
        <input type='number' id='lightOffDelay' min='0' value='1'>
      </div>
    </div>

    <div style='display:flex; gap:10px; flex-wrap:wrap; margin-top:10px;'>
      <button onclick="lightScheduleOn()">Hẹn bật đèn</button>
      <button class="btn-dark" onclick="lightScheduleOff()">Hẹn tắt đèn</button>
    </div>
  </div>

  <div class='card'>
    <h2 style="font-size:18px; margin-bottom:12px;">Điều khiển quạt</h2>

    <div style='display:flex; gap:10px; flex-wrap:wrap; margin-bottom:12px;'>
      <button onclick="fanCmd('/api/fan/on','✅ Đã bật quạt')">Bật quạt</button>
      <button class="btn-danger" onclick="fanCmd('/api/fan/off','✅ Đã tắt quạt')">Tắt quạt</button>
    </div>

    <div>
      <label style='font-size:11px'>Tốc độ quạt (%)</label>
      <input type='number' id='fanSpeed' min='0' max='100' value='70'>
    </div>

    <div style='margin-top:10px;'>
      <button class="btn-dark" onclick="fanSetSpeed()">Đặt tốc độ quạt</button>
    </div>
  </div>

  <div class='card'>
    <h2 style="font-size:18px; margin-bottom:12px;">Đổi mật khẩu Admin</h2>
    <div class='grid'>
      <div>
        <label style='font-size:11px'>Mật khẩu mới</label>
        <input type='password' id='newPass' placeholder='Ít nhất 8 ký tự, gồm số và A-D'>
      </div>
      <div>
        <label style='font-size:11px'>Nhập lại mật khẩu</label>
        <input type='password' id='confirmPass' placeholder='Nhập lại mật khẩu mới'>
      </div>
    </div>
    <button onclick='changePass()'>Đổi mật khẩu</button>
  </div>

  <div class='card'>
    <div class='grid'>
      <div><label style='font-size:11px'>Từ ngày</label><input type='datetime-local' id='from'></div>
      <div><label style='font-size:11px'>Đến ngày</label><input type='datetime-local' id='to'></div>
    </div>
    <input type='text' id='q' placeholder='Từ khóa (VD: OTP, ENROLL, LIGHT, FAN...)' style='margin-bottom:10px'>
    <button onclick='loadLogs()'>Lọc Log Ngay</button>
  </div>

  <div class='card'>
    <div style='display:flex; justify-content:space-between; margin-bottom:10px'>
      <label>HỆ THỐNG LOGS (Tự động cập nhật)</label>
      <a href='#' onclick='clearLogs()' style='color:#f85149; font-size:12px; text-decoration:none'>Xóa hết</a>
    </div>
    <pre id='log-area'>Đang tải dữ liệu...</pre>
  </div>
</div>

<script>
  const $ = id => document.getElementById(id);
  let isSearching = false;

  async function cmd(url, type) {
    $('res').innerText = (type==='enroll')
      ? "✅ Đã bật ENROLL. Hãy quẹt thẻ mới vào RFID..."
      : "Đang gửi lệnh...";

    const r = await fetch(url, {method:'POST'});
    const j = await r.json();

    if (j.otp) $('res').innerText = "Mã OTP: " + j.otp;
    else if (j.uid) $('res').innerText = "✅ Đã Enroll: " + j.uid;
    else if (j.ok) $('res').innerText = (type==='enroll')
      ? "✅ Đã bật ENROLL. Hãy quẹt thẻ mới..."
      : "Xong";
    else $('res').innerText = "❌ " + (j.error || "Lỗi");

    setTimeout(loadLogs, 500);
  }

  async function deleteCard() {
    const s = prompt("Nhập số thứ tự thẻ muốn xóa (1 = thẻ đầu tiên):");
    if (!s) return;

    const n = parseInt(s, 10);
    if (Number.isNaN(n) || n < 1) {
      alert("Số không hợp lệ!");
      return;
    }

    const idx = n - 1;
    $('res').innerText = "Đang xóa thẻ #" + n + "...";

    const r = await fetch("/api/card/delete?idx=" + idx, {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = "✅ Đã xóa thẻ #" + n;
    else $('res').innerText = "❌ Xóa thất bại: " + (j.error || "unknown");

    setTimeout(loadLogs, 500);
  }

  async function loadLogs() {
    const p = new URLSearchParams();
    if($('from').value) p.set('from', $('from').value);
    if($('to').value) p.set('to', $('to').value);
    if($('q').value) p.set('q', $('q').value.trim());

    try {
      const r = await fetch('/api/logs/search?' + p.toString());
      const text = await r.text();
      if ($('log-area').innerText !== text) {
        $('log-area').innerText = text;
        $('log-area').scrollTop = $('log-area').scrollHeight;
      }
      $('sync-status').innerText = "Cập nhật lúc: " + new Date().toLocaleTimeString();
    } catch(e) {
      $('sync-status').innerText = "Mất kết nối!";
    }
  }

  async function clearLogs() {
    if(confirm('Bạn có chắc chắn muốn xóa sạch lịch sử?')) {
      await fetch('/api/logs/clear', {method:'POST'});
      loadLogs();
    }
  }

  async function doorSchedule(){
    const delayMin = parseInt($('delayMin').value || '0', 10);
    const holdMin  = parseInt($('holdMin').value  || '1', 10);

    if (Number.isNaN(delayMin) || delayMin < 0) { alert("Hẹn sau (phút) không hợp lệ!"); return; }
    if (Number.isNaN(holdMin)  || holdMin  < 1) { alert("Mở trong (phút) không hợp lệ!"); return; }

    $('res').innerText = `⏱️ Đang đặt hẹn: sau ${delayMin} phút mở, mở ${holdMin} phút...`;
    const r = await fetch(`/api/door/schedule?delayMin=${delayMin}&holdMin=${holdMin}`, {method:'POST'});
    const j = await r.json();
    if (j.ok) $('res').innerText = `✅ Đặt hẹn thành công: sau ${delayMin} phút sẽ mở trong ${holdMin} phút`;
    else $('res').innerText = "❌ Đặt hẹn thất bại: " + (j.error || "unknown");
    setTimeout(loadLogs, 500);
  }

  async function doorCancel(){
    $('res').innerText = "Đang hủy hẹn...";
    const r = await fetch('/api/door/cancel', {method:'POST'});
    const j = await r.json();
    $('res').innerText = j.ok ? "✅ Đã hủy hẹn mở cửa" : ("❌ Hủy hẹn thất bại: " + (j.error || "unknown"));
    setTimeout(loadLogs, 500);
  }

  async function doorOpenNow(){
    $('res').innerText = "Đang mở cửa...";
    const r = await fetch('/api/door/openNow', {method:'POST'});
    const j = await r.json();
    $('res').innerText = j.ok ? "✅ Đã mở cửa" : ("❌ Mở thất bại: " + (j.error || "unknown"));
    setTimeout(loadLogs, 500);
  }

  async function doorClose(){
    $('res').innerText = "Đang đóng cửa...";
    const r = await fetch('/api/door/close', {method:'POST'});
    const j = await r.json();
    $('res').innerText = j.ok ? "✅ Đã đóng cửa" : ("❌ Đóng thất bại: " + (j.error || "unknown"));
    setTimeout(loadLogs, 500);
  }

  async function lightCmd(url, msg){
    $('res').innerText = "Đang gửi lệnh đèn...";
    const r = await fetch(url, {method:'POST'});
    const j = await r.json();
    if (j.ok) $('res').innerText = msg;
    else $('res').innerText = "❌ Lỗi điều khiển đèn";
    setTimeout(loadLogs, 300);
  }

  async function lightScheduleOn(){
    const delayMin = parseInt($('lightOnDelay').value || '0', 10);
    if (Number.isNaN(delayMin) || delayMin < 0) {
      $('res').innerText = "❌ Số phút hẹn bật không hợp lệ";
      return;
    }

    $('res').innerText = "Đang đặt lịch bật đèn...";
    const r = await fetch('/api/light/schedule/on?delayMin=' + delayMin, {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = "✅ Đã hẹn bật đèn sau " + delayMin + " phút";
    else $('res').innerText = "❌ Hẹn bật thất bại";

    setTimeout(loadLogs, 300);
  }

  async function lightScheduleOff(){
    const delayMin = parseInt($('lightOffDelay').value || '0', 10);
    if (Number.isNaN(delayMin) || delayMin < 0) {
      $('res').innerText = "❌ Số phút hẹn tắt không hợp lệ";
      return;
    }

    $('res').innerText = "Đang đặt lịch tắt đèn...";
    const r = await fetch('/api/light/schedule/off?delayMin=' + delayMin, {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = "✅ Đã hẹn tắt đèn sau " + delayMin + " phút";
    else $('res').innerText = "❌ Hẹn tắt thất bại";

    setTimeout(loadLogs, 300);
  }

  async function lightCancel(){
    $('res').innerText = "Đang hủy lịch đèn...";
    const r = await fetch('/api/light/schedule/cancel', {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = "✅ Đã hủy lịch đèn";
    else $('res').innerText = "❌ Hủy lịch thất bại";

    setTimeout(loadLogs, 300);
  }

  async function fanCmd(url, msg){
    $('res').innerText = "Đang gửi lệnh quạt...";
    const r = await fetch(url, {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = msg;
    else $('res').innerText = "❌ Lỗi điều khiển quạt";

    setTimeout(loadLogs, 300);
  }

  async function fanSetSpeed(){
    const speed = parseInt($('fanSpeed').value || '0', 10);

    if (Number.isNaN(speed) || speed < 0 || speed > 100) {
      $('res').innerText = "❌ Tốc độ phải từ 0 đến 100";
      return;
    }

    $('res').innerText = "Đang đặt tốc độ quạt...";
    const r = await fetch('/api/fan/speed?value=' + speed, {method:'POST'});
    const j = await r.json();

    if (j.ok) $('res').innerText = "✅ Đã đặt tốc độ quạt: " + speed + "%";
    else $('res').innerText = "❌ Không đặt được tốc độ quạt";

    setTimeout(loadLogs, 300);
  }

  async function changePass(){
    const newPass = $('newPass').value.trim();
    const confirmPass = $('confirmPass').value.trim();

    if (!newPass || !confirmPass) {
      $('res').innerText = "❌ Vui lòng nhập đủ mật khẩu mới và xác nhận";
      return;
    }

    if (newPass !== confirmPass) {
      $('res').innerText = "❌ Mật khẩu nhập lại không khớp";
      return;
    }

    $('res').innerText = "Đang đổi mật khẩu...";

    const body = new URLSearchParams();
    body.set('new', newPass);
    body.set('confirm', confirmPass);

    const r = await fetch('/api/pass/change', {
      method: 'POST',
      headers: {'Content-Type': 'application/x-www-form-urlencoded'},
      body: body.toString()
    });

    const j = await r.json();

    if (j.ok) {
      $('res').innerText = "✅ Đổi mật khẩu thành công";
      $('newPass').value = '';
      $('confirmPass').value = '';
    } else {
      $('res').innerText = "❌ " + (j.error || "Đổi mật khẩu thất bại");
    }

    setTimeout(loadLogs, 500);
  }

  setInterval(() => {
    if(!isSearching) loadLogs();
  }, 2000);

  $('q').onfocus = () => { isSearching = true; };
  $('q').onblur  = () => { isSearching = false; };

  window.onload = loadLogs;
</script>
</body></html>
)rawliteral";
}

// ================= SINRIC CALLBACKS =================
bool onDoorPowerState(const String &deviceId, bool &state) {
  (void)deviceId;

  if (state) {
    serialBusy = true;
    while (UNO.available()) UNO.read();
    UNO.println("DOOR OPENNOW");
    serialBusy = false;

    appendLog("SINRIC: DOOR OPEN");
    doorStateText = "OPEN";
  } else {
    serialBusy = true;
    while (UNO.available()) UNO.read();
    UNO.println("DOOR CLOSE");
    serialBusy = false;

    appendLog("SINRIC: DOOR CLOSE");
    doorStateText = "CLOSED";
  }

  firebaseUpdateStatus();
  return true;
}

bool onLightPowerState(const String &deviceId, bool &state) {
  (void)deviceId;

  if (state) lightOn();
  else lightOff();

  appendLog(String("SINRIC: LIGHT ") + (state ? "ON" : "OFF"));
  firebaseUpdateStatus();
  return true;
}

bool onFanPowerState(const String &deviceId, bool &state) {
  (void)deviceId;

  if (state) fanOn();
  else fanOff();

  appendLog(String("SINRIC: FAN ") + (state ? "ON" : "OFF"));
  firebaseUpdateStatus();
  return true;
}

void setupSinricPro() {
  SinricProSwitch &doorSwitch  = SinricPro[DOOR_DEVICE_ID];
  SinricProSwitch &lightSwitch = SinricPro[LIGHT_DEVICE_ID];
  SinricProSwitch &fanSwitch   = SinricPro[FAN_DEVICE_ID];

  doorSwitch.onPowerState(onDoorPowerState);
  lightSwitch.onPowerState(onLightPowerState);
  fanSwitch.onPowerState(onFanPowerState);

  SinricPro.begin(APP_KEY, APP_SECRET);
  SinricPro.restoreDeviceStates(true);

  appendLog("Sinric Pro ready");
}

// ================= SETUP + ROUTES =================
void setup() {
  Serial.begin(115200);

  delay(300);
  Serial.println();
  Serial.println("===== ESP32 BOOT =====");

  if (!SPIFFS.begin(true)) Serial.println("SPIFFS mount failed");
  else Serial.println("SPIFFS mounted");

  // relay đèn
  pinMode(RELAY_LIGHT, OUTPUT);
  digitalWrite(RELAY_LIGHT, LOW); // mặc định tắt

  // quạt motor DC
  pinMode(FAN_IN1, OUTPUT);
  pinMode(FAN_IN2, OUTPUT);
  fanOff();

  // nút vật lý
  pinMode(BTN_LIGHT, INPUT_PULLUP);
  pinMode(BTN_FAN, INPUT_PULLUP);

  UNO.begin(9600, SERIAL_8N1, 16, 17);
  Serial.println("Serial2(UNO) started");

  Serial.printf("Connecting to WiFi: %s\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (millis() - t0 > 15000) {
      Serial.println("\nWiFi connect timeout!");
      break;
    }
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected!");
    Serial.print("ESP32 IP: ");
    Serial.println(WiFi.localIP());
    Serial.print("Open URL: http://");
    Serial.print(WiFi.localIP());
    Serial.println("/");
  } else {
    Serial.println("WiFi not connected");
  }

  initTimeNTP();
  appendLog("ESP32 Khởi động hệ thống");
  appendLog("WiFi IP: " + WiFi.localIP().toString());
  firebaseUpdateStatus();

  server.on("/", HTTP_GET, [](AsyncWebServerRequest* r){
    if(!r->authenticate(WEB_USER, WEB_PASS)) return r->requestAuthentication();
    r->send(200, "text/html", pageHtml(WiFi.localIP().toString()));
  });

  server.on("/api/logs/search", HTTP_GET, [](AsyncWebServerRequest* r){
    String fs = r->hasParam("from") ? r->getParam("from")->value() : "";
    String ts = r->hasParam("to")   ? r->getParam("to")->value()   : "";
    String q  = r->hasParam("q")    ? r->getParam("q")->value()    : "";

    time_t fE = 0, tE = 0;
    bool hF = false, hT = false;

    auto parseT = [](String s) {
      struct tm t;
      memset(&t,0,sizeof(t));
      int Y,MO,D,H,MI;
      if(sscanf(s.c_str(), "%d-%d-%dT%d:%d", &Y, &MO, &D, &H, &MI) == 5) {
        t.tm_year = Y-1900;
        t.tm_mon  = MO-1;
        t.tm_mday = D;
        t.tm_hour = H;
        t.tm_min  = MI;
        return mktime(&t);
      }
      return (time_t)0;
    };

    if(fs != "") { fE = parseT(fs); hF = true; }
    if(ts != "") { tE = parseT(ts); hT = true; }

    r->send(200, "text/plain", filterLogs(fE, tE, q, hF, hT));
  });

  server.on("/api/otp/new", HTTP_POST, [](AsyncWebServerRequest* r){
    serialBusy = true;
    while(UNO.available()) UNO.read();
    UNO.println("OTP NEW");

    uint32_t t0r = millis();
    String res = "";
    while(millis() - t0r < 3000) {
      if(UNO.available()) {
        char c = UNO.read();
        if(c == '\n') break;
        if(c != '\r') res += c;
      }
    }
    serialBusy = false;

    res.trim();
    appendLog("Lệnh OTP NEW -> " + res);
    r->send(200, "application/json", "{\"otp\":\""+res+"\"}");
  });

  server.on("/api/card/enroll", HTTP_POST, [](AsyncWebServerRequest* r){
    serialBusy = true;
    while(UNO.available()) UNO.read();
    UNO.println("CARD ENROLL");
    serialBusy = false;

    appendLog("Lệnh ENROLL gửi đi...");
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/card/delete", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("idx")) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing idx\"}");
      return;
    }
    int idx = r->getParam("idx")->value().toInt();
    if (idx < 0 || idx > 255) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid idx\"}");
      return;
    }

    serialBusy = true;
    while (UNO.available()) UNO.read();

    String cmd = "CARD DELIDX " + String(idx);
    UNO.println(cmd);
    appendLog("Lệnh CARD DEL -> " + cmd);

    uint32_t t0r = millis();
    String line = "";
    bool ok = false;

    while (millis() - t0r < 2000) {
      if (!UNO.available()) { delay(1); continue; }

      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;

      if (one.startsWith("LOG ")) {
        appendLog("UNO: " + one.substring(4));
        continue;
      }

      line = one;
      if (line.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (line.length() == 0) line = "NO_RESP";
    appendLog("DEL_RESP -> " + line);

    line.replace("\"", "'");
    if (ok) r->send(200, "application/json", "{\"ok\":true}");
    else    r->send(200, "application/json", "{\"ok\":false,\"error\":\"" + line + "\"}");
  });

  server.on("/api/door/schedule", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("delayMin") || !r->hasParam("holdMin")) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing delayMin/holdMin\"}");
      return;
    }

    int delayMin = r->getParam("delayMin")->value().toInt();
    int holdMin  = r->getParam("holdMin")->value().toInt();

    serialBusy = true;
    while (UNO.available()) UNO.read();

    String cmd = "DOOR SCHED " + String(delayMin) + " " + String(holdMin);
    UNO.println(cmd);
    appendLog("Lệnh DOOR SCHED -> " + cmd);

    uint32_t t0r = millis();
    String resp = "";
    bool ok = false;

    while (millis() - t0r < 2000) {
      if (!UNO.available()) { delay(1); continue; }

      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;

      if (one.startsWith("LOG ")) {
        appendLog("UNO: " + one.substring(4));
        continue;
      }

      resp = one;
      if (resp.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (resp.length() == 0) resp = "NO_RESP";
    resp.replace("\"", "'");
    appendLog("DOOR_SCHED_RESP -> " + resp);

    if (ok) {
      doorStateText = "SCHEDULED";
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
    } else {
      r->send(200, "application/json", "{\"ok\":false,\"error\":\""+resp+"\"}");
    }
  });

  server.on("/api/door/cancel", HTTP_POST, [](AsyncWebServerRequest* r){
    serialBusy = true;
    while (UNO.available()) UNO.read();
    UNO.println("DOOR CANCEL");

    uint32_t t0r = millis();
    String resp = "";
    bool ok = false;

    while (millis() - t0r < 1500) {
      if (!UNO.available()) { delay(1); continue; }
      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;
      if (one.startsWith("LOG ")) { appendLog("UNO: " + one.substring(4)); continue; }
      resp = one;
      if (resp.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (resp.length() == 0) resp = "NO_RESP";
    resp.replace("\"", "'");
    appendLog("DOOR_CANCEL_RESP -> " + resp);

    if (ok) {
      doorStateText = "CANCELLED";
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
    } else {
      r->send(200, "application/json", "{\"ok\":false,\"error\":\""+resp+"\"}");
    }
  });

  server.on("/api/door/openNow", HTTP_POST, [](AsyncWebServerRequest* r){
    serialBusy = true;
    while (UNO.available()) UNO.read();
    UNO.println("DOOR OPENNOW");

    uint32_t t0r = millis();
    String resp = "";
    bool ok = false;

    while (millis() - t0r < 1500) {
      if (!UNO.available()) { delay(1); continue; }
      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;
      if (one.startsWith("LOG ")) { appendLog("UNO: " + one.substring(4)); continue; }
      resp = one;
      if (resp.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (resp.length() == 0) resp = "NO_RESP";
    resp.replace("\"", "'");
    appendLog("DOOR_OPENNOW_RESP -> " + resp);

    if (ok) {
      doorStateText = "OPEN";
      reportSinricDoorState(true);
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
    } else {
      r->send(200, "application/json", "{\"ok\":false,\"error\":\""+resp+"\"}");
    }
  });

  server.on("/api/door/close", HTTP_POST, [](AsyncWebServerRequest* r){
    serialBusy = true;
    while (UNO.available()) UNO.read();
    UNO.println("DOOR CLOSE");

    uint32_t t0r = millis();
    String resp = "";
    bool ok = false;

    while (millis() - t0r < 1500) {
      if (!UNO.available()) { delay(1); continue; }
      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;
      if (one.startsWith("LOG ")) { appendLog("UNO: " + one.substring(4)); continue; }
      resp = one;
      if (resp.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (resp.length() == 0) resp = "NO_RESP";
    resp.replace("\"", "'");
    appendLog("DOOR_CLOSE_RESP -> " + resp);

    if (ok) {
      doorStateText = "CLOSED";
      reportSinricDoorState(false);
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
    } else {
      r->send(200, "application/json", "{\"ok\":false,\"error\":\""+resp+"\"}");
    }
  });

  server.on("/api/light/on", HTTP_POST, [](AsyncWebServerRequest* r){
    lightSchedOnActive = false;
    lightSchedOffActive = false;
    lightOn();
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/light/off", HTTP_POST, [](AsyncWebServerRequest* r){
    lightSchedOnActive = false;
    lightSchedOffActive = false;
    lightOff();
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/light/schedule/on", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("delayMin")) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing delayMin\"}");
      return;
    }

    int delayMin = r->getParam("delayMin")->value().toInt();
    if (delayMin < 0) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid delayMin\"}");
      return;
    }

    unsigned long ms = (unsigned long)delayMin * 60000UL;
    if (ms == 0) {
      lightOn();
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
      return;
    }

    lightSchedOnActive = true;
    lightSchedOnAt = millis() + ms;
    appendLog("LIGHT_SCHED_ON_SET after=" + String(delayMin) + "m");
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/light/schedule/off", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("delayMin")) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing delayMin\"}");
      return;
    }

    int delayMin = r->getParam("delayMin")->value().toInt();
    if (delayMin < 0) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid delayMin\"}");
      return;
    }

    unsigned long ms = (unsigned long)delayMin * 60000UL;
    if (ms == 0) {
      lightOff();
      firebaseUpdateStatus();
      r->send(200, "application/json", "{\"ok\":true}");
      return;
    }

    lightSchedOffActive = true;
    lightSchedOffAt = millis() + ms;
    appendLog("LIGHT_SCHED_OFF_SET after=" + String(delayMin) + "m");
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/light/schedule/cancel", HTTP_POST, [](AsyncWebServerRequest* r){
    lightSchedOnActive = false;
    lightSchedOffActive = false;
    appendLog("LIGHT_SCHED_CANCEL");
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/light/status", HTTP_GET, [](AsyncWebServerRequest* r){
    String st = isLightOn() ? "on" : "off";
    r->send(200, "application/json", "{\"ok\":true,\"state\":\"" + st + "\"}");
  });

  server.on("/api/fan/on", HTTP_POST, [](AsyncWebServerRequest* r){
    fanOn();
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/fan/off", HTTP_POST, [](AsyncWebServerRequest* r){
    fanOff();
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/fan/speed", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("value")) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing value\"}");
      return;
    }

    int v = r->getParam("value")->value().toInt();
    if (v < 0) v = 0;
    if (v > 100) v = 100;

    fanSetSpeed(v);
    firebaseUpdateStatus();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/pass/change", HTTP_POST, [](AsyncWebServerRequest* r){
    if (!r->hasParam("new", true) || !r->hasParam("confirm", true)) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"missing new/confirm\"}");
      return;
    }

    String newPass = r->getParam("new", true)->value();
    String confirmPass = r->getParam("confirm", true)->value();
    newPass.trim();
    confirmPass.trim();

    if (newPass.length() == 0 || confirmPass.length() == 0) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"empty new/confirm\"}");
      return;
    }

    if (newPass != confirmPass) {
      r->send(200, "application/json", "{\"ok\":false,\"error\":\"Mật khẩu xác nhận không khớp\"}");
      return;
    }

    serialBusy = true;
    while (UNO.available()) UNO.read();

    String cmd = "PASS SET " + newPass;
    UNO.println(cmd);
    appendLog("Lệnh PASS SET gửi đi");

    uint32_t t0r = millis();
    String resp = "";
    bool ok = false;

    while (millis() - t0r < 2500) {
      if (!UNO.available()) { delay(1); continue; }

      String one = UNO.readStringUntil('\n');
      one.trim();
      if (one.length() == 0) continue;

      if (one.startsWith("LOG ")) {
        appendLog("UNO: " + one.substring(4));
        continue;
      }

      resp = one;
      if (resp.startsWith("OK")) ok = true;
      break;
    }

    serialBusy = false;

    if (resp.length() == 0) resp = "NO_RESP";
    appendLog("PASS_SET_RESP -> " + resp);

    if (ok) {
      r->send(200, "application/json", "{\"ok\":true}");
      return;
    }

    String err = resp;
    if (resp == "ERR WEAK_PASS") err = "Mật khẩu mới quá yếu";
    else if (resp == "ERR ARG") err = "Sai tham số";
    else if (resp == "ERR CHANGE_FAIL") err = "Không đổi được mật khẩu";
    else if (resp == "NO_RESP") err = "UNO không phản hồi";

    err.replace("\"", "'");
    r->send(200, "application/json", "{\"ok\":false,\"error\":\"" + err + "\"}");
  });

  server.on("/api/logs/clear", HTTP_POST, [](AsyncWebServerRequest* r){
    SPIFFS.remove("/log.txt");
    appendLog("Hệ thống: Đã xóa toàn bộ Log");
    r->send(200, "application/json", "{\"ok\":true}");
  });

  setupSinricPro();

  server.begin();
  Serial.println("WebServer started on port 80");
}

// ================= LOOP =================
void loop() {
  SinricPro.handle();

  handlePhysicalButtons();

  if (lightSchedOnActive && (long)(millis() - lightSchedOnAt) >= 0) {
    lightSchedOnActive = false;
    lightOn();
    appendLog("LIGHT_SCHED_ON_FIRE");
    firebaseUpdateStatus();
  }

  if (lightSchedOffActive && (long)(millis() - lightSchedOffAt) >= 0) {
    lightSchedOffActive = false;
    lightOff();
    appendLog("LIGHT_SCHED_OFF_FIRE");
    firebaseUpdateStatus();
  }

  // ===== giả PWM cho quạt motor DC không có ENA/PWM =====
  if (fanRunning) {
    if (fanSpeedPercent <= 0) {
      fanPinsOff();
    } else if (fanSpeedPercent >= 100) {
      fanOnRaw();
    } else {
      unsigned long now = millis();
      unsigned long pos = now % FAN_PWM_PERIOD_MS;

      unsigned long onTime = (FAN_PWM_PERIOD_MS * fanSpeedPercent) / 100;
      if (onTime < 1) onTime = 1;
      if (onTime >= FAN_PWM_PERIOD_MS) onTime = FAN_PWM_PERIOD_MS - 1;

      if (pos < onTime) fanOnRaw();
      else fanPinsOff();
    }
  } else {
    fanPinsOff();
  }

  if (serialBusy) return;

  static String buf = "";
  static uint32_t lastCharMs = 0;
  static uint32_t lastRxMs = millis();
  static bool unoWasOffline = false;

  while (UNO.available()) {
    char c = UNO.read();
    lastCharMs = millis();
    lastRxMs = millis();

    if (c == '\r') continue;

    if (c == '\n') {
      buf.trim();

      if (buf.length() > 0) {
        if (buf == "LOG UNO_BOOT") {
          appendLog("UNO đã khởi động lại");
          unoWasOffline = false;
        } else if (buf.startsWith("LOG ")) {
          String unoMsg = buf.substring(4);
          appendLog("UNO: " + unoMsg);

          String u = unoMsg;
          u.toUpperCase();

          if (u.indexOf("DOOR_OPEN") >= 0 || u.indexOf("OPENNOW") >= 0) {
            doorStateText = "OPEN";
            reportSinricDoorState(true);
            firebaseUpdateStatus();
          } else if (u.indexOf("DOOR_CLOSE") >= 0 || u.indexOf("CLOSE") >= 0) {
            doorStateText = "CLOSED";
            reportSinricDoorState(false);
            firebaseUpdateStatus();
          }
        } else if (buf == "OK PONG") {
          appendLog("UNO: PONG");
          unoWasOffline = false;
        } else {
          appendLog("UNO-MSG: " + buf);
        }
      }

      buf = "";
    } else {
      if ((uint8_t)c >= 32 || c == '\t') {
        buf += c;
      }

      if (buf.length() > 180) {
        appendLog("UNO-MSG: (line dropped - too long)");
        buf = "";
      }
    }
  }

  if (buf.length() > 0 && (millis() - lastCharMs > 1000)) {
    appendLog("UNO-MSG: (partial dropped)");
    buf = "";
  }

  if (!unoWasOffline && (millis() - lastRxMs > 8000)) {
    appendLog("UNO mất nguồn hoặc mất kết nối");
    doorStateText = "UNKNOWN";
    firebaseUpdateStatus();
    unoWasOffline = true;
    buf = "";
    while (UNO.available()) UNO.read();
  }
}
