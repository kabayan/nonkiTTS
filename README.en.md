# nonkiTTS

[日本語](README.md) | English

A small text-to-speech engine that runs entirely in the browser or on an ESP32. It speaks Japanese and English, and no text is sent to a synthesis server. 17 voices are included:

| Language | Male | Female |
| --- | --- | --- |
| Japanese (9 voices) | `man2` `man3` `man4` `man5` `man6` | `female2` `female3` `female4` `female5` |
| English (8 voices) | `man2-en` `man3-en` `man4-en` `man5-en` `man6-en` | `female2-en` `female3-en` `female4-en` |

Japanese voices accept ordinary Japanese text, including kanji. English voices read English text only. Japanese voices can use standard or Kansai-dialect intonation; the text itself is read as written. In the browser demo, each voice can also sing (three songs in Japanese, three in English).

Typical speed per second of audio: about 0.02 s in a PC browser (Ryzen 5 4600H, Chrome) and about 0.42 s on an ESP32 (AtomS3R).

- [Try it in your browser](https://kabayan.github.io/nonkiTTS/js/?lang=en)
- [Flash an ESP32 from your browser](https://kabayan.github.io/nonkiTTS/esp32/)
- [Model and dictionary versions](release.json) / [SHA-256 of the distributed files](manifest.json)

The browser demo can be switched to English. The installer page and the detailed guides ([js/README.md](js/README.md), [esp32/README.md](esp32/README.md)) are in Japanese. The essential steps are below.

## Repository layout

| Path | Contents |
| --- | --- |
| `js/` | Browser demo, WASM, embedding example, WASM build script |
| `esp32/` | AtomS3R source, build and flashing scripts, prebuilt firmware |
| `csrc/` | C code shared by both versions: synthesis, text reading, and accent processing |
| `assets/` | Models, dictionaries, and reference audio used by both versions |

Training data, training and evaluation tools, and development servers are not included.

## Get the files and run the demo locally

```sh
git clone https://github.com/kabayan/nonkiTTS.git
cd nonkiTTS
python3 scripts/distribution.py check
python3 scripts/distribution.py site
python3 -m http.server 8000 --directory dist
```

Then open `http://localhost:8000/js/`.

## Use it from JavaScript

Serve `js/` and `assets/` over HTTP and keep their relative locations.

```js
import { createSynthesizer } from './js/embedding.js';
const synth = await createSynthesizer({ voice: 'man2-en' });
const { pcm, sampleRate } = synth.synthesize('Would you like a cup of tea?');
// pcm is a Float32Array. Copy it into a Web Audio API AudioBuffer to play it.
```

`voice` is an id from `js/voices.json`. Only the selected voice and the dictionary for its language are downloaded. For Kansai intonation, add `dialect: 'kansai'` with a Japanese voice. To switch between voices, use `js/engine.js` directly; it reuses dictionaries that are already loaded.

To rebuild the WASM, activate Emscripten SDK 6.0.9 and run `bash js/build.sh`.

## Use it on an ESP32

The supported hardware is **M5Stack AtomS3R (8 MB flash / 8 MB PSRAM) with Atomic Echo Base**. The images are not for other boards or audio bases.

The easiest way is the [browser installer](https://kabayan.github.io/nonkiTTS/esp32/), using Chrome or Edge on a PC. From the command line, replace the port with your own:

```sh
python3 -m venv .venv
source .venv/bin/activate
python -m pip install 'esptool==4.12.0'
python esp32/flash.py --voice man2-en --port /dev/ttyACM0
```

For Kansai intonation, add `--dialect kansai` with a Japanese voice.

**Flashing replaces the existing firmware, partition table, voice, and dictionaries.** Back up anything you need first.

Up to v5.1, the device could restart once by itself during startup, for example on the first start after flashing. v5.1.1 fixes this. Devices flashed with v5.1 or earlier are not updated automatically, so please flash them again with v5.1.1. The fix has been confirmed on one AtomS3R. If a device with v5.1.1 keeps restarting or does not start, there may be a different problem.

After startup:

- Press BtnA to hear three sample sentences in turn, in the language of the voice.
- Send a line of text over the USB serial console (115200 bps) to have it spoken.
- Disconnect USB flashing, then connect to `nonkitts-v5` over Bluetooth from the installer page to send text (up to 126 bytes of UTF-8) or change the volume. The initial volume is 60/255, and changes last until restart.

To build the firmware, install ESP-IDF v5.5, then run:

```sh
export IDF_PATH=/path/to/esp-idf
source "$IDF_PATH/export.sh"
bash esp32/build.sh
python esp32/flash.py --voice man2-en --port /dev/ttyACM0 --built
```

The app is the same for all voices. `flash.py` writes the selected voice to a separate partition.

## License and attribution

The code and the 17 voice models are released under the MIT License. The dictionaries, Open JTalk, and other third-party components have their own terms: see [NOTICE.md](NOTICE.md) (in Japanese, including training sources and points that remain unverified) and [js/NOTICE-english.txt](js/NOTICE-english.txt) (license texts for the English dictionary and pronunciation model). The standard Japanese and Kansai user dictionaries are each licensed as a whole under CC BY-SA 4.0, not MIT, except that the set of English words taken from the CEFR-J Wordlist stays under its original terms (free for research and commercial use, with proper citation). Their sources are listed in section 6 of [NOTICE.md](NOTICE.md) and in [js/NOTICE-kansai.txt](js/NOTICE-kansai.txt) (both in Japanese). nonkiTTS is based on sanoTTS-jp by ayutaz, with its own model configuration, dictionaries, and playback processing.

Do not use any of the voices to impersonate a person without their explicit consent, to mislead people, or to spread misinformation.
