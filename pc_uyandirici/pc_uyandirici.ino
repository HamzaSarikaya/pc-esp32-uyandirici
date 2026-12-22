#include <WiFi.h>
#include <WiFiUDP.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <UniversalTelegramBot.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>
#include "mbedtls/md.h"
#include "ping/ping_sock.h"
#include "lwip/ip_addr.h"
#include "secrets.h"   // WIFI_SSID, WIFI_PASS, BOT_TOKEN, CHAT_ID, OTA_PASS, API_KEY, HEALTHCHECK_URL, PC_MAC

// ---------- AYARLAR ----------
const String ALLOWED_CHAT_ID = CHAT_ID;

IPAddress localIP(192, 168, 1, 120);   // ESP32'nin sabit IP'si
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress dns1(192, 168, 1, 1);
IPAddress dns2(8, 8, 8, 8);

IPAddress pcIP(192, 168, 1, 104);      // Açılacak PC'nin IP'si
uint8_t pcMac[6] = PC_MAC;             // secrets.h içinde: {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}

const long TIME_ZONE_SEC = 3 * 3600;                 // Türkiye (UTC+3)
const unsigned long CHECK_INTERVAL = 2000;           // Telegram kontrol aralığı
const unsigned long WAKE_TIMEOUT = 120000;           // PC açıldı mı bekleme süresi
const unsigned long WIFI_LOST_RESTART = 300000;      // WiFi bu kadar kesilirse yeniden başla
const unsigned long WIFI_BOOT_WAIT = 180000;         // açılışta WiFi için en fazla bekleme, sonra yeniden başla
const unsigned long WIFI_BOOT_RETRY = 20000;         // açılışta bağlanmayı yeniden deneme aralığı
const unsigned long WIFI_RETRY_INTERVAL = 10000;     // çalışırken yeniden bağlanma aralığı (sık çağrı denemeyi yarıda keser)
const uint32_t NET_TIMEOUT_SEC = 8;                  // sunucuya bağlanma / yazma süresi
const uint32_t TLS_TIMEOUT_SEC = 12;                 // TLS el sıkışması (kütüphane varsayılanı 120 sn, watchdog'u aşıyordu)
const uint32_t WATCHDOG_SEC = 90;                    // tek bir ağ işleminin en kötü süresinden (DNS dahil ~70 sn) uzun olmalı
const unsigned long PC_MONITOR_INTERVAL = 30000;     // PC yoklama aralığı
const unsigned long AC_COOLDOWN = 60000;             // /ac tekrar bekleme
const unsigned long RATE_WINDOW = 20000;             // spam penceresi
const int RATE_MAX = 5;                              // pencerede en fazla komut
const unsigned long RATE_WARN_INTERVAL = 30000;      // spam uyarısı aralığı
const unsigned long UNAUTH_WARN_INTERVAL = 600000;   // yetkisiz kişi uyarısı aralığı
const uint32_t MIN_FREE_HEAP = 30000;                // altına inerse yeniden başla
const uint32_t MIN_LARGEST_BLOCK = 16000;            // en büyük boş blok bunun altına inerse (parçalanma) yeniden başla
const long MAX_TIMER_MIN = 10080;                    // en fazla 7 gün
const unsigned long CMD_TTL = 120000;                // PC komutu bu sürede alınmazsa düşer
const unsigned long CONFIRM_TTL = 30000;             // onay süresi
const unsigned long AGENT_ALIVE_MS = 45000;         // PC ajanı bu sürede görüldüyse "aktif"
const unsigned long SHUTDOWN_WATCH = 240000;         // kapatma komutundan sonra bekleme
const unsigned long HEARTBEAT_INTERVAL = 300000;     // dış izleme sinyali aralığı
const unsigned long TELEGRAM_HEALTH_INTERVAL = 120000;
const unsigned long TELEGRAM_FAIL_FALLBACK = 900000; // 15 dk Telegram'a ulaşılamazsa doğrulamasız moda geç

const char* KEYBOARD =
  "[[\"PC'yi Aç\",\"Durum\"],"
  "[\"Zamanlayıcı Kur\",\"Zamanlayıcı Durumu\"],"
  "[\"Zamanlayıcıyı İptal Et\",\"Bilgi\"],"
  "[\"Geçmiş\",\"Güç Menüsü\"]]";
const char* KEYBOARD_TIMER =
  "[[\"30 dk\",\"1 saat\",\"2 saat\"],"
  "[\"5 saat\",\"8 saat\",\"12 saat\"],"
  "[\"Vazgeç\"]]";
const char* KEYBOARD_POWER =
  "[[\"Kilitle\",\"Uyku\"],"
  "[\"Yeniden Başlat\",\"Bilgisayarı Kapat\"],"
  "[\"RustDesk'i Başlat\"],"
  "[\"Kapatmayı İptal Et\",\"Geri\"]]";
const char* KEYBOARD_CONFIRM = "[[\"Evet, onaylıyorum\",\"Vazgeç\"]]";
const char* KEYBOARD_TIMER_TYPE =
  "[[\"PC Açılsın\",\"PC Kapansın\"],"
  "[\"PC Uykuya Geçsin\"],"
  "[\"Vazgeç\"]]";

// ---------- DURUM ----------
// Telegram istemcisi: her bağlantı denemesinden önce watchdog'u besler, WiFi yoksa hiç beklemez.
// Kütüphane her isteği connect() ile başlattığı için art arda gelen yavaş istekler watchdog'u tetiklemez.
class TelegramClient : public WiFiClientSecure {
public:
  using WiFiClientSecure::connect;
  int connect(const char* host, uint16_t port) override {
    esp_task_wdt_reset();
    int ok = WiFi.status() == WL_CONNECTED ? WiFiClientSecure::connect(host, port) : 0;
    if (!ok) delay(250);   // kütüphane hemen tekrar dener, boşa dönmesin
    return ok;
  }
};

TelegramClient securedClient;
UniversalTelegramBot bot(BOT_TOKEN, securedClient);
WebServer server(80);
Preferences prefs;

unsigned long lastCheck = 0;
unsigned long wifiLostSince = 0;
unsigned long lastWifiRetry = 0;

// WiFi kopma kaydı (olaylar WiFi görevinde gelir, loop() içinde günlüğe yazılır)
static portMUX_TYPE wifiMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool wifiEverUp = false;
static volatile bool wifiDropOpen = false;    // kopuk, henüz geri gelmedi
static volatile bool wifiDropReady = false;   // geri geldi, günlüğe yazılacak
static volatile uint8_t wifiDropReason = 0;
static volatile uint8_t wifiFailReason = 0;   // en son başarısızlık sebebi
static volatile unsigned long wifiDropAt = 0;
static volatile unsigned long wifiUpAt = 0;
int lastRssi = 0;
int wifiDropCount = 0;
unsigned long bootWifiMs = 0;
unsigned long ntpStart = 0;   // saat beklemeye başlanan an
String wifiLog = "";        // son WiFi kopmaları, en yenisi üstte (en fazla 10 satır)

bool waitingForPc = false;
unsigned long wakeStart = 0;
unsigned long lastWakePing = 0;
String wakeChatId = "";
unsigned long lastAcTime = 0;
unsigned long lastWakeResend = 0;

bool pcWasOnline = false;
int pcFailCount = 0;
unsigned long lastMonitor = 0;

