#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Discord_WebHook.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <time.h>

// ===== ピン・定数 =====
#define CONFIG_BUTTON_PIN 10
#define LED_PIN 5
#define SENSOR_POWER_PIN 20
#define ONE_WIRE_PIN 4

static const char* QUEUE_PATH = "/fb_queue.jsonl";
static const char* QUEUE_TMP_PATH = "/fb_queue.tmp";
static const size_t MAX_QUEUE_LINES = 300;
static const int32_t DISCORD_COOLDOWN_DEFAULT_SEC = 1800;
static const time_t MIN_VALID_EPOCH = 1700000000;

Preferences preferences;
WebServer server(80);
Discord_Webhook discord;
OneWire oneWire(ONE_WIRE_PIN);
DallasTemperature sensors(&oneWire);

// ===== 設定値 =====
String kotaiID = "2";
float thresholdTemp = 28.0;
unsigned long sleepSec = 300;
String WIFI_SSID = "SSID";
String WIFI_PASSWORD = "PASS";
String FIREBASE_URL = "https://YOUR_FIREBASE_URL.firebasedatabase.app";
String FIREBASE_AUTH = "FIREBASE_Database_secret";
bool ENABLE_FIREBASE = true;
String DISCORD_WEBHOOK = "https://discord.com/api/webhooks/YOUR_WEBHOOK";
bool ENABLE_DISCORD = true;
bool ENABLE_DISCORD_COOLDOWN = true;

// DeepSleep保持（クールダウン＆オフライン時タイムスタンプ補完）
RTC_DATA_ATTR int32_t discordCooldownSec = 0;
RTC_DATA_ATTR int64_t rtcLastEpochSec = 0;
RTC_DATA_ATTR uint32_t rtcLastMillis = 0;

// 設定画面表示用
String WIFI_IP_TEXT   = "-";
String WIFI_RSSI_HTML = "<span style='color:#8e8e93;font-weight:800'>未接続</span>";

// ===== ユーティリティ =====
bool splitDiscordWebhook(const String& url, String& outId, String& outToken) {
  outId = "";
  outToken = "";
  int p = url.indexOf("/webhooks/");
  if (p < 0) return false;
  int start = p + 10;
  int slash = url.indexOf('/', start);
  if (slash < 0) return false;
  outId = url.substring(start, slash);
  outToken = url.substring(slash + 1);
  outId.trim();
  outToken.trim();
  return outId.length() > 0 && outToken.length() > 0;
}

String rssiToHtml(int rssi, bool connected) {
  if (!connected) return "<span style='color:#8e8e93;font-weight:800'>未接続</span>";
  if (rssi >= -60) return "<span style='color:#34C759;font-weight:900'>" + String(rssi) + " dBm (強い)</span>";
  if (rssi >= -70) return "<span style='color:#0A84FF;font-weight:900'>" + String(rssi) + " dBm (普通)</span>";
  if (rssi >= -80) return "<span style='color:#FF9F0A;font-weight:900'>" + String(rssi) + " dBm (弱い)</span>";
  return "<span style='color:#FF3B30;font-weight:900'>" + String(rssi) + " dBm (非常に弱い)</span>";
}

