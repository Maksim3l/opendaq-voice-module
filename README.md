openDAQ voice module
====================

An [openDAQ](https://opendaq.com) module with function blocks that change a
voice while you speak. Every block is an ordinary openDAQ function block, so it
works in any openDAQ application.

The [openDAQ voice changer](https://github.com/Maksim3l/opendaq-voice-changer)
is an application made for it.

## Blocks

| Block | Id | What it does |
|---|---|---|
| Mic Input | `VoiceMicInput` | Captures a microphone |
| File Input | `VoiceFileInput` | Plays a recording in place of a microphone |
| Noise Gate | `VoiceNoiseGate` | Silence while nobody speaks |
| Pitch Shift | `VoicePitchShift` | Higher or lower, more melody, words that glide up |
| Formant Shift | `VoiceFormantShift` | A larger or smaller speaker |
| Autotune | `VoiceAutotune` | Pulls the voice to the notes of a scale |
| Robot | `VoiceRobot` | A voice on one note |
| Old Radio | `VoiceOldRadio` | A 1950s radio |
| Hall | `VoiceHall` | Room and echo |
| Background | `VoiceBackground` | A crowd of up to 60 people behind the voice |
| AI Voice | `VoiceAiVoice` | Speaks with the voice of a short recording |
| Speaker Output | `VoiceSpeakerOutput` | Plays the sound. Starts muted |

The signals are mono Float32 with a linear time domain.

## Build

Needs CMake 3.24 and a C++17 compiler. openDAQ is fetched and built with it, so
the first build takes a while.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The module is in `build/bin`. To use it, copy these next to the other openDAQ
modules of your application: `voice_fb_module-64-0.module.dll`,
`onnxruntime.dll` and the folder `voice_sounds`. The module must be built
with the same openDAQ version as the application, now the commit of
`release-candidate/3.50` in `CMakeLists.txt`.

To build it as part of a CMake project that already has openDAQ:

```cmake
FetchContent_Declare(voice_fb_module
  GIT_REPOSITORY https://github.com/Maksim3l/opendaq-voice-module.git
  GIT_TAG main)
FetchContent_MakeAvailable(voice_fb_module)
```

Only tested on Windows. AI Voice needs Windows.

## AI Voice models

The models are too large for this repository. Get one of them:

| Model | Size | Delay | Download |
|---|---|---|---|
| Human | 2.3 GB | 0.92 s | `cmake --build build --target human_model` |
| Quick | 570 MB | 0.56 s | `cmake --build build --target voice_model` |

Without CMake, run `download_models.ps1` next to the module. Add `-Quick` for the
quick model.

Only use your own voice, or the voice of someone who agrees.

## Tests

```sh
cd build/bin
VOICE_FB_BACKEND=null ./test_voice_fb_module
```

Add the name of a test to run only that one. The `ai` test needs both models and
a recording in `VOICE_FB_TEST_VOICE`.

## Credits

 - Human model: [X-VC](https://github.com/Jerrister/X-VC) (MIT), exported by
   [FluffyVoices](https://huggingface.co/JohnBlvck/FluffyVoices)
 - Quick model: [MeanVC2](https://github.com/ASLP-lab/MeanVC2) (Apache-2.0),
   exported as [MeanVC2-ONNX](https://huggingface.co/kiarina/MeanVC2-ONNX). Its
   speaker encoder is CC BY-SA 3.0
 - [ONNX Runtime](https://onnxruntime.ai) (MIT) and
   [miniaudio](https://miniaud.io) (public domain or MIT-0)
 - The crowd is made from the
   [Hi-Fi TTS dataset](https://www.openslr.org/109) (CC BY 4.0), see
   `sounds/CREDITS.txt`

## License

MIT, see [LICENSE](LICENSE).
