# LoopMind — FX design


### Goals and limits
- Guitar goes into the Scarlett Hi-Z input and is heard live at 64-128 sample buffers over ASIO (Windows) or CoreAudio (macOS). Every built-in effect must add **0 samples of latency**: no lookahead, no linear-phase filters, no latency-adding convolution and no resampling in the live path.
- The device runs at **48 kHz**, the rate NAM models are normally trained at. If the device runs at another rate, the Amp slot shows a "rate mismatch, switch to 48 kHz" badge. v1 has no resampler.
- LoopMind never downloads plugins, models or IRs. It only finds files the user already has.

### Per-track chain architecture
```
HW input ch ─► Track input (trim, meter, tuner tap)
            ─► FxChain (serial slots: native or hosted)
            ─┬► Monitor bus ─► HW out
             └► Looper recorder (post-chain, latency-compensated)
```
- **Chain model.** `FxChain` is an ordered list of `FxSlot`s. Each slot holds a `juce::AudioProcessor`, which is either a native processor or a hosted `AudioPluginInstance`, plus bypass and mix settings. The chain stays mono until the Cab slot and goes stereo from Delay onward (Delay runs mono-in, stereo-out). The live path does not use `AudioProcessorGraph`: graph PDC would delay the shorter branch of a dry/wet split.
- **RT-safe swaps.**
  1. On the message thread, edits build a new immutable `ChainSnapshot`. Every processor in it is created, `prepareToPlay(sr, maxBlock)`'d and state-restored on the message thread, as the VST3 host requires (it asserts the message thread and takes a `MessageManagerLock`).
  2. The snapshot is published through `std::atomic<ChainSnapshot*>`. The audio thread picks it up at the start of the next block and crossfades old to new over one block.
  3. The old snapshot goes onto a lock-free retire queue and is deleted on the message thread. Hosted-plugin editors are deleted before their instance.
  4. The audio thread only calls `processBlock`: no allocation, no locks, no UI work.
- **Latency readout.** Each slot shows `getLatencySamples()` in samples and in ms at the current rate. The chain header shows the total. LoopMind re-reads latency after every prepare and on `AudioProcessorListener` `latencyChanged`. JUCE forwards VST3 `kLatencyChanged` and AU `kAudioUnitProperty_Latency` changes.
- **Warning.** If a slot or the chain total adds more than **1 ms** (48 samples at 48 kHz), the slot gets an amber "adds X ms" badge and the chain gets a warning line. Built-ins should always read 0. The 2x IIR oversampling in Drive adds a small fractional delay; it is reported, and its value is measured with `getLatencyInSamples()`.
- **Record compensation.** Recorded audio is shifted earlier by `device input latency + device output latency + chain latency` (`AudioIODevice::getInputLatencyInSamples()` / `getOutputLatencyInSamples()` plus the chain total), so loops line up with what the player heard. A loopback calibration in Settings measures the real round trip at 64 and 128 samples and stores a per-device offset. This is needed because it is unverified whether the reported ASIO latencies include the driver safety offset.