String escapeHtml(const String& s) {
  String out = s;
  out.replace("&", "&amp;");
  out.replace("\"", "&quot;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  return out;
}

String escapeJson(const String& s) {
  String out = s;
  out.replace("\\", "\\\\");
  out.replace("\"", "\\\"");
  return out;
}

String normalizeChannelId(const String& rawId) {
  String id = rawId;
  id.trim();
  id.toLowerCase();
  if (id.startsWith("ch")) return id;
  int num = id.toInt();
  if (num >= 1 && num <= 99) return (num < 10) ? ("ch0" + String(num)) : ("ch" + String(num));
  return id.length() > 0 ? id : "ch01";
}

String normalizeFirebaseBaseUrl() {
  String baseUrl = FIREBASE_URL;
  baseUrl.trim();
  while (baseUrl.endsWith("/")) baseUrl.remove(baseUrl.length() - 1);
  return baseUrl;
}

String buildFirebaseAuthQuery() {
  String auth = FIREBASE_AUTH;
  auth.trim();
  return auth.length() > 0 ? ("?auth=" + auth) : "";
}

bool initLittleFS() {
  if (LittleFS.begin(true)) return true;
  Serial.println("LittleFS: 初期化失敗");
  return false;
}

// ===== 設定ロード・セーブ =====
void loadSettings() {
  preferences.begin("config", true);
  kotaiID                 = preferences.getString("kotaiID", kotaiID);
  thresholdTemp           = preferences.getFloat("threshold", thresholdTemp);
  sleepSec                = preferences.getULong("sleep", sleepSec);
  WIFI_SSID               = preferences.getString("ssid", WIFI_SSID);
  WIFI_PASSWORD           = preferences.getString("pass", WIFI_PASSWORD);
  FIREBASE_URL            = preferences.getString("fb_url", FIREBASE_URL);
  FIREBASE_AUTH           = preferences.getString("fb_auth", FIREBASE_AUTH);
  ENABLE_FIREBASE         = preferences.getBool("enable_fb", ENABLE_FIREBASE);
  DISCORD_WEBHOOK         = preferences.getString("discord", DISCORD_WEBHOOK);
  ENABLE_DISCORD          = preferences.getBool("enable_discord", ENABLE_DISCORD);
  ENABLE_DISCORD_COOLDOWN = preferences.getBool("enable_cooldown", ENABLE_DISCORD_COOLDOWN);
  preferences.end();
}

void saveSettings() {
  preferences.begin("config", false);
  preferences.putString("kotaiID", kotaiID);
  preferences.putFloat("threshold", thresholdTemp);
  preferences.putULong("sleep", sleepSec);
  preferences.putString("ssid", WIFI_SSID);
  preferences.putString("pass", WIFI_PASSWORD);
  preferences.putString("fb_url", FIREBASE_URL);
  preferences.putString("fb_auth", FIREBASE_AUTH);
  preferences.putBool("enable_fb", ENABLE_FIREBASE);
  preferences.putString("discord", DISCORD_WEBHOOK);
  preferences.putBool("enable_discord", ENABLE_DISCORD);
  preferences.putBool("enable_cooldown", ENABLE_DISCORD_COOLDOWN);
  preferences.end();
}

// ===== 計測・Wi-Fi・スリープ =====
float measureTempC() {
  digitalWrite(SENSOR_POWER_PIN, HIGH);
  delay(80);
  sensors.begin();
  sensors.requestTemperatures();
  delay(750);
  float t = sensors.getTempCByIndex(0);
  digitalWrite(SENSOR_POWER_PIN, LOW);
  return t;
}

void logWifiScanSummary() {
  int n = WiFi.scanNetworks(false, true);
  int32_t best = -999;
  for (int i = 0; i < n; i++) {
    int32_t r = WiFi.RSSI(i);
    if (r > best) best = r;
  }
  Serial.printf("WiFi NG: scan=%d bestRSSI=%d\n", n, (int)best);
}

void wifiHardReset() {
  esp_wifi_stop();
  delay(50);
  esp_wifi_start();
  delay(50);
}

bool connectWiFi(uint32_t timeoutMs = 15000) {
  if (WIFI_SSID.length() == 0) return false;
  WiFi.mode(WIFI_OFF);
  delay(50);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.disconnect(true, true);
  delay(200);
  WiFi.begin(WIFI_SSID.c_str(), WIFI_PASSWORD.c_str());

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) {
    delay(200);
  }
  return WiFi.status() == WL_CONNECTED;
}

void wifiOff() {
  WiFi.disconnect(true, true);
  delay(50);
  WiFi.mode(WIFI_OFF);
}

void goSleep() {
  unsigned long safeSleep = sleepSec > 0 ? sleepSec : 60;
  esp_sleep_enable_timer_wakeup((uint64_t)safeSleep * 1000000ULL);
  esp_deep_sleep_start();
}

// ===== 時刻同期（NTP + RTCフォールバック） =====
time_t syncNtpEpochSec() {
  configTime(9 * 3600, 0, "ntp.nict.jp", "pool.ntp.org");
  time_t now = 0;
  for (int i = 0; i < 25; i++) {
    time(&now);
    if (now >= MIN_VALID_EPOCH) {
      rtcLastEpochSec = (int64_t)now;
      rtcLastMillis = millis();
      return now;
    }
    delay(200);
  }
  return 0;
}

time_t getFallbackEpochSec(esp_sleep_wakeup_cause_t cause) {
  if (rtcLastEpochSec < MIN_VALID_EPOCH) return 0;
  time_t est = (cause == ESP_SLEEP_WAKEUP_TIMER)
    ? (time_t)(rtcLastEpochSec + (int64_t)sleepSec)
    : (time_t)(rtcLastEpochSec + (millis() - rtcLastMillis) / 1000);
  rtcLastEpochSec = (int64_t)est;
  rtcLastMillis = millis();
  return est;
}

