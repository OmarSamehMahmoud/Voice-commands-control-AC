# KOJI Wake Word Integration

## Target behavior

The ESP32-S3-EYE Main Board V2.2 continuously monitors its onboard MSM261S4030H0R microphone for the custom wake phrase **"KOJI"**. Wake-word detection must run locally and must not require Wi-Fi.

After KOJI is detected:

1. Stop wake-word buffering and capture the user's command.
2. Use the existing Gemini Transcribe 1 path only for speech-to-text.
3. Keep Arabic (Egyptian), English, and French intent parsing on the ESP32-S3.
4. Send only validated commands using the existing UART frames.
5. Return to local KOJI detection.

## Existing firmware constraints

- Arduino-ESP32 3.x project, not ESPHome.
- Microphone: I2S, 16 kHz, 32-bit slot, mono LEFT; GPIO 41 (BCLK), GPIO 42 (WS), GPIO 2 (DIN).
- Existing command audio buffer: 16 kHz mono PCM16.
- PSRAM: 8 MB.
- Existing Gemini and UART command handling must remain unchanged.
- Serial commands `r` and `d` should remain available as diagnostics, but not be required for normal voice operation.

## Model-generation route

The microWakeWord training service accepts a custom phrase and produces an INT8 TensorFlow Lite model plus a manifest. The requested phrase for this project is exactly **KOJI**.

Important compatibility distinction:

- The microWakeWord artifact is a streaming TFLite model intended for the microWakeWord runtime (not an Espressif WakeNet `wn9_*.bin` model).
- The training manifest must use schema `version: 2`; the current trainer emits the v2 fields (`trained_languages`, `feature_step_size`, and `tensor_arena_size`). The checked-in KOJI config is set to version 2 for this reason.
- ESPHome's current microWakeWord implementation uses Espressif `esp-tflite-micro`, `esp-nn`, and `esp-micro-speech-features`, then performs the feature scaling and streaming inference loop. This is the best implementation reference for the custom Arduino firmware. It is not a drop-in Arduino library: the component's task scheduling, audio frontend state, tensor arena, model input/output state, and probability window must be ported/adapted and compiled against the project's ESP32 Arduino/ESP-IDF versions.
- The current firmware uses Arduino APIs and a custom I2S capture path. The TFLite artifact cannot simply be copied into the sketch; an on-device TensorFlow Lite Micro inference path and the exact matching microWakeWord feature frontend must be integrated.
- Do not attempt to load a microWakeWord TFLite file through ESP-SR WakeNet APIs.
- Do not replace the current I2S microphone configuration or the command parser/UART mapping while adding wake-word detection.

Training service: https://microwakeword.com/

### Self-hosted training configuration added to this repository
A Google Colab notebook is also included: [`tools/koji-training/KOJI_Wake_Word_Training.ipynb`](../blob/feature/koji-wake-word-integration/tools/koji-training/KOJI_Wake_Word_Training.ipynb). It clones the trainer, persists intermediate training data in Drive, installs the environment, generates speech clips, pauses for a pronunciation review, then runs feature extraction, training, and export. The notebook checkpoints the exported TFLite model and v2 manifest to Drive before evaluation, so a failed test phase does not discard the model. A free Colab GPU is not guaranteed, and the TTS/data phases can still be lengthy. The notebook requires the user to start the Colab session and authorize Google Drive; it cannot be launched through GitHub on the user's behalf.


A second route is now prepared so the project is not dependent on a hosted training account:

- Configuration: `tools/koji-training/koji.yaml`
- Trainer: [interkelstar/microwakeword-trainer](https://github.com/interkelstar/microwakeword-trainer)
- The configuration targets the exact Latin-script phrase **KOJI**, includes near-homophone negatives such as KOGI, GOJI, CODY and COZY, and starts with 25,000 synthetic training samples plus 5,000 validation samples.
- It uses English Piper voices because the wake phrase is spoken as “KOH-jee”. The generated voice previews must be checked: a model trained on a mispronounced synthetic phrase will not reliably detect the intended pronunciation.
- The trainer is documented for Linux/WSL2, requires about 15 GB of disk space, and reports 8–14 hours for CPU training at its 50k-sample reference scale. Its documented synthesis and feature preparation phases add further time. This is not a one-click or instant CPU job.
- This produces a microWakeWord TFLite model, **not** a ready-to-flash Arduino firmware image. The custom TFLite Micro + feature frontend integration described below is still required.

The training config is a starter recipe, not a validated model. It must be evaluated with real KOJI recordings and hard negatives from the actual room before choosing the final detection threshold.

## Required model artifacts

Place the generated and downloaded files in:

```
VoiceCommandsAC/models/koji/
  koji.tflite
  manifest.json
  README.md
```

The exact model filename and manifest fields should be preserved from the downloaded package. Rename only after recording the original artifact metadata and verifying that the manifest references are updated consistently.

## Integration stages

1. Generate the custom **KOJI** model using the microWakeWord training service.
2. Inspect the model tensor input/output shapes, quantization parameters, operator set, streaming state, and manifest thresholds.
3. Integrate Espressif's TensorFlow Lite Micro runtime and the matching micro-speech feature frontend, using ESPHome's microWakeWord component as the reference implementation; pin compatible component versions and verify against the project's Arduino-ESP32 core.
4. Implement a streaming audio frontend that consumes the existing 16 kHz microphone stream without blocking I2S capture.
5. Add a state machine:
   - `WAKE_LISTENING`: local KOJI detection, no network requests.
   - `COMMAND_CAPTURE`: capture a bounded command clip after detection.
   - `COMMAND_TRANSCRIBE`: connect to Wi-Fi and call existing Gemini transcription.
   - `COMMAND_EXECUTE`: run the existing fail-closed parser and UART mapping.
   - `WAKE_COOLDOWN`: brief debounce/cooldown, then return to `WAKE_LISTENING`.
6. Keep the Serial Monitor diagnostic commands available for troubleshooting.
7. Validate on the actual ESP32-S3-EYE V2.2: wake recall, false activations/hour, response latency, PSRAM/internal RAM use, and behavior with room noise and different KOJI pronunciations.

## Safety and acceptance criteria

- No UART frame may be sent by a wake-word detection alone.
- No command may be executed unless the existing parser accepts a complete, unambiguous device/action/temperature intent.
- Wi-Fi must remain unused while waiting for KOJI.
- A failed/low-confidence wake detection must not start Gemini requests.
- Test UART output with the appliance disconnected before any physical appliance connection.
- Do not mark the feature production-ready until the actual downloaded model is loaded and tested on the target board.

## Current status

- [x] Dedicated integration branch created.
- [x] Existing Arduino firmware and hardware configuration reviewed.
- [x] Target wake phrase fixed as **KOJI**.
- [x] Add a reproducible Colab training notebook with Drive persistence and a TTS pronunciation-review checkpoint.
- [ ] Run training and obtain the KOJI TFLite model package.
- [ ] Integrate the matching TFLite Micro runtime and audio frontend (using ESPHome's current component as the implementation reference).
- [ ] Compile and test on ESP32-S3-EYE V2.2.
