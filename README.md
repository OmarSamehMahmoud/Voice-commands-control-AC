# ESP32-S3-EYE Multilingual Voice Controller

Arduino IDE firmware for Egyptian Arabic, English, and French appliance voice commands on the **ESP32-S3-EYE Main Board V2.2**.

## Architecture

- The onboard microphone records a short command.
- Wi-Fi is used only to send the WAV recording to Google's **Gemini Transcribe 1** speech-to-text model.
- Gemini automatically detects the spoken language; Arabic (Egypt), English, and French are supported command languages.
- Local Arabic normalization, English/French command matching, intent parsing, temperature validation and command decisions run on the ESP32-S3.
- Accepted commands are mapped to the exact supplied hexadecimal UART frames and transmitted using UART1 TX-only (GPIO45, 9600 8E1).
- No Google Assistant, no computer in the loop, no LLM command reasoning, and no model training.
- UART1 transmit-only is enabled for the 13 supplied command frames. TX is configured on GPIO45 at 9600 baud, 8E1. Confirm the actual board connector/pad and electrical compatibility before wiring.

## Speech-to-text service

- Provider: Google Gemini API
- Model: `gemini-transcribe-1`
- Endpoint: Gemini Interactions API (`v1beta/interactions`)
- Language selection: automatic detection (no fixed `language_codes` hint), allowing multilingual recognition and code-switching.
- Mode: verbatim transcription
- Custom vocabulary includes appliance names in Arabic, English, and French.
- Audio upload uses Google's resumable Files API. Uploaded files are automatically deleted by Google after 48 hours.

**Free tier:** Google's current model pricing page lists a Free Tier for Gemini Transcribe 1. Free-tier availability and request/rate limits are controlled by Google and may change; this is not a promise of unlimited or lifetime-free usage. The free tier indicates that submitted data may be used to improve Google's products. Review Google's current terms and pricing before using private audio.