// ===== Firebase REST & LittleFSキュー =====
bool firebasePutJson(const String& url, const String& payload) {
  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;

  http.addHeader("Content-Type", "application/json");
  int code = http.PUT(payload);
  String body = http.getString();
  http.end();
  client.stop();

  Serial.printf("Firebase PUT HTTP %d\n", code);
  if (code < 200 || code >= 300) {
    Serial.println("Firebase ERR: " + body);
    return false;
  }
  return true;
}

size_t countQueueLines() {
  if (!LittleFS.exists(QUEUE_PATH)) return 0;
  File f = LittleFS.open(QUEUE_PATH, "r");
  if (!f) return 0;
  size_t count = 0;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() > 0) count++;
  }
  f.close();
  return count;
}

void trimQueueIfNeeded() {
  size_t total = countQueueLines();
  if (total <= MAX_QUEUE_LINES) return;

  File src = LittleFS.open(QUEUE_PATH, "r");
  File dst = LittleFS.open(QUEUE_TMP_PATH, "w");
  if (!src || !dst) {
    if (src) src.close();
    if (dst) dst.close();
    return;
  }

  size_t skip = total - MAX_QUEUE_LINES;
  size_t idx = 0;
  while (src.available()) {
    String line = src.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    if (idx++ < skip) continue;
    dst.println(line);
  }
  src.close();
  dst.close();

  LittleFS.remove(QUEUE_PATH);
  LittleFS.rename(QUEUE_TMP_PATH, QUEUE_PATH);
}

bool enqueueFirebaseRecord(const String& chId, float tempC, long ts) {
  if (ts < MIN_VALID_EPOCH || !initLittleFS()) return false;
  File f = LittleFS.open(QUEUE_PATH, "a");
  if (!f) return false;

  String line = "{\"ch\":\"" + escapeJson(chId) + "\",\"temp\":" + String(tempC, 2) + ",\"ts\":" + String(ts) + "}";
  f.println(line);
  f.close();

  trimQueueIfNeeded();
  Serial.println("Queue保存: " + line);
  return true;
}

bool parseQueueLine(const String& line, String& outCh, float& outTemp, long& outTs) {
  int pCh = line.indexOf("\"ch\":\"");
  int pTemp = line.indexOf("\"temp\":");
  int pTs = line.indexOf("\"ts\":");
  if (pCh < 0 || pTemp < 0 || pTs < 0) return false;

  int chStart = pCh + 6;
  int chEnd = line.indexOf('"', chStart);
  if (chEnd < 0) return false;
  outCh = line.substring(chStart, chEnd);

  int tempStart = pTemp + 7;
  int tempEnd = line.indexOf(',', tempStart);
  if (tempEnd < 0) return false;
  outTemp = line.substring(tempStart, tempEnd).toFloat();

  int tsStart = pTs + 5;
  int tsEnd = line.indexOf('}', tsStart);
  if (tsEnd < 0) tsEnd = line.length();
  outTs = line.substring(tsStart, tsEnd).toInt();

  return outCh.length() > 0 && outTs >= MIN_VALID_EPOCH;
}

void flushFirebaseQueue() {
  if (!ENABLE_FIREBASE) return;
  String baseUrl = normalizeFirebaseBaseUrl();
  if (baseUrl.length() == 0 || !initLittleFS() || !LittleFS.exists(QUEUE_PATH)) return;

  File src = LittleFS.open(QUEUE_PATH, "r");
  File tmp = LittleFS.open(QUEUE_TMP_PATH, "w");
  if (!src || !tmp) {
    if (src) src.close();
    if (tmp) tmp.close();
    return;
  }

  String authQuery = buildFirebaseAuthQuery();
  size_t sentCount = 0;
  size_t remainCount = 0;
  bool stopRetrying = false;

  while (src.available()) {
    String line = src.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;

    if (stopRetrying) {
      tmp.println(line);
      remainCount++;
      continue;
    }

    String chId;
    float tempC = 0;
    long ts = 0;
    if (!parseQueueLine(line, chId, tempC, ts)) continue;

    String payload = "{\"temp\":" + String(tempC, 2) + ",\"ts\":" + String(ts) + "}";
    String url = baseUrl + "/history/" + chId + "/" + String(ts) + ".json" + authQuery;

    if (firebasePutJson(url, payload)) {
      sentCount++;
      delay(80);
    } else {
      tmp.println(line);
      remainCount++;
      stopRetrying = true;
    }
  }

  src.close();
  tmp.close();

  LittleFS.remove(QUEUE_PATH);
  if (remainCount > 0) LittleFS.rename(QUEUE_TMP_PATH, QUEUE_PATH);
  else LittleFS.remove(QUEUE_TMP_PATH);

  Serial.printf("Queue再送: 成功=%u 残件=%u\n", (unsigned)sentCount, (unsigned)remainCount);
}