### Built-in native FX (shipped in the binary)
| Slot | Algorithm | Code / licence | Latency |
|---|---|---|---|
| **Amp (NAM)** | NeuralAmpModelerCore, pinned to **v0.6.0**. Loads user `.nam` files (A1, A2-Full and A2-Lite; the `NAM_ENABLE_A2_FAST` fast path defaults ON). Models are parsed and prewarmed on a loader thread, then swapped in through an atomic pointer. Model objects are allocated aligned, with Eigen vectorisation left on. The UI recommends A2-Lite for 64-sample buffers. Includes input and output gain. | NAM core: MIT. Eigen 5.0.1: MPL-2.0, with the GPL backends such as FFTW off. nlohmann/json 3.12.0: MIT. | 0 for WaveNet/LSTM (causal by design). NAM "Linear" (IR-type) models use partitioned FFT, so they are measured on load and reported. |
| **Amp (Native)** | Fallback used when no `.nam` is loaded: a clean/crunch preamp. Pre-EQ, ADAA `tanh` waveshaper with 2x `filterHalfBandPolyphaseIIR` oversampling (`useIntegerLatency = false`), then a tone stack. | Own code (ADAA from Parker et al., DAFx-16). | Small IIR group delay, reported. |
| **Cab IR** | `juce::dsp::Convolution`, default (uniform, zero-latency) mode, prepared with the real max block. IRs are trimmed to 2048 taps or fewer and resampled and normalised on load. Swaps use JUCE's built-in 50 ms crossfade. Includes HP/LP filters and mix. | JUCE. | 0 (stated in the JUCE header). |
| **Drive** | Tube Screamer-style overdrive. Pre-emphasis HPF, a diode-pair clipper built as a wave digital filter with `chowdsp_wdf` (header-only), 2x polyphase IIR oversampling, then tone LPF and level. ChowCentaur's WDF code (BSD-3) is a reference only. | `chowdsp_wdf`: BSD-3, keeping its MIT omega notice. No XSIMD. | IIR group delay only (a few samples), reported. |
| **Delay** | `juce::dsp::DelayLine` with `Lagrange3rd` interpolation. Syncs to the looper BPM or runs free in ms. The feedback path has HP/LP filters, soft-clip saturation and slow wow/flutter modulation. Has a ping-pong option. Airwindows TapeDelay2 (MIT) is a reference. | JUCE plus own code. | 0 added. |
| **Reverb** | Plate: el-visio `dattorro-verb`, plain C, wrapped. Has pre-delay, decay, damping and mix. `juce::dsp::Reverb` (Freeverb) is the "Room" alternative and the bring-up placeholder. | `dattorro-verb`: MIT. JUCE. | 0. |
| **Gate** (optional, off by default) | Simple RMS gate with hysteresis and no lookahead. | Own code. | 0. |

**v1.x candidates, not in the first build:** CloudSeedCore ambient reverb (MIT; credit Ghost Note Audio and do not imply endorsement), and Airwindows kPlate140, kCathedral5 and Galactic3 (MIT, tagged "Zero Latency" by the vendor).

**Kept out of the binary (GPL):** chowdsp_utils GPL modules (including `chowdsp_waveshapers` and `chowdsp_reverb`), BYOD, Dragonfly, MVerb, Guitarix, ToneTwistPlugs, Proteus, AIDA-X and the pelennor NAM models.

### Default content that ships
- **Cab IR:** Adventure Kid **AK-SPKRS** "Speakers & amps", **CC BY 4.0**. This is the default Cab IR. The About/Licences screen credits Adventure Kid, as the page asks when its IRs are bundled in software.
- **Amp model:** no redistributable `.nam` exists. The pelennor collection is GPLv3, and TONE3000's terms forbid rebundling. So:
  1. The Amp slot defaults to **Native** (clean/crunch).
  2. The empty NAM picker shows "Get models", which opens tone3000.com in the system browser. The user downloads the models and drops them in `Documents/LoopMind/Models`, which is watched.
  3. Later, Sean may capture an amp he owns with the NAM trainer and ship that model as CC0. Not in v1.
- **Notices:** `THIRD_PARTY_LICENSES.md` covers NAM core, AudioDSPTools, Eigen (MPL-2.0 plus a source pointer), nlohmann/json, chowdsp_wdf (plus the omega MIT notice), dattorro-verb, AK-SPKRS (CC BY 4.0), JUCE, VST3 SDK 3.8 (MIT) and the ASIO SDK.