Create an API key in [Google AI Studio](https://aistudio.google.com/apikey). The API key is required; the board cannot authenticate to Gemini without it.

## Commands

- Arabic: افتح التكييف / شغل التكييف -> `AC_ON`; اقفل التكييف / اطفي التكييف -> `AC_OFF`; افتح البلازما -> `PLASMA_ON`; اقفل البلازما -> `PLASMA_OFF`.
- English: turn on the AC / open the air conditioner; turn off the AC / close the air conditioner; turn on/off the plasma.
- French: allume le climatiseur; éteins le climatiseur; allume/éteins le plasma.
- Temperature: ظبط الحرارة على 24 / set the AC to 24 / règle la température à 24 -> `SET_TEMP(24)`, allowed range 20..28.

Spoken temperature words from twenty through twenty-eight are recognized in Arabic, English, and French. Numeric temperatures work in all three languages. Unknown, contradictory or ambiguous requests are rejected; a device name is required for power commands.

## Arduino IDE setup

1. Install Arduino IDE 2.x.
2. Install **esp32 by Espressif Systems 3.0.x or newer** from Boards Manager.
3. Select **ESP32S3 Dev Module**.
4. Enable USB CDC On Boot.
5. Enable OPI PSRAM if offered for the selected target. Select 8 MB flash if offered.
6. Install **ArduinoJson 7.x** by Benoit Blanchon.
7. Open `VoiceCommandsAC.ino`.
8. Copy `secrets.example.h` to `secrets.h`.
9. Enter your Wi-Fi SSID, Wi-Fi password, and Gemini API key in `secrets.h`.
10. Select the correct serial port and upload.

The local `secrets.h` file is excluded from Git.

## First test — microphone before cloud STT

1. Open Serial Monitor at 115200 baud and select Newline.
2. Type `d` and press Enter. The board records four seconds and prints sample count, minimum, maximum, peak, RMS and clipping count. This diagnostic does **not** connect to Wi-Fi or call Gemini.
3. Speak normally near the onboard microphone. Repeat in a quiet room and compare RMS/peak values.
4. After confirming a healthy microphone signal and adding the Gemini API key, type `r` and speak one short command in Arabic, English, or French.
5. Inspect the returned transcript and the local parser decision in Serial Monitor.

The first bring-up uses Serial Monitor as the recording trigger. A physical push-to-talk button and LCD feedback can be added later.

## Confirmed microphone hardware — Main Board V2.2

The target hardware is **ESP32-S3-EYE Main Board revision 2.2**. The onboard digital MEMS microphone is **MSM261S4030H0R**.

| Signal | GPIO |
|---|---:|
| I2S BCLK / SCK | GPIO 41 |
| I2S WS / LRCK | GPIO 42 |
| I2S DATA / SDOUT | GPIO 2 |
| Channel | LEFT (L/R strap is low) |

The sketch configures Philips I2S standard mode, 32-bit slots, mono LEFT slot, and 16 kHz sampling. The microphone carries 24-bit audio in a 32-bit I2S slot; the current conversion keeps the upper 16 bits for the WAV payload. **Sample alignment and signal level still require verification on the physical board** using the `d` diagnostic before cloud transcription.

Audio sent to Gemini is 16 kHz, mono, signed 16-bit PCM WAV, four seconds.

## UART command output

UART1 is initialized as transmit-only on **GPIO45** using **9600 baud, 8 data bits, even parity, 1 stop bit (9600 8E1)**. The sketch sends the exact 14-byte frames supplied for POWER ON/OFF, PLASMA ON/OFF and temperatures 20..28. Frames are stored as byte arrays; checksum bytes are not recalculated or modified.

| Function | UART frame |
|---|---|
| POWER ON | `DD 0B FB 60 C5 01 22 00 14 00 00 00 11 8D` |
| POWER OFF | `DD 0B FB 60 C5 00 22 00 14 00 00 00 01 9E` |
| PLASMA ON | `DD 0B FB 60 C5 01 22 07 14 00 00 01 71 25` |
| PLASMA OFF | `DD 0B FB 60 C5 01 22 07 14 00 00 00 61 36` |
| TEMP 20 | `DD 0B FB 60 C5 01 22 0A 14 00 00 01 A1 F2` |
| TEMP 21 | `DD 0B FB 60 C6 01 22 09 14 00 00 01 A1 F2` |
| TEMP 22 | `DD 0B FB 60 C7 01 22 09 14 00 00 01 B1 E1` |
| TEMP 23 | `DD 0B FB 60 C8 01 22 09 14 00 00 01 41 50` |
| TEMP 24 | `DD 0B FB 60 C9 01 22 09 14 00 00 01 51 3F` |
| TEMP 25 | `DD 0B FB 60 CA 01 22 09 14 00 00 01 61 2E` |
| TEMP 26 | `DD 0B FB 60 CB 01 22 09 14 00 00 01 71 1D` |
| TEMP 27 | `DD 0B FB 60 CC 01 22 09 14 00 00 01 01 8C` |
| TEMP 28 | `DD 0B FB 60 CD 01 22 09 14 00 00 01 11 7B` |

**Electrical warning:** GPIO45 is a strapping pin on ESP32-S3. Confirm the selected GPIO45 pad is actually accessible on the ESP32-S3-EYE V2.2 assembly and that the appliance UART input is compatible with 3.3 V logic before connecting. Do not connect a 5 V or RS-232 signal directly to the ESP32. Connect signal ground only where the two boards' grounding/isolation design permits it. The sketch currently transmits immediately after a recognized command; first test with the appliance interface disconnected and verify the TX waveform/bytes using a 3.3 V-compatible logic analyzer or USB-UART adapter.

## Security and safety

- The prototype currently uses `setInsecure()` for HTTPS. Replace this with Google root-CA certificate validation before production.
- An API key embedded in firmware can be extracted from the device. For production, use a secure provisioning strategy or an authenticated proxy.
- Never commit `secrets.h` or publish your Gemini API key.
- Do not connect ESP32 GPIO directly to the appliance PCB until UART voltage levels, isolation and ground reference have been verified.
- UART output is enabled in this firmware and sends the configured frames immediately after an accepted command. There is no response/acknowledgement parser yet.

## Troubleshooting

- **No PSRAM:** check board target and PSRAM settings.
- **I2S initialization error:** use Arduino-ESP32 core 3.x and the ESP32-S3 target.
- **Very low RMS:** verify microphone routing, I2S pins and slot selection.
- **HTTP 400/403:** check the Gemini API key, project/API access, model availability and current free-tier limits.
- **HTTP 429:** free-tier rate or quota limit reached; wait for quota reset or review the current Google limits.
- **No transcript:** inspect the raw Gemini response printed on Serial Monitor.
- **Parser rejection:** inspect the transcript; the parser deliberately fails closed.

## Official references

- [Gemini Transcribe 1 model](https://ai.google.dev/gemini-api/docs/models/gemini-transcribe-1)
- [Audio transcription guide](https://ai.google.dev/gemini-api/docs/transcribe)
- [Gemini API pricing](https://ai.google.dev/gemini-api/docs/pricing)
- [Google AI Studio API keys](https://aistudio.google.com/apikey)