void sendOrQueueFirebase(const String& chId, float tempC, bool wifiOK, time_t nowSec, esp_sleep_wakeup_cause_t cause) {
  if (!ENABLE_FIREBASE || tempC <= -126.0) return;

  time_t ts = (wifiOK && nowSec >= MIN_VALID_EPOCH) ? nowSec : getFallbackEpochSec(cause);
  if (ts < MIN_VALID_EPOCH) {
    Serial.println("Firebase保存スキップ: 基準時刻未同期");
    return;
  }

  String baseUrl = normalizeFirebaseBaseUrl();
  if (!wifiOK || baseUrl.length() == 0) {
    enqueueFirebaseRecord(chId, tempC, (long)ts);
    return;
  }

  String authQuery = buildFirebaseAuthQuery();
  String payload = "{\"temp\":" + String(tempC, 2) + ",\"ts\":" + String((long)ts) + "}";
  bool okLatest = firebasePutJson(baseUrl + "/latest/" + chId + ".json" + authQuery, payload);
  bool okHistory = firebasePutJson(baseUrl + "/history/" + chId + "/" + String((long)ts) + ".json" + authQuery, payload);

  if (!okLatest || !okHistory) {
    enqueueFirebaseRecord(chId, tempC, (long)ts);
  }
}

// ===== 設定Web UI =====
void handleRoot() {
  size_t qCount = countQueueLines();
  String html =
    "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
    "<meta name='viewport' content='width=device-width, initial-scale=1'>"
    "<title>ESP32温度センサー設定</title>"
    "<style>"
    ":root{--bg:#f2f2f7;--card:#fff;--text:#111;--muted:#8e8e93;--line:#e5e5ea;}"
    "body{margin:0;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,Arial;background:var(--bg);color:var(--text);}"
    ".wrap{max-width:760px;margin:0 auto;padding:24px 16px 40px;}"
    "h1{font-size:32px;margin:18px 0;font-weight:800;}"
    ".card{background:var(--card);border-radius:22px;box-shadow:0 8px 24px rgba(0,0,0,.06);padding:18px 16px;}"
    ".row{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:14px 4px;border-top:1px solid var(--line);}"
    ".row:first-child{border-top:none;}"
    ".label{font-size:17px;font-weight:800;min-width:150px;}"
    ".value{font-size:17px;font-weight:700;}"
    ".field{flex:1;display:flex;justify-content:flex-end;}"
    "input[type=text],input[type=password],input[type=number]{width:min(360px,100%);font-size:17px;padding:11px 12px;border:1px solid var(--line);border-radius:10px;background:#fff;}"
    "input:disabled{background:#f1f1f1;color:#999;}"
    ".btn{margin-top:18px;background:#0a84ff;color:#fff;border:none;border-radius:14px;padding:12px 22px;font-size:18px;font-weight:800;}"
    ".switch{position:relative;display:inline-block;width:54px;height:32px;}"
    ".switch input{display:none;}"
    ".slider{position:absolute;cursor:pointer;inset:0;background:#d1d1d6;border-radius:999px;transition:.2s;}"
    ".slider:before{position:absolute;content:'';height:28px;width:28px;left:2px;top:2px;background:#fff;border-radius:50%;transition:.2s;}"
    ".switch input:checked+.slider{background:#34c759;}"
    ".switch input:checked+.slider:before{transform:translateX(22px);}"
    ".note{color:var(--muted);font-size:14px;margin-top:10px;}"
    "</style>"
    "<script>function toggleFields(){var cb=document.getElementById('enable_discord'),w=document.getElementById('discord'),cd=document.getElementById('enable_cooldown');if(cb&&w)w.disabled=!cb.checked;if(cd)cd.disabled=!cb.checked;var fb=document.getElementById('enable_fb'),fu=document.getElementById('fb_url'),fa=document.getElementById('fb_auth');if(fb&&fu)fu.disabled=!fb.checked;if(fb&&fa)fa.disabled=!fb.checked;}</script>"
    "</head><body onload='toggleFields()'><div class='wrap'><h1>ESP32温度センサー設定</h1><div class='card'><form method='POST' action='/save'>";

  html += "<div class='row'><div class='label'>WiFi IP</div><div class='field'><div class='value'>" + WIFI_IP_TEXT + "</div></div></div>";
  html += "<div class='row'><div class='label'>WiFi強度</div><div class='field'><div class='value'>" + WIFI_RSSI_HTML + "</div></div></div>";
  html += "<div class='row'><div class='label'>未送信キュー</div><div class='field'><div class='value'>" + String(qCount) + " 件</div></div></div>";
  html += "<div class='row'><div class='label'>個体ID (1〜10)</div><div class='field'><input name='id' type='text' value='" + escapeHtml(kotaiID) + "'></div></div>";
  html += "<div class='row'><div class='label'>通知閾値(℃)</div><div class='field'><input name='threshold' type='number' step='0.1' value='" + String(thresholdTemp, 2) + "'></div></div>";
  html += "<div class='row'><div class='label'>測定間隔(秒)</div><div class='field'><input name='sleep' type='number' value='" + String(sleepSec) + "'></div></div>";
  html += "<div class='row'><div class='label'>WiFi SSID</div><div class='field'><input name='ssid' type='text' value='" + escapeHtml(WIFI_SSID) + "'></div></div>";
  html += "<div class='row'><div class='label'>WiFi PASS</div><div class='field'><input name='pass' type='password' value='" + escapeHtml(WIFI_PASSWORD) + "'></div></div>";
  html += "<div class='row'><div class='label'>Firebase有効</div><div class='field'><label class='switch'><input id='enable_fb' type='checkbox' name='enable_fb' value='1' onchange='toggleFields()'" + String(ENABLE_FIREBASE ? " checked" : "") + "><span class='slider'></span></label></div></div>";
  html += "<div class='row'><div class='label'>Firebase URL</div><div class='field'><input id='fb_url' name='fb_url' type='text' value='" + escapeHtml(FIREBASE_URL) + "'></div></div>";
  html += "<div class='row'><div class='label'>Firebase Auth</div><div class='field'><input id='fb_auth' name='fb_auth' type='password' value='" + escapeHtml(FIREBASE_AUTH) + "'></div></div>";
  html += "<div class='row'><div class='label'>Discord Webhook</div><div class='field'><input id='discord' name='discord' type='text' value='" + escapeHtml(DISCORD_WEBHOOK) + "'></div></div>";
  html += "<div class='row'><div class='label'>Discord有効</div><div class='field'><label class='switch'><input id='enable_discord' type='checkbox' name='enable_discord' value='1' onchange='toggleFields()'" + String(ENABLE_DISCORD ? " checked" : "") + "><span class='slider'></span></label></div></div>";
  html += "<div class='row'><div class='label'>Discordクールダウン(30分)</div><div class='field'><label class='switch'><input id='enable_cooldown' type='checkbox' name='enable_cooldown' value='1'" + String(ENABLE_DISCORD_COOLDOWN ? " checked" : "") + "><span class='slider'></span></label></div></div>";
  html += "<div class='note'>※ 送信失敗時は LittleFS に最大300件まで保存し、次回Wi-Fi接続時に順次再送します</div>";
  html += "<button class='btn' type='submit'>保存</button></form></div></div></body></html>";

  server.send(200, "text/html; charset=UTF-8", html);
}

