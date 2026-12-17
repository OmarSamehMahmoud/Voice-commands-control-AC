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
#define GEMINI_API_KEY "YOUR_GEMINI_API_KEY"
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

// UART transmit-only connection to the appliance controller.
// GPIO45 is the selected TX pin from the ESP32-S3-EYE V2.2 pin review.
// Verify the physical connector/pad and electrical levels before wiring.
static constexpr int AC_UART_TX_PIN = 45;
static constexpr uint32_t AC_UART_BAUD = 9600;
static constexpr uint32_t AC_UART_CONFIG = SERIAL_8E1;
static HardwareSerial AC_UART(1);


static i2s_chan_handle_t rx_handle = nullptr;
static int16_t *pcmBuffer = nullptr;

enum CommandType : uint8_t { CMD_NONE, CMD_AC_ON, CMD_AC_OFF, CMD_PLASMA_ON, CMD_PLASMA_OFF, CMD_SET_TEMP };
struct ParsedCommand { CommandType type = CMD_NONE; uint8_t temperature = 0; bool valid = false; };

static void printHelp() {
  Serial.println("\nESP32-S3-EYE Multilingual Voice Controller");
  Serial.println("Languages: Egyptian Arabic, English, and French (automatic detection).");
  Serial.println("Type d + Enter for microphone diagnostics (no internet).");
  Serial.println("Type r + Enter to record and send one voice command; h for help.");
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
  Serial.printf("[AUDIO] samples=%u min=%d max=%d peak=%ld RMS=%.1f clipped=%lu\n",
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

static bool geminiPost(const String &url, const String &apiKey,
                       const String &contentType, const uint8_t *payload,
                       size_t payloadLength, String &response) {
  WiFiClientSecure client;
  client.setInsecure(); // Prototype only; replace with CA validation for production.
  HTTPClient http;
  http.setTimeout(45000);
  if (!http.begin(client, url)) {
    Serial.println("[Gemini] HTTPS begin failed.");
    return false;
  }
  http.addHeader("x-goog-api-key", apiKey);
  http.addHeader("Api-Revision", "2026-05-20");
  if (contentType.length()) http.addHeader("Content-Type", contentType);
  int status = http.POST((uint8_t *)payload, payloadLength);
  response = http.getString();
  http.end();
  if (status < 200 || status >= 300) {
    Serial.printf("[Gemini] HTTP %d: %s\n", status, response.c_str());
    return false;
  }
  return true;
}
static String transcribeAudio() {
  String key = GEMINI_API_KEY;
  if (key.length() < 20 || key.startsWith("YOUR_")) {
    Serial.println("[Gemini] Configure GEMINI_API_KEY in secrets.h");
    return "";
  }
  if (!connectWiFi()) return "";

  // Build a standard 16 kHz / mono / signed 16-bit PCM WAV file.
  const size_t wavSize = 44 + PCM_BYTES;
  uint8_t *wav = (uint8_t *)heap_caps_malloc(wavSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!wav) wav = (uint8_t *)malloc(wavSize);
  if (!wav) {
    Serial.println("[Gemini] WAV allocation failed.");
    return "";
  }
  makeWavHeader(wav);
  memcpy(wav + 44, pcmBuffer, PCM_BYTES);

  // Step 1: start the resumable Files API upload and obtain its upload URL.
  const String uploadStartUrl = "https://generativelanguage.googleapis.com/upload/v1beta/files";
  const String metadata = "{\"file\":{\"display_name\":\"esp32_eye_voice_command.wav\"}}";
  const char *uploadUrlHeader[] = {"x-goog-upload-url"};
  WiFiClientSecure startClient;
  startClient.setInsecure(); // Prototype only; replace with CA validation for production.
  HTTPClient startHttp;
  startHttp.setTimeout(30000);
  startHttp.collectHeaders(uploadUrlHeader, 1);
  if (!startHttp.begin(startClient, uploadStartUrl)) {
    Serial.println("[Gemini] Could not start Files API upload.");
    free(wav);
    return "";
  }
  startHttp.addHeader("x-goog-api-key", key);
  startHttp.addHeader("X-Goog-Upload-Protocol", "resumable");
  startHttp.addHeader("X-Goog-Upload-Command", "start");
  startHttp.addHeader("X-Goog-Upload-Header-Content-Length", String(wavSize));
  startHttp.addHeader("X-Goog-Upload-Header-Content-Type", "audio/wav");
  startHttp.addHeader("Content-Type", "application/json");
  int startStatus = startHttp.POST((uint8_t *)metadata.c_str(), metadata.length());
  String startResponse = startHttp.getString();
  String uploadUrl = startHttp.header("x-goog-upload-url");
  startHttp.end();
  if (startStatus < 200 || startStatus >= 300) {
    Serial.printf("[Gemini] Upload initialization HTTP %d: %s\n", startStatus, startResponse.c_str());
    free(wav);
    return "";
  }
  if (uploadUrl.isEmpty()) {
    Serial.println("[Gemini] Files API did not return x-goog-upload-url.");
    free(wav);
    return "";
  }

  // Step 2: upload and finalize the WAV bytes.
  WiFiClientSecure uploadClient;
  uploadClient.setInsecure(); // Prototype only; replace with CA validation for production.
  HTTPClient uploadHttp;
  uploadHttp.setTimeout(45000);
  if (!uploadHttp.begin(uploadClient, uploadUrl)) {
    Serial.println("[Gemini] Could not open resumable upload URL.");
    free(wav);
    return "";
  }
  uploadHttp.addHeader("Content-Type", "audio/wav");
  uploadHttp.addHeader("X-Goog-Upload-Offset", "0");
  uploadHttp.addHeader("X-Goog-Upload-Command", "upload, finalize");
  String fileResponse;
  int uploadStatus = uploadHttp.POST(wav, wavSize);
  fileResponse = uploadHttp.getString();
  uploadHttp.end();
  free(wav);
  if (uploadStatus < 200 || uploadStatus >= 300) {
    Serial.printf("[Gemini] File upload HTTP %d: %s\n", uploadStatus, fileResponse.c_str());
    return "";
  }

  JsonDocument fileDoc;
  DeserializationError fileErr = deserializeJson(fileDoc, fileResponse);
  if (fileErr) {
    Serial.printf("[Gemini] File JSON error: %s\n", fileErr.c_str());
    return "";
  }
  String fileUri = fileDoc["file"]["uri"] | "";
  if (fileUri.isEmpty()) {
    Serial.println("[Gemini] Upload response did not contain file.uri.");
    return "";
  }

  // Step 3: Gemini Transcribe automatically detects Arabic, English, or French.
  JsonDocument requestDoc;
  requestDoc["model"] = "gemini-transcribe-1";
  JsonArray input = requestDoc["input"].to<JsonArray>();
  JsonObject audio = input.add<JsonObject>();
  audio["type"] = "audio";
  audio["uri"] = fileUri;
  audio["mime_type"] = "audio/wav";

  JsonObject transcriptionConfig =
      requestDoc["generation_config"]["transcription_config"].to<JsonObject>();
  // Omit language_codes to enable Gemini's automatic language detection
  // and support code-switching across Arabic, English, and French.
  JsonArray vocabulary = transcriptionConfig["custom_vocabulary"].to<JsonArray>();
  vocabulary.add("التكييف");
  vocabulary.add("المكيف");
  vocabulary.add("البلازما");
  vocabulary.add("air conditioner");
  vocabulary.add("air conditioning");
  vocabulary.add("plasma");
  vocabulary.add("climatiseur");
  vocabulary.add("climatisation");
  vocabulary.add("افتح التكييف");
  vocabulary.add("اقفل التكييف");
  vocabulary.add("افتح البلازما");
  vocabulary.add("اقفل البلازما");
  vocabulary.add("درجة الحرارة");
  JsonObject mode = transcriptionConfig["mode"].to<JsonObject>();
  mode["type"] = "verbatim";

  String requestBody;
  serializeJson(requestDoc, requestBody);
  String response;
  const String interactionsUrl = "https://generativelanguage.googleapis.com/v1beta/interactions";
  if (!geminiPost(interactionsUrl, key, "application/json",
                  (const uint8_t *)requestBody.c_str(), requestBody.length(), response)) {
    return "";
  }

  JsonDocument responseDoc;
  DeserializationError responseErr = deserializeJson(responseDoc, response);
  if (responseErr) {
    Serial.printf("[Gemini] Response JSON error: %s\n", responseErr.c_str());
    return "";
  }

  String transcript = responseDoc["output_text"] | "";
  if (transcript.isEmpty()) {
    JsonArray steps = responseDoc["steps"].as<JsonArray>();
    for (JsonVariant step : steps) {
      JsonArray content = step["content"].as<JsonArray>();
      for (JsonVariant part : content) {
        if (part["type"] == "text") {
          String segment = part["text"] | "";
          if (!segment.isEmpty()) {
            if (!transcript.isEmpty()) transcript += " ";
            transcript += segment;
          }
        }
      }
    }
  }
  transcript.trim();
  Serial.print("[Gemini] Detected-language transcript: ");
  Serial.println(transcript);
  return transcript;
}

static String normalizeArabic(String s) {
  s.toLowerCase(); // English/French command matching is case-insensitive.
  s.replace("أ", "ا"); s.replace("إ", "ا"); s.replace("آ", "ا"); s.replace("ى", "ي"); s.replace("ة", "ه");
  const char *ar[] = {"٠","١","٢","٣","٤","٥","٦","٧","٨","٩"};
  for (int i = 0; i < 10; ++i) { String a = ar[i]; s.replace(a, String(i)); }
  s.replace("،", " "); s.replace("؟", " "); s.replace(",", " "); s.replace(".", " ");
  s.replace("!", " "); s.replace("?", " "); s.replace(";", " ");
  while (s.indexOf("  ") >= 0) s.replace("  ", " ");
  s.trim(); return s;
}
static bool hasAny(const String &s, const char *const *words, size_t n) {
  for (size_t i = 0; i < n; ++i) if (s.indexOf(words[i]) >= 0) return true;
  return false;
}
static int findTemperature(const String &s) {
  // Numeric temperatures work in all three languages.
  for (int i = 0; i < (int)s.length(); ++i) if (isDigit((unsigned char)s[i])) {
    int v = 0;
    while (i < (int)s.length() && isDigit((unsigned char)s[i])) v = v * 10 + s[i++] - '0';
    if (v >= 20 && v <= 28) return v;
  }
  struct SpokenTemp { const char *phrase; int value; };
  // Longer phrases are checked before shorter prefixes (e.g. "twenty one" before "twenty").
  static const SpokenTemp phrases[] = {
    // Egyptian Arabic
    {"واحد وعشرين",21}, {"واحد وعشرون",21},
    {"اتنين وعشرين",22}, {"اثنين وعشرين",22},
    {"تلاته وعشرين",23}, {"ثلاثه وعشرين",23},
    {"اربعه وعشرين",24}, {"اربعة وعشرين",24},
    {"خمسه وعشرين",25}, {"خمسة وعشرين",25},
    {"سته وعشرين",26}, {"ستة وعشرين",26},
    {"سبعه وعشرين",27}, {"سبعة وعشرين",27},
    {"تمانيه وعشرين",28}, {"تمانية وعشرين",28}, {"ثمانيه وعشرين",28},
    {"عشرين",20},
    // English
    {"twenty eight",28}, {"twenty-eight",28},
    {"twenty seven",27}, {"twenty-seven",27},
    {"twenty six",26}, {"twenty-six",26},
    {"twenty five",25}, {"twenty-five",25},
    {"twenty four",24}, {"twenty-four",24},
    {"twenty three",23}, {"twenty-three",23},
    {"twenty two",22}, {"twenty-two",22},
    {"twenty one",21}, {"twenty-one",21},
    {"twenty",20},
    // French (accented and unaccented variants)
    {"vingt huit",28}, {"vingt-huit",28},
    {"vingt sept",27}, {"vingt-sept",27},
    {"vingt six",26}, {"vingt-six",26},
    {"vingt cinq",25}, {"vingt-cinq",25},
    {"vingt quatre",24}, {"vingt-quatre",24},
    {"vingt trois",23}, {"vingt-trois",23},
    {"vingt deux",22}, {"vingt-deux",22},
    {"vingt et un",21}, {"vingt-et-un",21},
    {"vingt",20}
  };
  for (const auto &item : phrases) if (s.indexOf(item.phrase) >= 0) return item.value;
  return -1;
}
static ParsedCommand parseCommand(const String &raw) {
  ParsedCommand out;
  String s = normalizeArabic(raw);

  // ON commands: Egyptian Arabic, English, and French.
  const char *on[] = {
    "افتح","شغل","شغللي","ولع",
    "turn on","switch on","power on","open","start",
    "allume","allumer","active","activer","demarre","démarre","mets en marche"
  };
  // OFF commands: Egyptian Arabic, English, and French.
  const char *off[] = {
    "اقفل","اطفي","طفي","وقف","اغلق",
    "turn off","switch off","power off","close","stop",
    "eteins","éteins","eteindre","desactive","désactive","arrete","arrête","arret"
  };
  const char *tempWords[] = {
    "حراره","حرارة","درجة","درجه","ظبط","خلي",
    "temperature","temp","set to","set temperature","make it",
    "température","temperature","regle","règle","mets a","mets à","fixe"
  };
  bool turnOn = hasAny(s, on, sizeof(on) / sizeof(on[0]));
  bool turnOff = hasAny(s, off, sizeof(off) / sizeof(off[0]));

  bool ac = s.indexOf("تكييف") >= 0 || s.indexOf("مكيف") >= 0 ||
            s.indexOf("air conditioner") >= 0 || s.indexOf("air conditioning") >= 0 ||
            s.startsWith("ac ") || s.indexOf(" ac") >= 0 || s.endsWith("ac") ||
            s.startsWith("clim ") || s.indexOf("climatiseur") >= 0 || s.indexOf("climatisation") >= 0 ||
            s.indexOf(" clim") >= 0 || s.endsWith("clim");
  bool plasma = s.indexOf("بلازما") >= 0 || s.indexOf("plasma") >= 0;
  bool tempIntent = hasAny(s, tempWords, sizeof(tempWords) / sizeof(tempWords[0]));

  // Never execute if the utterance names both appliances or contradictory actions.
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
static const uint8_t FRAME_POWER_ON[]  = {0xDD,0x0B,0xFB,0x60,0xC5,0x01,0x22,0x00,0x14,0x00,0x00,0x00,0x11,0x8D};
static const uint8_t FRAME_POWER_OFF[] = {0xDD,0x0B,0xFB,0x60,0xC5,0x00,0x22,0x00,0x14,0x00,0x00,0x00,0x01,0x9E};
static const uint8_t FRAME_PLASMA_ON[] = {0xDD,0x0B,0xFB,0x60,0xC5,0x01,0x22,0x07,0x14,0x00,0x00,0x01,0x71,0x25};
static const uint8_t FRAME_PLASMA_OFF[]= {0xDD,0x0B,0xFB,0x60,0xC5,0x01,0x22,0x07,0x14,0x00,0x00,0x00,0x61,0x36};
static const uint8_t FRAME_TEMP_20[]   = {0xDD,0x0B,0xFB,0x60,0xC5,0x01,0x22,0x0A,0x14,0x00,0x00,0x01,0xA1,0xF2};
static const uint8_t FRAME_TEMP_21[]   = {0xDD,0x0B,0xFB,0x60,0xC6,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0xA1,0xF2};
static const uint8_t FRAME_TEMP_22[]   = {0xDD,0x0B,0xFB,0x60,0xC7,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0xB1,0xE1};
static const uint8_t FRAME_TEMP_23[]   = {0xDD,0x0B,0xFB,0x60,0xC8,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x41,0x50};
static const uint8_t FRAME_TEMP_24[]   = {0xDD,0x0B,0xFB,0x60,0xC9,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x51,0x3F};
static const uint8_t FRAME_TEMP_25[]   = {0xDD,0x0B,0xFB,0x60,0xCA,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x61,0x2E};
static const uint8_t FRAME_TEMP_26[]   = {0xDD,0x0B,0xFB,0x60,0xCB,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x71,0x1D};
static const uint8_t FRAME_TEMP_27[]   = {0xDD,0x0B,0xFB,0x60,0xCC,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x01,0x8C};
static const uint8_t FRAME_TEMP_28[]   = {0xDD,0x0B,0xFB,0x60,0xCD,0x01,0x22,0x09,0x14,0x00,0x00,0x01,0x11,0x7B};

static bool initCommandUart() {
  AC_UART.begin(AC_UART_BAUD, AC_UART_CONFIG, -1, AC_UART_TX_PIN);
  delay(20);
  Serial.printf("[UART] TX initialized: GPIO%d, %lu baud, 8E1 (TX only).\n",
                AC_UART_TX_PIN, (unsigned long)AC_UART_BAUD);
  return true;
}

// Return the selected frame through output parameters. This avoids Arduino
// sketch auto-prototype issues with user-defined return types.
static const uint8_t *frameForCommand(const ParsedCommand &cmd, size_t &frameLength) {
  frameLength = 0;
  switch (cmd.type) {
    case CMD_AC_ON:      frameLength = sizeof(FRAME_POWER_ON); return FRAME_POWER_ON;
    case CMD_AC_OFF:     frameLength = sizeof(FRAME_POWER_OFF); return FRAME_POWER_OFF;
    case CMD_PLASMA_ON:  frameLength = sizeof(FRAME_PLASMA_ON); return FRAME_PLASMA_ON;
    case CMD_PLASMA_OFF: frameLength = sizeof(FRAME_PLASMA_OFF); return FRAME_PLASMA_OFF;
    case CMD_SET_TEMP:
      switch (cmd.temperature) {
        case 20: frameLength = sizeof(FRAME_TEMP_20); return FRAME_TEMP_20;
        case 21: frameLength = sizeof(FRAME_TEMP_21); return FRAME_TEMP_21;
        case 22: frameLength = sizeof(FRAME_TEMP_22); return FRAME_TEMP_22;
        case 23: frameLength = sizeof(FRAME_TEMP_23); return FRAME_TEMP_23;
        case 24: frameLength = sizeof(FRAME_TEMP_24); return FRAME_TEMP_24;
        case 25: frameLength = sizeof(FRAME_TEMP_25); return FRAME_TEMP_25;
        case 26: frameLength = sizeof(FRAME_TEMP_26); return FRAME_TEMP_26;
        case 27: frameLength = sizeof(FRAME_TEMP_27); return FRAME_TEMP_27;
        case 28: frameLength = sizeof(FRAME_TEMP_28); return FRAME_TEMP_28;
        default: return nullptr;
      }
    default: return nullptr;
  }
}

static void sendUartFrame(const uint8_t *frameBytes, size_t frameLength) {
  if (!frameBytes || frameLength == 0) {
    Serial.println("[UART] No frame mapped; nothing sent.");
    return;
  }
  Serial.print("[UART] TX HEX:");
  for (size_t i = 0; i < frameLength; ++i) Serial.printf(" %02X", frameBytes[i]);
  Serial.println();
  size_t written = AC_UART.write(frameBytes, frameLength);
  AC_UART.flush();
  if (written == frameLength) {
    Serial.printf("[UART] Sent %u bytes.\n", (unsigned)written);
  } else {
    Serial.printf("[UART] WARNING: wrote %u/%u bytes.\n",
                  (unsigned)written, (unsigned)frameLength);
  }
}

static void executeLocalCommand(const ParsedCommand &cmd) {
  if (!cmd.valid) { Serial.println("[PARSER] Unknown/ambiguous command; rejected."); return; }
  if (cmd.type == CMD_SET_TEMP && (cmd.temperature < 20 || cmd.temperature > 28)) {
    Serial.println("[PARSER] Temperature outside supported range 20..28; rejected.");
    return;
  }
  Serial.printf("[PARSER] Accepted: %s", commandName(cmd.type));
  if (cmd.type == CMD_SET_TEMP) Serial.printf(" %u C", cmd.temperature);
  Serial.println();
  size_t frameLength = 0;
  const uint8_t *frameBytes = frameForCommand(cmd, frameLength);
  sendUartFrame(frameBytes, frameLength);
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
  Serial.println("\nStarting ESP32-S3-EYE multilingual voice controller (Arabic/English/French)");
  if (psramFound()) Serial.printf("[MEM] PSRAM: %u bytes\n", ESP.getPsramSize());
  else Serial.println("[MEM] WARNING: PSRAM not detected; check board settings.");
  pcmBuffer = (int16_t *)heap_caps_malloc(PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!pcmBuffer) pcmBuffer = (int16_t *)malloc(PCM_BYTES);
  if (!pcmBuffer) { Serial.println("[FATAL] Audio buffer allocation failed."); while (true) delay(1000); }
  if (!initMicrophone()) { Serial.println("[FATAL] Microphone init failed."); while (true) delay(1000); }
  if (!initCommandUart()) { Serial.println("[FATAL] UART init failed."); while (true) delay(1000); }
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