uint32_t wakeAtEpoch = 0;   // zamanlayıcı (0 = yok)
bool awaitingMinutes = false;
bool awaitingTimerType = false;
String pendingTimerType = "";   // zamanlayıcı kurarken seçilen tür: "ac", "kapat", "uyku"
uint32_t stopAtEpoch = 0;       // kapatma/uyku zamanlayıcısı (0 = yok)
String stopKind = "";           // "kapat" veya "uyku"
unsigned long cmdTtl = 120000;  // sıradaki PC komutunun geçerlilik süresi
bool confirmWakeFirst = false;  // onaydan sonra önce PC uyandırılacak mı
String eventLog = "";       // son olaylar, en yenisi üstte (en fazla 10 satır)

unsigned long rateWindowStart = 0;
int rateCount = 0;
unsigned long lastRateWarn = 0;
unsigned long lastUnauthWarn = 0;

// PC güç komutları (PC'deki ajan sıraya alınan komutu ESP'den çeker)
String pendingCmd = "";
unsigned long cmdQueued = 0;
String confirmCmd = "";
unsigned long confirmStart = 0;
unsigned long lastAgentPoll = 0;
bool shutdownExpected = false;
unsigned long shutdownExpectedAt = 0;
String shutdownKind = "";

// Telegram bağlantı sağlığı ve TLS doğrulama durumu
bool tlsVerified = false;
bool certFallback = false;
bool certFallbackNotice = false;
unsigned long lastHealth = 0;
unsigned long lastTelegramOk = 0;
unsigned long telegramFailSince = 0;
unsigned long lastHeartbeat = 0;
uint32_t lastAliveEpoch = 0;     // ESP'nin en son "yaşıyorum" dediği an (elektrik kesintisi süresi için)
unsigned long lastAliveSave = 0;
String outageText = "";
bool memTestPending = false;     // /test-bellek isteğiyle tetiklenen bellek testi

// Yerel API: tekrar oynatma (replay) koruması
String recentSigs[16];
int recentSigIdx = 0;

// ---------- PING (ESP-IDF, ek kütüphane yok) ----------
static volatile bool pingGotReply = false;
static volatile bool pingFinished = false;
static volatile bool pingSetupFailed = false;   // ping başlatılamadıysa (bellek az) PC durumu "bilinmiyor"

static void onPingSuccess(esp_ping_handle_t hdl, void* args) { pingGotReply = true; }
static void onPingEnd(esp_ping_handle_t hdl, void* args) { pingFinished = true; }

bool pcIsOnline() {
  pingGotReply = false;
  pingFinished = false;
  pingSetupFailed = false;

  ip_addr_t target;
  IP_ADDR4(&target, pcIP[0], pcIP[1], pcIP[2], pcIP[3]);

  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.target_addr = target;
  cfg.count = 2;
  cfg.timeout_ms = 1000;

  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = onPingSuccess;
  cbs.on_ping_end = onPingEnd;

  esp_ping_handle_t handle;
  if (esp_ping_new_session(&cfg, &cbs, &handle) != ESP_OK) {
    pingSetupFailed = true;
    return false;
  }
  esp_ping_start(handle);

  unsigned long start = millis();
  while (!pingFinished && millis() - start < 5000) delay(50);

  esp_ping_stop(handle);
  esp_ping_delete_session(handle);
  return pingGotReply;
}

// ---------- YARDIMCILAR ----------
void sendMagicPacket() {
  uint8_t packet[102];
  memset(packet, 0xFF, 6);
  for (int i = 1; i <= 16; i++) memcpy(&packet[i * 6], pcMac, 6);

  IPAddress targets[2] = {IPAddress(255, 255, 255, 255), IPAddress(192, 168, 1, 255)};
  WiFiUDP udp;
  for (int rep = 0; rep < 3; rep++) {
    for (int t = 0; t < 2; t++) {
      udp.beginPacket(targets[t], 9);
      udp.write(packet, sizeof(packet));
      udp.endPacket();
    }
    delay(100);
  }
}

String uptimeText() {
  unsigned long s = millis() / 1000;
  unsigned long d = s / 86400;
  unsigned long h = (s % 86400) / 3600;
  unsigned long m = (s % 3600) / 60;
  return String(d) + " gün " + String(h) + " saat " + String(m) + " dk";
}

bool timeValid() {
  return time(nullptr) > 24 * 3600;
}

String clockText(uint32_t epoch) {
  time_t t = (time_t)epoch;
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[24];
  strftime(buf, sizeof(buf), "%d.%m %H:%M", &tmv);
  return String(buf);
}

// Son 10 satırı saatiyle birlikte kalıcı olarak tutar
void addLogLine(String& log, const char* key, const String& msg) {
  String stamp = timeValid() ? clockText((uint32_t)time(nullptr))
                             : ("açılıştan " + String(millis() / 60000) + " dk");
  log = stamp + "  " + msg + "\n" + log;

  int count = 0;
  for (unsigned int i = 0; i < log.length(); i++) {
    if (log[i] == '\n' && ++count == 10) {
      log = log.substring(0, i + 1);
      break;
    }
  }
  prefs.putString(key, log);
}

void logEvent(const String& msg) { addLogLine(eventLog, "log", msg); }
void logWifi(const String& msg) { addLogLine(wifiLog, "wlog", msg); }

String durationText(long secs) {
  if (secs < 0) secs = 0;
  long mins = secs / 60;
  if (mins < 60) return String(mins) + " dk";
  return String(mins / 60) + " sa " + String(mins % 60) + " dk";
}

String resetReasonText() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "güç verildi";
    case ESP_RST_SW:       return "yazılımdan yeniden başlatma";
    case ESP_RST_PANIC:    return "çökme";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "düşük voltaj";
    default:               return "diğer";
  }
}

// ---------- WIFI ----------
String wifiReasonText(uint8_t reason) {
  String t;
  switch (reason) {
    case 0:   return "sebep bilinmiyor";
    case 2:   t = "oturum düştü"; break;
    case 4:   t = "modem hareketsiz saydı"; break;
    case 8:   t = "bağlantı bırakıldı"; break;
    case 15:
    case 204: t = "şifre el sıkışması zaman aşımı"; break;
    case 200: t = "modem sinyali kayboldu"; break;
    case 201: t = "ağ bulunamadı"; break;
    case 202: t = "kimlik doğrulama hatası"; break;
    case 203: t = "modem kabul etmedi"; break;
    case 205: t = "bağlantı kurulamadı"; break;
    default:  t = "diğer"; break;
  }
  return t + ", kod " + String(reason);
}

void onWifiDisconnected(WiFiEvent_t event, WiFiEventInfo_t info) {
  uint8_t reason = info.wifi_sta_disconnected.reason;
  unsigned long now = millis();
  portENTER_CRITICAL(&wifiMux);
  wifiFailReason = reason;
  if (wifiEverUp && !wifiDropOpen) {   // kopmanın ilk sebebi önemli, sonraki denemeler değil
    if (!wifiDropReady) {              // önceki kopma daha yazılmadıysa tek kopma sayılır
      wifiDropReason = reason;
      wifiDropAt = now;
    }
    wifiDropReady = false;
    wifiDropOpen = true;
  }
  portEXIT_CRITICAL(&wifiMux);
}

