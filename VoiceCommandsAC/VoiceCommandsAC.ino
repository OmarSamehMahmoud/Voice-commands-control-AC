#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <driver/i2s_std.h>
#include <esp_heap_caps.h>
#include <ctype.h>
#include <math.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define OPENAI_API_KEY "YOUR_OPENAI_API_KEY"
#endif

// ESP32-S3-EYE Main Board V2.2: onboard MSM261S4030H0R digital microphone.
// Official schematic routing: SCK=GPIO41, WS=GPIO42, SDOUT=GPIO2.
// L/R is strapped low on this board, so capture the LEFT I2S slot.
static constexpr gpio_num_t MIC_BCLK = GPIO_NUM_41;
static constexpr gpio_num_t MIC_WS = GPIO_NUM_42;
static constexpr gpio_num_t MIC_DIN = GPIO_NUM_2;
static constexpr uint32_t SAMPLE_RATE = 16000;
static constexpr uint32_t RECORD_SECONDS = 4;
static constexpr size_t SAMPLE_COUNT = SAMPLE_RATE * RECORD_SECONDS;
static constexpr size_t PCM_BYTES = SAMPLE_COUNT * sizeof(int16_t);
static constexpr i2s_port_t MIC_I2S_PORT = I2S_NUM_0;

static i2s_chan_handle_t rx_handle = nullptr;
static int16_t *pcmBuffer = nullptr;

enum CommandType : uint8_t { CMD_NONE, CMD_AC_ON, CMD_AC_OFF, CMD_PLASMA_ON, CMD_PLASMA_OFF, CMD_SET_TEMP };
struct ParsedCommand { CommandType type = CMD_NONE; uint8_t temperature = 0; bool valid = false; };

static void printHelp() {
  Serial.println("\nESP32-S3-EYE Arabic Voice Controller");
  Serial.println("Type d + Enter for microphone diagnostics (no internet).");
  Serial.println("Type r + Enter to record and send one command for Arabic STT; h for help.");
}

static bool initMicrophone() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(MIC_I2S_PORT, I2S_ROLE_MASTER);
  chan_cfg.auto_clear = true;
  esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &rx_handle);
  if (err != ESP_OK) { Serial.printf("I2S channel error: %d\n", err); return false; }

  i2s_std_config_t cfg = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED, .bclk = MIC_BCLK, .ws = MIC_WS,
      .dout = I2S_GPIO_UNUSED, .din = MIC_DIN,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false }
    }
  };
  cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
  err = i2s_channel_init_std_mode(rx_handle, &cfg);
  if (err != ESP_OK) { Serial.printf("I2S init error: %d\n", err); return false; }
  err = i2s_channel_enable(rx_handle);
  if (err != ESP_OK) { Serial.printf("I2S enable error: %d\n", err); return false; }
  Serial.println("[I2S] Microphone ready.");
  return true;
}

static bool captureAudio() {
  if (!rx_handle || !pcmBuffer) return false;
  Serial.printf("[AUDIO] Speak now (%u seconds)...\n", RECORD_SECONDS);
  size_t captured = 0;
  int32_t raw[512];
  while (captured < SAMPLE_COUNT) {
    size_t bytesRead = 0;
    esp_err_t err = i2s_channel_read(rx_handle, raw, sizeof(raw), &bytesRead, pdMS_TO_TICKS(1000));
    if (err != ESP_OK || bytesRead == 0) { Serial.printf("I2S read error: %d\n", err); return false; }
    size_t n = bytesRead / sizeof(int32_t);
    for (size_t i = 0; i < n && captured < SAMPLE_COUNT; ++i) {
      int32_t v = raw[i] >> 16; // 24-bit mic sample aligned in a 32-bit I2S slot
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      pcmBuffer[captured++] = (int16_t)v;
    }
  }
  uint64_t sumSquares = 0;
  int16_t minSample = 32767, maxSample = -32768;
  uint32_t clippedSamples = 0;
  for (size_t i = 0; i < SAMPLE_COUNT; ++i) {
    const int32_t v = pcmBuffer[i];
    sumSquares += (uint64_t)(v * v);
    if (pcmBuffer[i] < minSample) minSample = pcmBuffer[i];
    if (pcmBuffer[i] > maxSample) maxSample = pcmBuffer[i];
    if (pcmBuffer[i] >= 32760 || pcmBuffer[i] <= -32760) ++clippedSamples;
  }
  const double rms = sqrt((double)sumSquares / SAMPLE_COUNT);
  const int32_t peak = max(abs((int32_t)minSample), abs((int32_t)maxSample));
  Serial.printf("[AUDIO] samples=%u min=%d max=%d peak=%ld RMS=%.1f clipped=%lu\\n",
                (unsigned)captured, minSample, maxSample, (long)peak, rms,
                (unsigned long)clippedSamples);
  if (peak < 100) Serial.println("[AUDIO] WARNING: near-silence. Check mic power, I2S routing and LEFT slot.");
  else if (rms < 250) Serial.println("[AUDIO] NOTE: low level. Speak closer/louder; inspect gain and sample alignment.");
  if (clippedSamples > SAMPLE_COUNT / 100) Serial.println("[AUDIO] WARNING: clipping detected; reduce input level if possible.");
  return true;
}

