# ESP32-S3-EYE Egyptian Arabic Voice Controller

Arduino IDE firmware for Egyptian Arabic appliance voice commands on the **ESP32-S3-EYE Main Board V2.2**.

## Architecture

- The onboard microphone records a short command.
- Wi-Fi is used only to send the WAV recording to Google's **Gemini Transcribe 1** speech-to-text model.
- The transcription language is explicitly set to **Arabic (Egypt), `ar-EG`**.
- Local Arabic normalization, intent parsing, temperature validation and command decisions run on the ESP32-S3.
- No Google Assistant, no computer in the loop, no LLM command reasoning, and no model training.
- UART transmission remains disabled until the actual appliance protocol and safe electrical interface are confirmed.

## Speech-to-text service

- Provider: Google Gemini API
- Model: `gemini-transcribe-1`
- Endpoint: Gemini Interactions API (`v1beta/interactions`)
- Language hint: `ar-EG`
- Mode: verbatim transcription
- Custom vocabulary includes the appliance names and common command phrases.
- Audio upload uses Google's resumable Files API. Uploaded files are automatically deleted by Google after 48 hours.

**Free tier:** Google's current model pricing page lists a Free Tier for Gemini Transcribe 1. Free-tier availability and request/rate limits are controlled by Google and may change; this is not a promise of unlimited or lifetime-free usage. The free tier indicates that submitted data may be used to improve Google's products. Review Google's current terms and pricing before using private audio.

Create an API key in [Google AI Studio](https://aistudio.google.com/apikey). The API key is required; the board cannot authenticate to Gemini without it.

## Commands

- افتح التكييف / شغل التكييف -> `AC_ON`
- اقفل التكييف / اطفي التكييف -> `AC_OFF`
- افتح البلازما -> `PLASMA_ON`
- اقفل البلازما -> `PLASMA_OFF`
- ظبط الحرارة على 24 -> `SET_TEMP(24)`, allowed range 20..28

Spoken temperature phrases from twenty through twenty-eight are normalized locally. Unknown, contradictory or ambiguous requests are rejected.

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
4. After confirming a healthy microphone signal and adding the Gemini API key, type `r` and speak one short Egyptian Arabic command.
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

## Security and safety

- The prototype currently uses `setInsecure()` for HTTPS. Replace this with Google root-CA certificate validation before production.
- An API key embedded in firmware can be extracted from the device. For production, use a secure provisioning strategy or an authenticated proxy.
- Never commit `secrets.h` or publish your Gemini API key.
- Do not connect ESP32 GPIO directly to the appliance PCB until UART voltage levels, isolation, ground reference and the actual frame protocol have been verified.
- This firmware currently logs accepted commands but sends **no UART bytes**.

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