void onWifiGotIp(WiFiEvent_t event, WiFiEventInfo_t info) {
  unsigned long now = millis();
  portENTER_CRITICAL(&wifiMux);
  wifiEverUp = true;
  if (wifiDropOpen) {
    wifiUpAt = now;
    wifiDropOpen = false;
    wifiDropReady = true;
  }
  portEXIT_CRITICAL(&wifiMux);
}

// Biten kopmayı günlüğe yazar, sinyal gücünü izler
void trackWifi() {
  portENTER_CRITICAL(&wifiMux);
  bool ready = wifiDropReady;
  unsigned long secs = (wifiUpAt - wifiDropAt) / 1000;
  uint8_t reason = wifiDropReason;
  wifiDropReady = false;
  portEXIT_CRITICAL(&wifiMux);
  if (ready) {
    wifiDropCount++;
    logWifi(String(secs) + " sn koptu (" + wifiReasonText(reason) + "), sinyal " +
            String(lastRssi) + " > " + String(WiFi.RSSI()) + " dBm");
  }
  int rssi = WiFi.RSSI();
  if (rssi != 0) lastRssi = rssi;
}

// Nedenini kaydedip yeniden başlar (açılış mesajında gösterilir)
void restartWithNote(const String& note) {
  if (prefs.getString("rstnote", "") != note) prefs.putString("rstnote", note);
  ESP.restart();
}

void connectWiFi() {
  WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent(onWifiGotIp, ARDUINO_EVENT_WIFI_STA_GOT_IP);
  WiFi.persistent(false);   // her bağlanışta ayarları flash'a yazma
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);     // WiFi uyku modu kapalı: daha düşük gecikme
  WiFi.config(localIP, gateway, subnet, dns1, dns2);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  unsigned long lastTry = start;
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - start > WIFI_BOOT_WAIT) {
      restartWithNote("Açılışta WiFi'ye bağlanılamadı (" + wifiReasonText(wifiFailReason) + ").");
    }
    if (millis() - lastTry > WIFI_BOOT_RETRY) {
      lastTry = millis();
      WiFi.reconnect();
    }
    delay(500);
  }
  bootWifiMs = millis() - start;
}

// ESP yeniden başladığında Telegram'da bekleyen eski komutları çalıştırma
void drainOldMessages() {
  int count = bot.getUpdates(bot.last_message_received + 1);
  while (count) {
    count = bot.getUpdates(bot.last_message_received + 1);
  }
}

// ---------- TLS DOĞRULAMA ----------
void applyStrictTls() {
  securedClient.setCACert(TELEGRAM_CERTIFICATE_ROOT);
  tlsVerified = true;
}

void applyInsecureTls() {
  securedClient.setInsecure();
  tlsVerified = false;
}

// ---------- ZAMANLAYICI ----------
bool scheduleWake(long minutes) {
  if (!timeValid()) return false;
  wakeAtEpoch = (uint32_t)time(nullptr) + (uint32_t)minutes * 60;
  prefs.putUInt("wakeAt", wakeAtEpoch);
  logEvent("Zamanlayıcı kuruldu: " + String(minutes) + " dk");
  return true;
}

void cancelWake() {
  if (wakeAtEpoch != 0) logEvent("Zamanlayıcı iptal edildi");
  wakeAtEpoch = 0;
  prefs.putUInt("wakeAt", 0);
}

bool scheduleStop(const String& kind, long minutes) {
  if (!timeValid()) return false;
  stopAtEpoch = (uint32_t)time(nullptr) + (uint32_t)minutes * 60;
  stopKind = kind;
  prefs.putUInt("stopAt", stopAtEpoch);
  prefs.putString("stopKind", stopKind);
  logEvent("Kapatma zamanlayıcısı kuruldu: " + kind + ", " + String(minutes) + " dk");
  return true;
}

void cancelStop() {
  if (stopAtEpoch != 0) logEvent("Kapatma zamanlayıcısı iptal edildi");
  stopAtEpoch = 0;
  stopKind = "";
  prefs.putUInt("stopAt", 0);
}

String remainingText(uint32_t epoch) {
  long secs = (long)epoch - (long)time(nullptr);
  if (secs < 0) secs = 0;
  long mins = secs / 60;
  return String(mins / 60) + " saat " + String(mins % 60) + " dk sonra (" + clockText(epoch) + ")";
}

String timerText() {
  if (wakeAtEpoch == 0 && stopAtEpoch == 0) return "Zamanlayıcı yok.";
  if (!timeValid()) return "Zamanlayıcı var ama saat alınamadı.";
  String s = "";
  if (wakeAtEpoch != 0) s += "PC açılacak: " + remainingText(wakeAtEpoch);
  if (stopAtEpoch != 0) {
    if (s.length() > 0) s += "\n";
    s += String(stopKind == "uyku" ? "PC uykuya geçecek: " : "PC kapanacak: ") + remainingText(stopAtEpoch);
  }
  return s;
}

// "30", "30 dk", "2 saat", "1 gün" -> dakika (geçersizse 0)
long parseMinutes(String t) {
  t.toLowerCase();
  t.trim();
  long n = t.toInt();
  if (n <= 0) return 0;
  if (t.indexOf("saat") >= 0) n *= 60;
  else if (t.indexOf("gün") >= 0 || t.indexOf("gun") >= 0) n *= 1440;
  return n;
}

// ---------- PC AÇMA ----------
void beginWake(const String& chatId, const String& reason) {
  if (pcIsOnline()) {
    bot.sendMessage(chatId, reason + ": PC zaten açık.", "");
    return;
  }
  sendMagicPacket();
  logEvent("Uyandırma sinyali gönderildi (" + reason + ")");
  waitingForPc = true;
  wakeStart = millis();
  lastWakePing = millis();
  wakeChatId = chatId;
  lastAcTime = millis();
  lastWakeResend = millis();
  bot.sendMessage(chatId, reason + ": uyandırma sinyali gönderildi, PC açılıyor...", "");
}

void checkWake() {
  if (!waitingForPc) return;
  if (millis() - lastWakePing < 5000) return;
  lastWakePing = millis();

  // PC henüz açılmadıysa sinyali 30 sn'de bir tekrarla (tek paket kaçmış olabilir)
  if (millis() - lastWakeResend >= 30000 && millis() - wakeStart < WAKE_TIMEOUT) {
    sendMagicPacket();
    lastWakeResend = millis();
  }

  if (pcIsOnline()) {
    pcWasOnline = true;
    pcFailCount = 0;
    waitingForPc = false;
    logEvent("PC açıldı (" + String((millis() - wakeStart) / 1000) + " sn içinde)");
    bot.sendMessage(wakeChatId, "PC açıldı (" + String((millis() - wakeStart) / 1000) + " sn içinde).", "");
  } else if (millis() - wakeStart > WAKE_TIMEOUT) {
    waitingForPc = false;
    logEvent("PC açılmadı ya da ping cevap vermedi");
    bot.sendMessage(wakeChatId, "PC açılmadı ya da ping cevap vermiyor.", "");
  }
}