void handleSave() {
  kotaiID = server.arg("id");
  thresholdTemp = server.arg("threshold").toFloat();
  sleepSec = server.arg("sleep").toInt();
  WIFI_SSID = server.arg("ssid");
  WIFI_PASSWORD = server.arg("pass");
  ENABLE_FIREBASE = server.hasArg("enable_fb");
  if (server.hasArg("fb_url")) FIREBASE_URL = server.arg("fb_url");
  if (server.hasArg("fb_auth")) FIREBASE_AUTH = server.arg("fb_auth");
  if (server.hasArg("discord")) DISCORD_WEBHOOK = server.arg("discord");
  ENABLE_DISCORD = server.hasArg("enable_discord");
  ENABLE_DISCORD_COOLDOWN = server.hasArg("enable_cooldown");
  if (!ENABLE_DISCORD_COOLDOWN) discordCooldownSec = 0;

  saveSettings();
  server.send(200, "text/html; charset=UTF-8", "<html><body style='font-family:sans-serif;text-align:center;padding:40px;'><h2>保存しました。再起動します...</h2></body></html>");
  delay(500);
  ESP.restart();
}

void startConfigPortal() {
  initLittleFS();
  digitalWrite(LED_PIN, HIGH);

  String cleanId = kotaiID;
  cleanId.trim();
  String apSsid = cleanId.length() > 0 ? ("ESP32_Config_AP_" + cleanId) : "ESP32_Config_AP";
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSsid.c_str());
  Serial.printf("AP起動: SSID=%s IP=%s\n", apSsid.c_str(), WiFi.softAPIP().toString().c_str());

  WIFI_IP_TEXT = "-";
  WIFI_RSSI_HTML = rssiToHtml(-999, false);

  if (WIFI_SSID.length() > 0) {
    WiFi.persistent(false);
    WiFi.setSleep(false);
    WiFi.begin(WIFI_SSID.c_str(), WIFI_PASSWORD.c_str());
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < 5000) delay(100);
    if (WiFi.status() == WL_CONNECTED) {
      WIFI_IP_TEXT = WiFi.localIP().toString();
      WIFI_RSSI_HTML = rssiToHtml(WiFi.RSSI(), true);
    } else {
      WIFI_RSSI_HTML = "<span style='color:#FF3B30;font-weight:900'>未接続（SSID/Pass確認）</span>";
    }
  }

  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.begin();

  while (true) {
    static uint32_t last = 0;
    if (millis() - last > 2000) {
      last = millis();
      if (WiFi.status() == WL_CONNECTED) {
        WIFI_IP_TEXT = WiFi.localIP().toString();
        WIFI_RSSI_HTML = rssiToHtml(WiFi.RSSI(), true);
      } else {
        WIFI_IP_TEXT = "-";
        WIFI_RSSI_HTML = rssiToHtml(-999, false);
      }
    }
    server.handleClient();
    delay(10);
  }
}