### Third-party plugin hosting
| OS | Formats | Notes |
|---|---|---|
| Windows | VST3 | `JUCE_PLUGINHOST_VST3=1`. Scans `%LOCALAPPDATA%\Programs\Common\VST3` and `%CommonProgramFiles%\VST3`. |
| macOS | VST3, AU (v2 `.component` and v3 `.appex`) | Adds `JUCE_PLUGINHOST_AU=1`. AU plugins are found through the system component registry. AUv3 uses `createPluginInstanceAsync`. VST3 folders: `~/Library/Audio/Plug-Ins/VST3` and `/Library/Audio/Plug-Ins/VST3`. |
| Linux | VST3 | `~/.vst3`, `/usr/local/lib/vst3`, `/usr/lib/vst3`. LV2 is deferred. |
- **Not hosted in v1:** VST2 (no SDK licence for new developers; this rules out TSE 808 and TS-999) and CLAP (JUCE cannot host it; `juce_clap_hosting` is "super-alpha").
- **JUCE pin:** JUCE **8.0.11 or later** (or 9.0.x). It bundles VST3 SDK 3.8 (MIT) and the ASIO SDK. `JUCE_ASIO=1` is enough. Formats are registered with the free function `addDefaultFormatsToManager()`; `addDefaultFormats()` was deleted in 8.0.9.
- **Out-of-process scan:**
  1. LoopMind relaunches its own exe with `--plugin-scan` as a `ChildProcessWorker`, driven by a `KnownPluginList::CustomScanner` on the coordinator side.
  2. A crashed child is recorded through the dead-man's-pedal file, and the plugin is blacklisted with `applyBlacklistingsFromDeadMansPedal`.
  3. Results go in `KnownPluginList` XML in the app data folder. A rescan runs on demand and when a folder's modification time changes.
  4. Only scanning is protected. A plugin that crashes inside `processBlock` still takes the app down.
- **State save:** each hosted slot stores `PluginDescription::createXml()` plus base64 `getStateInformation()` in the project file, read and written on the message thread. If a plugin is missing on load, its slot becomes a "missing" placeholder that passes audio dry and keeps the state blob, so a save does not lose it.

### Recommended plugins (auto-detected, never downloaded)
After each scan, LoopMind matches `PluginDescription` name and manufacturer against this list. For any it finds, it offers "Use in default guitar chain" for that slot. For any it does not find, it shows the vendor link, which opens in the browser.

| Plugin | Slot | Why | Licence | Link |
|---|---|---|---|---|
| Ignite Amps Emissary 2.0 + NadIR | Amp / Cab | Long-standing free high-gain amp. KVR lists NadIR as zero-latency. | Freeware, closed | https://www.stltones.com/products/stl-ignite-emissary-plug-in-bundle |
| Lancaster Audio Pulse 2 | Cab | 4-slot IR blend loader. | Freeware, closed | https://www.kvraudio.com/product/pulse-2-by-lancaster-audio |
| Neural Amp Modeler plugin | Amp | Reference NAM player with an IR loader. Its resampler adds latency at rates other than 48 kHz. | MIT | https://github.com/sdatkinson/NeuralAmpModelerPlugin/releases |
| ChowDSP BYOD | Drive | Many drive models; reports its latency. Set oversampling to min-phase at a low factor. | GPL-3.0 (external only) | https://chowdsp.com/products.html |
| VZTec Fuzz | Drive | Free fuzz confirmed as VST3 with Apple Silicon support. | Freeware, closed | https://en.vztecfx.com/fuzz-plugin |
| ChowMatrix | Delay | Creative tree delay. | BSD-3 | https://github.com/Chowdhury-DSP/ChowMatrix |
| Valhalla Supermassive | Reverb / Delay | Very widely liked free ambient reverb and delay. | Freeware; EULA forbids bundling | https://valhalladsp.com/shop/reverb/valhalla-supermassive/ |
| TAL-Reverb-4 | Reverb | 80s plate. Stereo only, so it is placed after the chain goes stereo. | Freeware, closed | https://tal-software.com/products/tal-reverb-4 |
| Dragonfly Reverb | Reverb | Hall, room, plate and early-reflections reverbs. | GPL-3.0 (external only) | https://github.com/michaelwillis/dragonfly-reverb/releases |
| Surge XT Effects | Delay / Reverb | Broad open-source effects set. | GPL-3.0 (external only) | https://github.com/surge-synthesizer/surge |
| Airwindows Consolidated | Any | MIT algorithms, tagged zero-latency by the vendor. | MIT | https://github.com/baconpaul/airwin2rack/releases |