void checkWakeTimer() {
  if (wakeAtEpoch == 0) return;

  bool due;
  bool clockOk = timeValid();
  if (clockOk) {
    due = (uint32_t)time(nullptr) >= wakeAtEpoch;   // kesintiden sonra geç kalsa da hemen tetiklenir
  } else {
    due = millis() - ntpStart > 180000;   // saat hiç alınamadıysa: hiç açmamaktansa erken aç
  }
  if (!due) return;

  wakeAtEpoch = 0;
  prefs.putUInt("wakeAt", 0);
  logEvent(clockOk ? "Zamanlayıcı doldu" : "Zamanlayıcı doldu (saat alınamadı, erken uyandırma)");
  beginWake(ALLOWED_CHAT_ID, "Zamanlayıcı doldu");
}

// Kapatma/uyku zamanlayıcısı: süre dolunca ajan üzerinden zorlamadan kapatır ya da uyutur
void checkStopTimer() {
  if (stopAtEpoch == 0 || !timeValid()) return;   // saat yoksa tetikleme (yanlışlıkla kapatmamak için)
  long late = (long)time(nullptr) - (long)stopAtEpoch;
  if (late < 0) return;

  String kind = stopKind;
  stopAtEpoch = 0;
  stopKind = "";
  prefs.putUInt("stopAt", 0);
  String what = kind == "uyku" ? "uykuya alma" : "kapatma";

  if (late > 600) {
    logEvent("Zamanlayıcı süresi geçmişti, uygulanmadı: " + what);
    bot.sendMessage(ALLOWED_CHAT_ID,
      "Zamanlayıcı (" + what + ") " + String(late / 60) +
      " dk gecikmeyle fark edildi (elektrik/bağlantı kesintisi?), güvenlik için uygulanmadı.", "");
    return;
  }

  logEvent("Zamanlayıcı doldu: " + what);
  if (!agentAlive()) {
    if (pcIsOnline()) {
      bot.sendMessage(ALLOWED_CHAT_ID, "Zamanlayıcı doldu ama PC ajanı yanıt vermiyor, PC açık kaldı.", "");
    } else {
      bot.sendMessage(ALLOWED_CHAT_ID, "Zamanlayıcı doldu: PC zaten kapalı ya da uykuda, bir şey yapılmadı.", "");
    }
    return;
  }
  queueCommand(kind);
  bot.sendMessage(ALLOWED_CHAT_ID, "Zamanlayıcı doldu: " + what + " komutu PC'ye gönderiliyor.", "");
}

// PC açılıp kapandığında haber ver
void monitorPc() {
  if (waitingForPc) return;
  if (millis() - lastMonitor < PC_MONITOR_INTERVAL) return;
  lastMonitor = millis();

  // Kapatma komutu verildi ama PC hâlâ açıksa kullanıcıyı bilgilendir
  if (shutdownExpected && millis() - shutdownExpectedAt > SHUTDOWN_WATCH) {
    shutdownExpected = false;
    if (shutdownKind != "uyku" && pcIsOnline()) {
      logEvent("PC kapanmadı (uygulama engelliyor olabilir)");
      bot.sendMessage(ALLOWED_CHAT_ID,
        "PC hâlâ açık. Bir uygulama kapanmayı engelliyor olabilir (kaydedilmemiş iş?). Zorlanmadı.", "");
      return;
    }
  }

  bool online = pcIsOnline();
  if (pingSetupFailed) return;   // ping başlatılamadı (bellek az): PC durumu bilinmiyor, yanlış alarm verme
  if (online) {
    if (!pcWasOnline) {
      logEvent("PC açıldı");
      bot.sendMessage(ALLOWED_CHAT_ID, "PC açıldı.", "");
    }
    pcWasOnline = true;
    pcFailCount = 0;
    return;
  }

  pcFailCount++;
  if (pcWasOnline && pcFailCount >= 2) {
    pcWasOnline = false;
    if (shutdownExpected) {
      shutdownExpected = false;
      logEvent("PC komutla kapandı (" + shutdownKind + ")");
      String msg = shutdownKind == "uyku" ? "PC uykuya geçti." :
                   shutdownKind == "yeniden" ? "PC kapandı, yeniden başlatılıyor..." : "PC kapandı.";
      bot.sendMessage(ALLOWED_CHAT_ID, msg, "");
      return;
    }
    logEvent("PC kapandı ya da bağlantı kesildi");
    // Zamanlayıcı varsa planlı uyku sayılır, uyarı verme
    if (wakeAtEpoch == 0) {
      bot.sendMessage(ALLOWED_CHAT_ID, "PC kapandı ya da ağ bağlantısı kesildi (elektrik kesintisi olabilir).", "");
    }
  }
}

// ---------- TELEGRAM ----------
bool allowCommand(const String& chatId) {
  unsigned long now = millis();
  if (now - rateWindowStart > RATE_WINDOW) {
    rateWindowStart = now;
    rateCount = 0;
  }
  rateCount++;
  if (rateCount <= RATE_MAX) return true;

  if (lastRateWarn == 0 || now - lastRateWarn > RATE_WARN_INTERVAL) {
    lastRateWarn = now;
    bot.sendMessage(chatId, "Çok fazla komut gönderdin. Biraz bekle, fazlalar yok sayıldı.", "");
  }
  return false;
}

void warnUnauthorized(const String& chatId, const String& name) {
  if (lastUnauthWarn != 0 && millis() - lastUnauthWarn < UNAUTH_WARN_INTERVAL) return;
  lastUnauthWarn = millis();
  bot.sendMessage(ALLOWED_CHAT_ID, "Yetkisiz biri bota yazdı. Ad: " + name + ", ID: " + chatId, "");
}

void sendMain(const String& chatId, const String& text) {
  bot.sendMessageWithReplyKeyboard(chatId, text, "", KEYBOARD, true);
}

void sendHelp(const String& chatId) {
  sendMain(chatId,
    "Komutlar:\n"
    "PC'yi Aç - PC'yi uyandırır\n"
    "Durum - PC açık mı\n"
    "Zamanlayıcı Kur - kaç dakika sonra açılsın seçersin\n"
    "Zamanlayıcı Durumu - kalan süre\n"
    "Zamanlayıcıyı İptal Et\n"
    "Bilgi - ESP bilgisi\n"
    "Geçmiş - son olaylar\n"
    "Güç Menüsü - kilitle, uyku, yeniden başlat, kapat, RustDesk'i başlat\n\n"
    "Yazarak da kullanabilirsin: /ac, /durum, /zamanla 120, /zamanlayici, /iptal, /bilgi, /gecmis, "
    "/kilitle, /uyku, /yenidenbaslat, /kapat");
}

void askTimerType(const String& chatId) {
  awaitingTimerType = true;
  bot.sendMessageWithReplyKeyboard(chatId, "Süre dolunca ne yapılsın?", "", KEYBOARD_TIMER_TYPE, true, true);
}

void askMinutes(const String& chatId) {
  awaitingMinutes = true;
  String verb = pendingTimerType == "kapat" ? "kapansın"
              : pendingTimerType == "uyku" ? "uykuya geçsin" : "açılsın";
  bot.sendMessageWithReplyKeyboard(
    chatId,
    "Kaç dakika sonra PC " + verb + "? Aşağıdan seç ya da sadece sayı yaz (dakika).",
    "", KEYBOARD_TIMER, true, true);
}