// ===== メイン処理 =====
void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  pinMode(CONFIG_BUTTON_PIN, INPUT_PULLUP);
  pinMode(SENSOR_POWER_PIN, OUTPUT);
  digitalWrite(SENSOR_POWER_PIN, LOW);

  initLittleFS();
  WiFi.mode(WIFI_STA);
  loadSettings();

  if (!ENABLE_DISCORD_COOLDOWN) discordCooldownSec = 0;

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (cause == ESP_SLEEP_WAKEUP_TIMER && ENABLE_DISCORD_COOLDOWN && discordCooldownSec > 0) {
    discordCooldownSec = max<int32_t>(0, discordCooldownSec - (int32_t)sleepSec);
  }

  if (digitalRead(CONFIG_BUTTON_PIN) == LOW) {
    startConfigPortal();
  }

  float temperature = measureTempC();
  Serial.printf("計測温度: %.2f ℃\n", temperature);

  bool sendToDiscord = false;
  String msg;
  if (temperature == -127.0) {
    msg = "⚠️ DS18B20 read failed. Temp: -127.0°C";
    sendToDiscord = true;
  } else if (temperature > thresholdTemp) {
    msg = "🔥 異常温度: " + String(temperature) + "°C (ID:" + kotaiID + ")";
    sendToDiscord = true;
  }

  bool wifiOK = connectWiFi(15000);
  if (!wifiOK) {
    logWifiScanSummary();
    wifiHardReset();
    WiFi.mode(WIFI_STA);
    delay(50);
    wifiOK = connectWiFi(15000);
    if (!wifiOK) logWifiScanSummary();
  }

  String deviceId = kotaiID;
  deviceId.trim();
  String chId = normalizeChannelId(deviceId);

  time_t nowSec = 0;
  if (wifiOK) {
    nowSec = syncNtpEpochSec();
    flushFirebaseQueue();

    if (ENABLE_DISCORD && sendToDiscord && DISCORD_WEBHOOK.length() > 0) {
      if (!(ENABLE_DISCORD_COOLDOWN && discordCooldownSec > 0)) {
        String cid, tok;
        if (splitDiscordWebhook(DISCORD_WEBHOOK, cid, tok)) {
          discord.begin(cid, tok);
          discord.send(msg);
          discordCooldownSec = ENABLE_DISCORD_COOLDOWN ? DISCORD_COOLDOWN_DEFAULT_SEC : 0;
        }
      }
    }
  }

  sendOrQueueFirebase(chId, temperature, wifiOK, nowSec, cause);

  wifiOff();
  digitalWrite(LED_PIN, LOW);
  goSleep();
}

void loop() {}