static void le16(uint8_t *p, uint16_t v) { p[0] = v & 255; p[1] = v >> 8; }
static void le32(uint8_t *p, uint32_t v) {
  p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = v >> 24;
}
static void makeWavHeader(uint8_t h[44]) {
  memset(h, 0, 44); memcpy(h, "RIFF", 4); le32(h + 4, 36 + PCM_BYTES);
  memcpy(h + 8, "WAVEfmt ", 8); le32(h + 16, 16); le16(h + 20, 1); le16(h + 22, 1);
  le32(h + 24, SAMPLE_RATE); le32(h + 28, SAMPLE_RATE * 2); le16(h + 32, 2); le16(h + 34, 16);
  memcpy(h + 36, "data", 4); le32(h + 40, PCM_BYTES);
}

static bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("[WiFi] Connecting");
  uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < 20000) { delay(300); Serial.print("."); }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) { Serial.println("[WiFi] Failed."); return false; }
  Serial.print("[WiFi] IP: "); Serial.println(WiFi.localIP());
  return true;
}

static String transcribeAudio() {
  String key = OPENAI_API_KEY;
  if (key.length() < 20 || key.startsWith("YOUR_")) { Serial.println("[STT] Configure OPENAI_API_KEY in secrets.h"); return ""; }
  if (!connectWiFi()) return "";

  const char *boundary = "----S3EyeVoiceBoundary7MA4YWxk";
  String head;
  head.reserve(512);
  head += "--"; head += boundary; head += "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\ngpt-transcribe\r\n";
  head += "--"; head += boundary; head += "\r\nContent-Disposition: form-data; name=\"prompt\"\r\n\r\n";
  head += "Egyptian Arabic appliance commands. Devices: التكييف، البلازما. Actions: افتح، شغل، اقفل، اطفي. Temperature 20 to 28 degrees. Transcribe faithfully.\r\n";
  head += "--"; head += boundary; head += "\r\nContent-Disposition: form-data; name=\"response_format\"\r\n\r\njson\r\n";
  head += "--"; head += boundary; head += "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"command.wav\"\r\nContent-Type: audio/wav\r\n\r\n";
  String tail = "\r\n--" + String(boundary) + "--\r\n";
  size_t total = head.length() + 44 + PCM_BYTES + tail.length();
  uint8_t *body = (uint8_t *)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!body) body = (uint8_t *)malloc(total);
  if (!body) { Serial.println("[STT] Multipart allocation failed."); return ""; }

  size_t p = 0;
  memcpy(body + p, head.c_str(), head.length()); p += head.length();
  makeWavHeader(body + p); p += 44;
  memcpy(body + p, pcmBuffer, PCM_BYTES); p += PCM_BYTES;
  memcpy(body + p, tail.c_str(), tail.length());

  WiFiClientSecure client;
  client.setInsecure(); // Prototype only; install CA validation for production.
  HTTPClient http;
  http.setTimeout(30000);
  if (!http.begin(client, "https://api.openai.com/v1/audio/transcriptions")) {
    free(body); Serial.println("[STT] HTTPS begin failed."); return "";
  }
  http.addHeader("Authorization", "Bearer " + key);
  http.addHeader("Content-Type", String("multipart/form-data; boundary=") + boundary);
  Serial.printf("[STT] Uploading %.1f KB...\n", total / 1024.0);
  int status = http.POST(body, total);
  String response = http.getString();
  http.end(); free(body);
  if (status < 200 || status >= 300) {
    Serial.printf("[STT] HTTP %d: %s\n", status, response.c_str()); return "";
  }
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, response);
  if (e) { Serial.printf("[STT] JSON error: %s\n", e.c_str()); return ""; }
  String text = doc["text"] | "";
  text.trim();
  Serial.print("[STT] Transcript: "); Serial.println(text);
  return text;
}