void setTimerAndReply(const String& chatId, long mins) {
  if (mins < 1 || mins > MAX_TIMER_MIN) {
    sendMain(chatId, "Süre 1 ile 10080 dakika arasında olmalı.");
    return;
  }
  String type = pendingTimerType.length() > 0 ? pendingTimerType : String("ac");
  pendingTimerType = "";
  bool ok = (type == "ac") ? scheduleWake(mins) : scheduleStop(type, mins);
  if (!ok) {
    sendMain(chatId, "Saat alınamadığı için zamanlayıcı kurulamadı.");
    return;
  }
  String warn = "";
  if (type != "ac" && !agentAlive()) {
    warn = "\n\nNot: PC ajanı şu an yanıt vermiyor. Süre dolduğunda PC açıksa ve ajan hâlâ yanıtsızsa komut iletilemez, "
           "sana haber veririm.";
  }
  sendMain(chatId, "Zamanlayıcı kuruldu.\n" + timerText() + warn);
}

// ---------- PC GÜÇ KOMUTLARI ----------
bool agentAlive() {
  return lastAgentPoll != 0 && millis() - lastAgentPoll < AGENT_ALIVE_MS;
}

void queueCommandTtl(const String& cmd, unsigned long ttl) {
  pendingCmd = cmd;
  cmdQueued = millis();
  cmdTtl = ttl;
  logEvent("PC komutu: " + cmd);
}

void queueCommand(const String& cmd) {
  queueCommandTtl(cmd, CMD_TTL);
}

void askConfirm(const String& chatId, const String& cmd) {
  confirmWakeFirst = false;
  String warn = "";
  if (!agentAlive()) {
    if (pcIsOnline()) {
      sendMain(chatId, "PC açık ama PC ajanı yanıt vermiyor (ajan en geç 5 dk içinde kendini yeniden başlatır). Komut iletilemez.");
      return;
    }
    if (cmd == "uyku") {
      sendMain(chatId, "PC zaten kapalı ya da uykuda görünüyor, bir şey yapılmadı.");
      return;
    }
    confirmWakeFirst = true;
    warn = "\n\nPC şu an kapalı ya da uykuda görünüyor. Onaylarsan önce uyandırırım, sonra komutu iletirim. "
           "Uykudaysa çalışır. Tamamen kapalıysa ve Windows oturumu açılmazsa ajan başlamaz, komut iletilemez. "
           "Zaten tamamen kapalıysa hiçbir şey yapmana gerek yok, 'Vazgeç' de.";
  }
  confirmCmd = cmd;
  confirmStart = millis();
  String detail;
  if (cmd == "kapat") {
    detail = "PC kapatılsın mı?\nBaşlat menüsündeki 'Bilgisayarı kapat' gibi çalışır: açık uygulamalara "
             "kapanma isteği gider, 30 sn sonra kapanış başlar. Kaydedilmemiş iş varsa kapanmayabilir, zorlanmaz.";
  } else if (cmd == "uyku") {
    detail = "PC uykuya alınsın mı?\nUyurken ağdan erişilemez. Sonra 'PC'yi Aç' ile uyandırabilirsin.";
  } else {
    detail = "PC yeniden başlatılsın mı?\n30 sn sonra yeniden başlatma başlar, kaydedilmemiş iş varsa zorlanmaz.";
  }
  bot.sendMessageWithReplyKeyboard(chatId, detail + warn + "\n\n30 sn içinde onayla.", "", KEYBOARD_CONFIRM, true, true);
}

void onCommandDelivered(const String& cmd) {
  String msg;
  if (cmd == "kapat") {
    shutdownExpected = true; shutdownExpectedAt = millis(); shutdownKind = cmd;
    msg = "Komut PC'ye ulaştı. 30 sn içinde kapanış başlayacak. İptal için: Güç Menüsü > Kapatmayı İptal Et.";
  } else if (cmd == "yeniden") {
    shutdownExpected = true; shutdownExpectedAt = millis(); shutdownKind = cmd;
    msg = "Komut PC'ye ulaştı. 30 sn içinde yeniden başlatma başlayacak. İptal için: Güç Menüsü > Kapatmayı İptal Et.";
  } else if (cmd == "uyku") {
    shutdownExpected = true; shutdownExpectedAt = millis(); shutdownKind = cmd;
    msg = "Komut PC'ye ulaştı, PC uykuya geçiyor.";
  } else if (cmd == "kilit") {
    msg = "PC kilitlendi.";
  } else if (cmd == "rustdesk") {
    msg = "Komut PC'ye ulaştı, RustDesk servisi başlatılıyor. Birkaç saniye sonra bağlanmayı dene.";
  } else if (cmd == "iptal") {
    shutdownExpected = false;
    msg = "İptal komutu PC'ye ulaştı.";
  } else {
    return;
  }
  sendMain(ALLOWED_CHAT_ID, msg);
}

void checkCommandExpiry() {
  if (pendingCmd.length() > 0 && millis() - cmdQueued > cmdTtl) {
    logEvent("PC komutu zaman aşımı: " + pendingCmd);
    bot.sendMessage(ALLOWED_CHAT_ID,
      "PC komutu almadı (" + pendingCmd + "). Ajan çalışmıyor ya da PC uykuda olabilir.", "");
    pendingCmd = "";
  }
}

// Buton yazılarını ve yazılan komutları tek komuta çevirir
String normalize(String t) {
  t.trim();
  if (t == "PC'yi Aç") return "/ac";
  if (t == "Durum") return "/durum";
  if (t == "Zamanlayıcı Kur") return "/zamanla";
  if (t == "Zamanlayıcı Durumu") return "/zamanlayici";
  if (t == "Zamanlayıcıyı İptal Et") return "/iptal";
  if (t == "Bilgi") return "/bilgi";
  if (t == "Geçmiş") return "/gecmis";
  if (t == "Yardım") return "/yardim";
  if (t == "Güç Menüsü") return "/guc";
  if (t == "Kilitle") return "/kilitle";
  if (t == "Uyku") return "/uyku";
  if (t == "Yeniden Başlat") return "/yenidenbaslat";
  if (t == "Bilgisayarı Kapat") return "/kapat";
  if (t == "Kapatmayı İptal Et") return "/kapatiptal";
  if (t == "RustDesk'i Başlat") return "/rustdesk";
  if (t == "Geri") return "/geri";
  if (t == "Evet, onaylıyorum") return "/onay";
  if (t.startsWith("/")) {
    t.toLowerCase();
    t.replace("ı", "i");
  }
  return t;
}

