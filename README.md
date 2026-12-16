# ESP32-S3-EYE Arabic Voice Controller

Arduino IDE firmware for Egyptian Arabic appliance commands.

## Architecture

- Internet is used only for speech-to-text through the OpenAI Audio Transcriptions API (model: gpt-transcribe).
- Arabic normalization, intent parsing, temperature validation and command decisions run locally on the ESP32-S3-EYE.
- No LLM and no model training.
- UART transmission is intentionally disabled until the actual appliance protocol and electrical interface are confirmed.

## Commands

- افتح التكييف / شغل التكييف -> AC_ON
- اقفل التكييف / اطفي التكييف -> AC_OFF
- افتح البلازما -> PLASMA_ON
- اقفل البلازما -> PLASMA_OFF
- ظبط الحرارة على 24 -> SET_TEMP(24), allowed range 20..28

Unknown, contradictory or ambiguous requests are rejected.

## Arduino IDE setup

1. Install Arduino IDE 2.x.
2. Install esp32 by Espressif Systems version 3.0.x or newer from Boards Manager.
3. Select ESP32S3 Dev Module.
4. Enable USB CDC On Boot.
5. Enable OPI PSRAM if offered for the selected target. Select 8 MB flash if offered.
6. Install **ArduinoJson 7.x** by Benoit Blanchon (the sketch uses the ArduinoJson 7 `JsonDocument` API).
7. Open VoiceCommandsAC.ino.
8. Copy secrets.example.h to secrets.h and enter Wi-Fi and OpenAI credentials.
9. Select the correct serial port and upload.

The secrets.h file is excluded from Git.

## First test — microphone before cloud STT

1. Open Serial Monitor at 115200 baud and select Newline.
2. Type `d` and press Enter. The board records four seconds and prints sample count, minimum, maximum, peak, RMS and clipping count. This diagnostic does **not** connect to Wi-Fi or call the API.
3. Speak normally near the board microphone. Repeat in a quiet room and compare RMS/peak values. Near-zero values indicate an I2S/pin/slot or microphone issue; frequent clipping indicates excessive signal level.
4. Only after the microphone diagnostics show a healthy signal, configure `secrets.h`, type `r`, and test one short voice command. Inspect the transcript and parser result.

This first bring-up uses Serial Monitor as the recording trigger. A dedicated physical push-to-talk button and LCD feedback can be added after confirming the exact board revision and pin availability.

## Confirmed microphone hardware — Main Board V2.2

The target hardware is **ESP32-S3-EYE Main Board revision 2.2**. The onboard digital MEMS microphone is **MSM261S4030H0R**.

| Signal | Schematic net / GPIO |
|---|---:|
| I2S BCLK / SCK | GPIO 41 |
| I2S WS / LRCK | GPIO 42 |
| I2S DATA / SDOUT | GPIO 2 |
| Channel selection | LEFT (L/R strap is low) |

The sketch configures Philips I2S standard mode, 32-bit slots, mono LEFT slot, and 16 kHz sampling. The microphone carries 24-bit audio in a 32-bit I2S slot; the current conversion keeps the upper 16 bits for the WAV payload. **This sample alignment and signal level still require verification on the physical board** using the `d` diagnostic before cloud transcription. Audio sent to STT is 16 kHz, mono, signed 16-bit PCM WAV, four seconds.

The GPIO mapping is taken from the Espressif ESP32-S3-EYE Main Board V2.2 schematic. This is not a generic ESP32-S3 pin assignment.

## Security and safety

- TLS certificate verification is disabled in this prototype using setInsecure(). Replace it with CA validation before production.
- An API key embedded in firmware can be extracted. Production should use an authenticated proxy that only forwards transcription requests.
- Do not connect ESP32 GPIO directly to the appliance PCB until UART voltage levels, isolation, ground reference and the actual frame protocol have been verified. This firmware currently logs accepted commands but sends no UART bytes.

## Troubleshooting

- No PSRAM: check board target and PSRAM settings.
- I2S initialization error: use Arduino-ESP32 core 3.x and the ESP32-S3 target.
- Very low RMS: verify microphone routing, I2S pins and slot selection.
- HTTP 401: check the API key.
- HTTP 400: inspect the API response in Serial Monitor.
- Parser rejection: inspect the transcription; the parser deliberately fails closed.