static String normalizeArabic(String s) {
  s.replace("أ", "ا"); s.replace("إ", "ا"); s.replace("آ", "ا"); s.replace("ى", "ي");
  const char *ar[] = {"٠","١","٢","٣","٤","٥","٦","٧","٨","٩"};
  for (int i = 0; i < 10; ++i) { String a = ar[i]; s.replace(a, String(i)); }
  s.replace("،", " "); s.replace("؟", " "); s.replace(",", " "); s.replace(".", " ");
  while (s.indexOf("  ") >= 0) s.replace("  ", " ");
  s.trim(); return s;
}
static bool hasAny(const String &s, const char *const *words, size_t n) {
  for (size_t i = 0; i < n; ++i) if (s.indexOf(words[i]) >= 0) return true;
  return false;
}
static int findTemperature(const String &s) {
  for (int i = 0; i < (int)s.length(); ++i) if (isDigit((unsigned char)s[i])) {
    int v = 0;
    while (i < (int)s.length() && isDigit((unsigned char)s[i])) v = v * 10 + s[i++] - '0';
    if (v >= 20 && v <= 28) return v;
  }
  const char *spoken[] = {"عشرين","واحد وعشرين","اتنين وعشرين","اثنين وعشرين","تلاته وعشرين","ثلاثه وعشرين","اربعه وعشرين","خمسه وعشرين","سته وعشرين"};
  for (int i = 8; i >= 1; --i) if (s.indexOf(spoken[i]) >= 0) return 20 + i;
  if (s.indexOf(spoken[0]) >= 0) return 20;
  return -1;
}

static ParsedCommand parseCommand(const String &raw) {
  ParsedCommand out;
  String s = normalizeArabic(raw);
  const char *on[] = {"افتح","شغل","شغللي","ولع"};
  const char *off[] = {"اقفل","اطفي","طفي","وقف","اغلق"};
  const char *tempWords[] = {"حراره","حرارة","درجة","درجه","ظبط","خلي"};
  bool turnOn = hasAny(s, on, 4), turnOff = hasAny(s, off, 5);
  bool ac = s.indexOf("تكييف") >= 0 || s.indexOf("مكيف") >= 0;
  bool plasma = s.indexOf("بلازما") >= 0;
  bool tempIntent = hasAny(s, tempWords, 6);
  if ((ac && plasma) || (turnOn && turnOff)) return out;

  int t = findTemperature(s);
  if (t >= 0 && (tempIntent || ac)) { out.type = CMD_SET_TEMP; out.temperature = t; out.valid = true; return out; }
  if (ac && turnOn) { out.type = CMD_AC_ON; out.valid = true; return out; }
  if (ac && turnOff) { out.type = CMD_AC_OFF; out.valid = true; return out; }
  if (plasma && turnOn) { out.type = CMD_PLASMA_ON; out.valid = true; return out; }
  if (plasma && turnOff) { out.type = CMD_PLASMA_OFF; out.valid = true; return out; }
  return out;
}
static const char *commandName(CommandType c) {
  switch (c) {
    case CMD_AC_ON: return "AC_ON"; case CMD_AC_OFF: return "AC_OFF";
    case CMD_PLASMA_ON: return "PLASMA_ON"; case CMD_PLASMA_OFF: return "PLASMA_OFF";
    case CMD_SET_TEMP: return "SET_TEMP"; default: return "CMD_NONE";
  }
}
static void executeLocalCommand(const ParsedCommand &cmd) {
  if (!cmd.valid) { Serial.println("[PARSER] Unknown/ambiguous command; rejected."); return; }
  Serial.printf("[PARSER] Accepted: %s", commandName(cmd.type));
  if (cmd.type == CMD_SET_TEMP) Serial.printf(" %u C", cmd.temperature);
  Serial.println();
  // UART intentionally not sent until the real AC frame format and safe interface are confirmed.
  Serial.println("[UART] Placeholder only: no bytes transmitted.");
}
static void recordAndProcess(bool useCloudStt) {
  if (!captureAudio()) return;
  if (!useCloudStt) {
    Serial.println("[DIAG] Microphone capture completed. No Wi-Fi or API request was made.");
    return;
  }
  String transcript = transcribeAudio();
  if (transcript.isEmpty()) { Serial.println("[MAIN] No transcript."); return; }
  executeLocalCommand(parseCommand(transcript));
}

void setup() {
  Serial.begin(115200); delay(1200);
  Serial.println("\nStarting ESP32-S3-EYE Arabic voice controller");
  if (psramFound()) Serial.printf("[MEM] PSRAM: %u bytes\n", ESP.getPsramSize());
  else Serial.println("[MEM] WARNING: PSRAM not detected; check board settings.");
  pcmBuffer = (int16_t *)heap_caps_malloc(PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!pcmBuffer) pcmBuffer = (int16_t *)malloc(PCM_BYTES);
  if (!pcmBuffer) { Serial.println("[FATAL] Audio buffer allocation failed."); while (true) delay(1000); }
  if (!initMicrophone()) { Serial.println("[FATAL] Microphone init failed."); while (true) delay(1000); }
  printHelp();
}
void loop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == 'd' || c == 'D') recordAndProcess(false);
    if (c == 'r' || c == 'R') recordAndProcess(true);
    if (c == 'h' || c == 'H') printHelp();
  }
  delay(10);
}