void handleMessages(int count) {
  for (int i = 0; i < count; i++) {
    String chatId = bot.messages[i].chat_id;
    String text = bot.messages[i].text;

    if (chatId != ALLOWED_CHAT_ID) {
      warnUnauthorized(chatId, bot.messages[i].from_name);
      continue;
    }
    if (!allowCommand(chatId)) continue;

    text.trim();
    String cmd = normalize(text);

    // Güç komutu onayı bekleniyorsa: sadece "Evet, onaylıyorum" kabul edilir
    if (confirmCmd.length() > 0) {
      String c = confirmCmd;
      bool wakeFirst = confirmWakeFirst;
      confirmCmd = "";
      confirmWakeFirst = false;
      if (cmd == "/onay" && millis() - confirmStart < CONFIRM_TTL) {
        if (wakeFirst) {
          beginWake(chatId, "Komut öncesi uyandırma");
          queueCommandTtl(c, 240000);
          sendMain(chatId, "PC önce uyandırılıyor; açılınca komut iletilecek (4 dk içinde alınmazsa düşer).");
        } else {
          queueCommand(c);
          sendMain(chatId, "Komut sıraya alındı, PC ajanı 5-10 sn içinde alır.");
        }
      } else if (cmd == "/onay") {
        sendMain(chatId, "Onay süresi doldu, komut gönderilmedi.");
      } else {
        sendMain(chatId, "Vazgeçildi.");
      }
      continue;
    }

    if (awaitingTimerType) {
      awaitingTimerType = false;
      if (text == "PC Açılsın") pendingTimerType = "ac";
      else if (text == "PC Kapansın") pendingTimerType = "kapat";
      else if (text == "PC Uykuya Geçsin") pendingTimerType = "uyku";
      else {
        sendMain(chatId, "Vazgeçildi.");
        continue;
      }
      askMinutes(chatId);
      continue;
    }

    if (awaitingMinutes) {
      awaitingMinutes = false;
      String low = text;
      low.toLowerCase();
      if (low == "vazgeç" || low == "vazgec") {
        sendMain(chatId, "Vazgeçildi.");
        continue;
      }
      long mins = parseMinutes(text);
      if (mins > 0) {
        setTimerAndReply(chatId, mins);
        continue;
      }
      // Sayı değilse normal komut gibi işlenir
    }

    if (cmd == "/ac") {
      if (lastAcTime != 0 && millis() - lastAcTime < AC_COOLDOWN) {
        unsigned long left = (AC_COOLDOWN - (millis() - lastAcTime)) / 1000;
        bot.sendMessage(chatId, "Az önce gönderildi. " + String(left) + " sn bekle.", "");
      } else {
        beginWake(chatId, "Komut");
      }
    } else if (cmd == "/durum") {
      bot.sendMessage(chatId, pcIsOnline() ? "PC açık." : "PC kapalı ya da uykuda (ping cevap vermiyor).", "");
    } else if (cmd.startsWith("/zamanlayici")) {
      bot.sendMessage(chatId, timerText(), "");
    } else if (cmd.startsWith("/zamanlakapat") || cmd.startsWith("/zamanlauyku")) {
      pendingTimerType = cmd.startsWith("/zamanlakapat") ? "kapat" : "uyku";
      String arg = cmd.substring(cmd.startsWith("/zamanlakapat") ? 13 : 12);
      arg.trim();
      if (arg.length() == 0) {
        askMinutes(chatId);
      } else {
        setTimerAndReply(chatId, parseMinutes(arg));
      }
    } else if (cmd.startsWith("/zamanla")) {
      String arg = cmd.substring(8);
      arg.trim();
      if (arg.length() == 0) {
        pendingTimerType = "";
        askTimerType(chatId);   // önce ne yapılacağı sorulur: aç / kapat / uyku
      } else {
        pendingTimerType = "ac";
        setTimerAndReply(chatId, parseMinutes(arg));
      }
    } else if (cmd == "/iptal") {
      if (wakeAtEpoch == 0 && stopAtEpoch == 0) {
        bot.sendMessage(chatId, "Zamanlayıcı yok, iptal edilecek bir şey yok.", "");
      } else {
        String hangisi = "";
        if (wakeAtEpoch != 0) hangisi += "açma";
        if (stopAtEpoch != 0) hangisi += String(hangisi.length() > 0 ? " ve " : "") + (stopKind == "uyku" ? "uyku" : "kapatma");
        cancelWake();
        cancelStop();
        bot.sendMessage(chatId, "Zamanlayıcı iptal edildi (" + hangisi + ").", "");
      }
    } else if (cmd == "/guc") {
      bot.sendMessageWithReplyKeyboard(chatId, "Güç menüsü:", "", KEYBOARD_POWER, true);
    } else if (cmd == "/geri") {
      sendMain(chatId, "Ana menü.");
    } else if (cmd == "/kapat") {
      askConfirm(chatId, "kapat");
    } else if (cmd == "/uyku") {
      askConfirm(chatId, "uyku");
    } else if (cmd == "/yenidenbaslat") {
      askConfirm(chatId, "yeniden");
    } else if (cmd == "/kilitle") {
      if (!agentAlive()) {
        if (pcIsOnline()) {
          sendMain(chatId, "PC açık ama PC ajanı yanıt vermiyor. Komut iletilemez.");
        } else {
          sendMain(chatId, "PC kapalı ya da uykuda görünüyor, kilitlemeye gerek yok (uyandığında Windows kilit ekranına döner).");
        }
      } else {
        queueCommand("kilit");
        sendMain(chatId, "Kilitleme komutu sıraya alındı.");
      }
    } else if (cmd == "/rustdesk") {
      if (!agentAlive()) {
        if (pcIsOnline()) {
          sendMain(chatId, "PC açık ama PC ajanı yanıt vermiyor. Komut iletilemez.");
        } else {
          sendMain(chatId, "PC kapalı ya da uykuda görünüyor. Önce PC'yi aç.");
        }
      } else {
        queueCommand("rustdesk");
        sendMain(chatId, "RustDesk servisini başlatma komutu sıraya alındı.");
      }
    } else if (cmd == "/kapatiptal") {
      if (!agentAlive()) {
        if (pcIsOnline()) {
          sendMain(chatId, "PC açık ama PC ajanı yanıt vermiyor. İptal komutu iletilemez.");
        } else {
          sendMain(chatId, "PC kapalı ya da uykuda görünüyor, iptal edilecek bir kapanış yok.");
        }
      } else {
        queueCommand("iptal");
        sendMain(chatId, "İptal komutu sıraya alındı.");
      }
    } else if (cmd == "/gecmis") {
      bot.sendMessage(chatId, eventLog.length() == 0 ? "Kayıt yok." : "Son olaylar:\n" + eventLog, "");
      // Ayrı mesaj: kütüphanenin tek mesaj sınırı 1500 bayt
      if (wifiLog.length() > 0) bot.sendMessage(chatId, "Son WiFi kopmaları:\n" + wifiLog, "");
    } else if (cmd == "/bilgi") {
      String msg = "ESP IP: <tg-spoiler>" + WiFi.localIP().toString() + "</tg-spoiler>";
      msg += "\nSinyal: " + String(WiFi.RSSI()) + " dBm";
      msg += "\nWiFi kopması (açılıştan beri): " + String(wifiDropCount);
      msg += "\nÇalışma süresi: " + uptimeText();
      msg += "\nBoş bellek (DRAM): " + String(heap_caps_get_free_size(MALLOC_CAP_8BIT) / 1024) + " KB";
      msg += "\nEn düşük boş bellek: " + String(heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT) / 1024) + " KB";
      msg += "\nEn büyük blok: " + String(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024) + " KB";
      msg += "\nSon açılış sebebi: " + resetReasonText();
      msg += "\nYazılım: " + String(__DATE__) + " " + String(__TIME__);
      msg += "\nTLS doğrulama: " + String(tlsVerified ? "açık" : "KAPALI");
      String agent = lastAgentPoll == 0 ? String("hiç görülmedi")
                   : agentAlive() ? String("aktif")
                   : String((millis() - lastAgentPoll) / 1000) + " sn önce görüldü";
      msg += "\nPC ajanı: " + agent;
      msg += "\n" + timerText();
      bot.sendMessage(chatId, msg, "HTML");
    } else {
      sendHelp(chatId);
    }
  }
}