None of the closed plugins publishes a latency figure, so the badge rule above covers them.

### Default guitar chain (new track with a Hi-Z input)
`Input trim -> Gate (off) -> Drive -> Amp (NAM if a model is loaded, else Native) -> Cab IR (AK-SPKRS) -> Delay (BPM-synced, 1/8 dotted, 20% mix) -> Reverb (Plate, 15% mix) -> Output level`

Each slot can be swapped for a detected recommended plugin. Target total added latency is 0 samples, with only the Drive oversampler adding its few reported samples.

### Open decision (Sean)
- **JUCE licence route:** AGPLv3 (free; source goes to anyone who receives a binary; compatible with the GPL-3.0-only ASIO SDK), or the JUCE Starter EULA (closed source up to $20k revenue; whether the ASIO SDK then needs Steinberg's own licence is unverified). A private repo that is never shipped to others is fine under AGPLv3.

---

### Sources
- https://github.com/sdatkinson/NeuralAmpModelerCore
- https://github.com/sdatkinson/NeuralAmpModelerCore/releases
- https://raw.githubusercontent.com/sdatkinson/NeuralAmpModelerCore/main/CMakeLists.txt
- https://tone3000.com/guides/nam-a2-the-complete-guide
- https://www.tone3000.com/terms
- https://www.tone3000.com/api
- https://github.com/pelennor2170/NAM_models
- https://gitlab.com/libeigen/eigen/-/raw/master/COPYING.README
- https://github.com/nlohmann/json
- https://github.com/sdatkinson/AudioDSPTools
- https://github.com/sdatkinson/NeuralAmpModelerPlugin/releases
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_dsp/frequency/juce_Convolution.h
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_dsp/processors/juce_Oversampling.h
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_dsp/processors/juce_DelayLine.h
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_audio_basics/utilities/juce_Reverb.h
- https://raw.githubusercontent.com/juce-framework/JUCE/master/BREAKING_CHANGES.md
- https://raw.githubusercontent.com/juce-framework/JUCE/master/CHANGE_LIST.md
- https://raw.githubusercontent.com/juce-framework/JUCE/master/JUCE.spdx.json
- https://raw.githubusercontent.com/juce-framework/JUCE/master/LICENSE.md
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_audio_processors_headless/format_types/juce_VST3PluginFormatImpl.h
- https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_audio_processors_headless/format_types/juce_VST3PluginFormatHeadless.cpp
- https://raw.githubusercontent.com/juce-framework/JUCE/master/extras/AudioPluginHost/Source/UI/MainHostWindow.cpp
- https://juce.com/get-juce/
- https://github.com/jatinchowdhury18/juce_clap_hosting
- https://github.com/Chowdhury-DSP/chowdsp_wdf
- https://github.com/jatinchowdhury18/KlonCentaur
- https://github.com/Chowdhury-DSP/chowdsp_utils
- https://github.com/el-visio/dattorro-verb
- https://github.com/GhostNoteAudio/CloudSeedCore
- https://raw.githubusercontent.com/airwindows/airwindows/master/LICENSE
- https://airwindows.com/tapedelay2
- https://www.adventurekid.se/akrt/free-reverb-impulse-responses/
- https://www.kvraudio.com/product/nadir-by-ignite-amps
- https://www.kvraudio.com/product/pulse-2-by-lancaster-audio
- https://github.com/Chowdhury-DSP/BYOD
- https://en.vztecfx.com/fuzz-plugin
- https://github.com/Chowdhury-DSP/ChowMatrix
- https://www.kvraudio.com/product/valhallasupermassive-by-valhalla-dsp/details
- https://tal-software.com/products/tal-reverb-4
- https://github.com/michaelwillis/dragonfly-reverb
- https://github.com/surge-synthesizer/surge
- https://github.com/baconpaul/airwin2rack
- https://steinbergmedia.github.io/vst3_dev_portal/pages/VST+3+Licensing/VST3+License