// ---------- TELEGRAM SAĞLIĞI VE DIŞ İZLEME ----------
void telegramHealth() {
  if (millis() - lastHealth < TELEGRAM_HEALTH_INTERVAL) return;
  lastHealth = millis();

  if (bot.getMe()) {
    lastTelegramOk = millis();
    telegramFailSince = 0;
    if (certFallbackNotice) {
      certFallbackNotice = false;
      logEvent("Telegram sertifika doğrulaması kapatıldı (geçici)");
      bot.sendMessage(ALLOWED_CHAT_ID,
        "Dikkat: Telegram sertifika doğrulaması başarısız olduğu için doğrulamasız moda geçildi. "
        "Bağlantı çalışıyor ama kütüphane/sertifika güncellemesi gerekiyor. ESP yeniden başlayınca doğrulama tekrar denenir.", "");
    }
    return;
  }

  if (telegramFailSince == 0) telegramFailSince = millis();
  if (tlsVerified && !certFallback && millis() - telegramFailSince > TELEGRAM_FAIL_FALLBACK) {
    // İnternet var mı? Sunucuya TCP bağlantısı kurulabiliyorsa sorun büyük ihtimalle sertifikadır
    WiFiClient probe;
    esp_task_wdt_reset();
    if (probe.connect("api.telegram.org", 443, 3000)) {
      probe.stop();
      certFallback = true;
      certFallbackNotice = true;
      applyInsecureTls();
    }
  }
}

// Telegram çalışıyorsa dış izleme servisine "yaşıyorum" sinyali gönder.
// Telegram bozuksa sinyal gitmez, servis seni uyarır.
void heartbeat() {
  if (strlen(HEALTHCHECK_URL) == 0) return;
  if (millis() - lastHeartbeat < HEARTBEAT_INTERVAL) return;
  lastHeartbeat = millis();
  if (millis() - lastTelegramOk > 600000) return;

  WiFiClientSecure client;
  client.setHandshakeTimeout(TLS_TIMEOUT_SEC);
  client.setInsecure();   // URL'de sadece "yaşıyorum" sinyali var, başka veri gitmez
  HTTPClient http;
  http.setTimeout(8000);
  if (http.begin(client, HEALTHCHECK_URL)) {
    http.GET();
    http.end();
  }
}

// ---------- YEREL AĞ API'si (uyku-zamanla.ps1 ve PC ajanı için, HMAC imzalı) ----------
String hmacHex(const String& key, const String& data) {
  uint8_t out[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)key.c_str(), key.length());
  mbedtls_md_hmac_update(&ctx, (const unsigned char*)data.c_str(), data.length());
  mbedtls_md_hmac_finish(&ctx, out);
  mbedtls_md_free(&ctx);

  char hex[65];
  for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", out[i]);
  hex[64] = 0;
  return String(hex);
}

bool safeEqual(const String& a, const String& b) {
  if (a.length() != b.length()) return false;
  uint8_t diff = 0;
  for (unsigned int i = 0; i < a.length(); i++) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}

bool sigSeen(const String& sig) {
  for (int i = 0; i < 16; i++) {
    if (recentSigs[i] == sig) return true;
  }
  return false;
}

// İstek başlıkları: X-Zaman (unix saniye), X-Imza = HMAC-SHA256(API_KEY, "yol|zaman|dk")
// Anahtar ağda hiç dolaşmaz; imza 60 sn geçerlidir ve tekrar kullanılamaz.
bool authOk() {
  IPAddress ip = server.client().remoteIP();
  bool local = (ip[0] == 192 && ip[1] == 168 && ip[2] == 1);
  String stampStr = server.header("X-Zaman");
  String sig = server.header("X-Imza");
  bool ok = false;

  if (local && timeValid() && stampStr.length() > 0 && sig.length() == 64) {
    unsigned long stamp = strtoul(stampStr.c_str(), nullptr, 10);
    long diff = (long)time(nullptr) - (long)stamp;
    if (diff >= -60 && diff <= 60) {
      String data = server.uri() + "|" + stampStr + "|" + server.arg("dk");
      String expected = hmacHex(API_KEY, data);
      sig.toLowerCase();
      if (safeEqual(expected, sig) && !sigSeen(sig)) {
        recentSigs[recentSigIdx] = sig;
        recentSigIdx = (recentSigIdx + 1) % 16;
        ok = true;
      }
    }
  }

  if (!ok) {
    delay(500);  // deneme-yanılmayı yavaşlat
    server.send(401, "text/plain", "yetkisiz");
  }
  return ok;
}

void setupServer() {
  const char* headerKeys[] = {"X-Zaman", "X-Imza"};
  server.collectHeaders(headerKeys, 2);

  server.on("/", []() {
    server.send(200, "text/plain", "ESP calisiyor");
  });

  server.on("/durum", []() {
    if (!authOk()) return;
    server.send(200, "text/plain", pcIsOnline() ? "acik" : "kapali");
  });

  server.on("/ac", []() {
    if (!authOk()) return;
    beginWake(ALLOWED_CHAT_ID, "API");
    server.send(200, "text/plain", "tamam");
  });

  server.on("/zamanla", []() {
    if (!authOk()) return;
    long mins = server.arg("dk").toInt();
    if (mins < 1 || mins > MAX_TIMER_MIN) {
      server.send(400, "text/plain", "dk 1-10080 olmali");
    } else if (!scheduleWake(mins)) {
      server.send(503, "text/plain", "saat alinamadi");
    } else {
      server.send(200, "text/plain", "zamanlayici kuruldu: " + String(mins) + " dk");
      bot.sendMessage(ALLOWED_CHAT_ID, "Zamanlayıcı kuruldu (API). " + timerText(), "");
    }
  });

  server.on("/iptal", []() {
    if (!authOk()) return;
    if (wakeAtEpoch == 0) {
      server.send(200, "text/plain", "zamanlayici yok");
    } else {
      cancelWake();
      server.send(200, "text/plain", "zamanlayici iptal edildi");
      bot.sendMessage(ALLOWED_CHAT_ID, "Zamanlayıcı iptal edildi (API).", "");
    }
  });

  // Bellek koruma testi: belleği bilerek doldurur, ESP kendini yeniden başlatıp sana haber vermeli
  server.on("/test-bellek", []() {
    if (!authOk()) return;
    memTestPending = true;
    server.send(200, "text/plain", "bellek testi basladi");
  });

  // Zamanlayıcının gerçekten kayıtlı olduğunu doğrulamak için (uyku-zamanla.ps1 kullanır)
  server.on("/zamanlayici", []() {
    if (!authOk()) return;
    if (wakeAtEpoch == 0) {
      server.send(200, "text/plain", "yok");
    } else {
      long secs = (long)wakeAtEpoch - (long)time(nullptr);
      if (secs < 0) secs = 0;
      server.send(200, "text/plain", "kalan_dk=" + String(secs / 60));
    }
  });

  // PC'deki ajan burayı yoklar; bekleyen güç komutu varsa teslim edilir
  server.on("/komut", []() {
    if (!authOk()) return;
    lastAgentPoll = millis();
    if (pendingCmd.length() == 0 || millis() - cmdQueued > cmdTtl) {
      server.send(200, "text/plain", "yok");
      return;
    }
    String c = pendingCmd;
    pendingCmd = "";
    server.send(200, "text/plain", c);
    onCommandDelivered(c);
  });

  server.begin();
}

// ---------- ANA AKIŞ ----------
void setup() {
  Serial.begin(115200);

  prefs.begin("pc", false);   // WiFi'den önce: bağlanamazsa nedeni kaydedilir
  securedClient.setTimeout(NET_TIMEOUT_SEC);
  securedClient.setHandshakeTimeout(TLS_TIMEOUT_SEC);

  connectWiFi();
  pcWasOnline = pcIsOnline();   // açılışta PC durumunu bil, yanlış bildirim gelmesin

  // Sertifika doğrulaması için saat gerekir
  configTime(TIME_ZONE_SEC, 0, "pool.ntp.org");
  ntpStart = millis();
  time_t now = time(nullptr);
  unsigned long start = millis();
  while (now < 24 * 3600 && millis() - start < 20000) {
    delay(200);
    now = time(nullptr);
  }
  if (now < 24 * 3600) {
    applyInsecureTls();   // saat gelince loop() içinde doğrulama açılır
  } else {
    applyStrictTls();
  }

  wakeAtEpoch = prefs.getUInt("wakeAt", 0);
  stopAtEpoch = prefs.getUInt("stopAt", 0);
  stopKind = prefs.getString("stopKind", "");
  eventLog = prefs.getString("log", "");
  wifiLog = prefs.getString("wlog", "");
  String restartNote = prefs.getString("rstnote", "");
  if (restartNote.length() > 0) prefs.remove("rstnote");
  // Bellek azaldığı için mi yeniden başladık?
  String lowMemNote = "";
  uint32_t lowMem = prefs.getUInt("lowmem", 0);
  if (lowMem != 0) {
    lowMemNote = "Bellek azaldığı için yeniden başlatıldı (boş bellek " + String(lowMem / 1024) + " KB'a düşmüştü).";
    prefs.putUInt("lowmem", 0);
  }

  // Elektrik kesintisi penceresi: son kaydedilen "yaşıyorum" anı ile şimdi arası
  lastAliveEpoch = prefs.getUInt("alive", 0);
  esp_reset_reason_t rr = esp_reset_reason();
  if ((rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT) && lastAliveEpoch != 0) {
    if (timeValid()) {
      long gap = (long)time(nullptr) - (long)lastAliveEpoch;
      if (gap > 180) {
        outageText = "Elektrik kesintisi (ya da fişten çekme): " + clockText(lastAliveEpoch) + " - " +
                     clockText((uint32_t)time(nullptr)) + " arası, yaklaşık " + durationText(gap) +
                     ". Başlangıç saati ±5 dk hassasiyetle kayıtlıdır.";
      }
    } else {
      outageText = "Güç gitti ama saat alınamadığı için kesinti süresi hesaplanamadı.";
    }
  }
  if (timeValid()) prefs.putUInt("alive", (uint32_t)time(nullptr));
  lastAliveSave = millis();

  logEvent("ESP başladı (" + resetReasonText() + ")");
  if (outageText.length() > 0) logEvent(outageText);
  if (lowMemNote.length() > 0) logEvent(lowMemNote);
  if (restartNote.length() > 0) logEvent(restartNote);
  if (bootWifiMs > WIFI_BOOT_RETRY) {
    logWifi("Açılışta " + String(bootWifiMs / 1000) + " sn'de bağlandı (" + wifiReasonText(wifiFailReason) + ")");
  }

  ArduinoOTA.setHostname("pc-uyandirici");
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.begin();

  setupServer();
  drainOldMessages();

  lastTelegramOk = millis();
  lastHeartbeat = millis() - HEARTBEAT_INTERVAL + 30000;   // ilk sinyal ~30 sn sonra

  esp_task_wdt_init(WATCHDOG_SEC, true);
  esp_task_wdt_add(NULL);

  String bootMsg = "ESP yeniden başladı (" + resetReasonText() + ").";
  if (lowMemNote.length() > 0) bootMsg += "\n" + lowMemNote;
  if (restartNote.length() > 0) bootMsg += "\n" + restartNote;
  if (outageText.length() > 0) bootMsg += "\n" + outageText;
  bootMsg += "\n" + timerText();
  sendMain(ALLOWED_CHAT_ID, bootMsg);
}

void loop() {
  esp_task_wdt_reset();
  ArduinoOTA.handle();
  server.handleClient();

  // TEST: /test-bellek isteği gelirse belleği bilerek doldurur; aşağıdaki koruma devreye girmeli
  if (memTestPending) {
    memTestPending = false;
    while (heap_caps_get_free_size(MALLOC_CAP_8BIT) > MIN_FREE_HEAP - 5000) {
      void* p = malloc(1024);
      if (p == NULL) break;
    }
  }

  // Bellek tehlikeli şekilde azaldıysa nedenini kaydet ve yeniden başla (açılışta sana haber verilir)
  // Not: ESP.getFreeHeap() IRAM'i de sayar ve gerçek (DRAM) tükenmesini gizler. Bu yüzden 8-bit erişilebilir
  // belleğe ve en büyük boş bloğa (parçalanma) bakılır.
  size_t freeDram = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  size_t largestDram = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  if (freeDram < MIN_FREE_HEAP || largestDram < MIN_LARGEST_BLOCK) {
    prefs.putUInt("lowmem", (uint32_t)freeDram);
    ESP.restart();
  }

  if (WiFi.status() != WL_CONNECTED) {
    if (wifiLostSince == 0) {
      wifiLostSince = millis();
      lastWifiRetry = millis();   // önce çekirdeğin kendi yeniden bağlanmasına fırsat ver
    }
    if (millis() - wifiLostSince > WIFI_LOST_RESTART) {
      restartWithNote("WiFi 5 dk geri gelmedi (" + wifiReasonText(wifiDropReason) + ").");
    }
    if (millis() - lastWifiRetry > WIFI_RETRY_INTERVAL) {
      lastWifiRetry = millis();
      WiFi.reconnect();
    }
    delay(1000);
    return;
  }
  wifiLostSince = 0;
  trackWifi();

  // Saat sonradan geldiyse sertifika doğrulamasını aç
  if (!tlsVerified && !certFallback && timeValid()) applyStrictTls();

  if (millis() - lastCheck > CHECK_INTERVAL) {
    int count = bot.getUpdates(bot.last_message_received + 1);
    // Tur başına en fazla 5 paket: mesaj yağmurunda diğer işler (API, zamanlayıcı) aç kalmasın
    for (int i = 0; count && i < 5; i++) {
      handleMessages(count);
      count = i == 4 ? 0 : bot.getUpdates(bot.last_message_received + 1);
    }
    lastCheck = millis();
  }

  checkWake();
  checkWakeTimer();
  checkStopTimer();
  checkCommandExpiry();

  // Her 5 dk'da bir "son yaşıyorum anı"nı kaydet (kesinti süresini hesaplamak için)
  if (timeValid() && millis() - lastAliveSave > 300000) {
    lastAliveSave = millis();
    prefs.putUInt("alive", (uint32_t)time(nullptr));
  }
  monitorPc();
  telegramHealth();
  esp_task_wdt_reset();   // heartbeat kendi bağlantısını kullanır, süresi ayrı sayılsın
  heartbeat();
}
