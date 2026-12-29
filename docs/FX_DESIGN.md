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
- **Chain model.** `FxChain` is an ordered list of `FxSlot`s. Each slot holds a `juce::AudioProcessor`, which is either a native processor or a hosted `AudioPluginInstance`, plus bypass and mix settings. As built, a mono input is copied to both channels before the track's live chain (`Engine` monitor path), so the native stack always runs in stereo and Chorus, Room and Reverb keep their width on the monitor (before, a mono Hi-Z input ran the whole chain on one channel and the monitor was dead mono). The live path does not use `AudioProcessorGraph`: graph PDC would delay the shorter branch of a dry/wet split.
- **RT-safe swaps.**
  1. On the message thread, edits build a new immutable `ChainSnapshot`. Every processor in it is created, `prepareToPlay(sr, maxBlock)`'d and state-restored on the message thread, as the VST3 host requires (it asserts the message thread and takes a `MessageManagerLock`).
  2. The snapshot is published through `std::atomic<ChainSnapshot*>`. The audio thread picks it up at the start of the next block and crossfades old to new over one block.
  3. The old snapshot goes onto a lock-free retire queue and is deleted on the message thread. Hosted-plugin editors are deleted before their instance.
  4. The audio thread only calls `processBlock`: no allocation, no locks, no UI work.
- **Latency readout.** Each slot shows `getLatencySamples()` in samples and in ms at the current rate. The chain header shows the total. LoopMind re-reads latency after every prepare and on `AudioProcessorListener` `latencyChanged`. JUCE forwards VST3 `kLatencyChanged` and AU `kAudioUnitProperty_Latency` changes.
- **Warning.** If a slot or the chain total adds more than **1 ms** (48 samples at 48 kHz), the slot gets an amber "adds X ms" badge and the chain gets a warning line. Built-ins should always read 0. The 2x IIR oversampling in Drive adds a small fractional delay; it is reported, and its value is measured with `getLatencyInSamples()`.
- **Record compensation.** Recorded audio is shifted earlier by `device input latency + device output latency + chain latency` (`AudioIODevice::getInputLatencyInSamples()` / `getOutputLatencyInSamples()` plus the chain total), so loops line up with what the player heard. A loopback calibration in Settings measures the real round trip at 64 and 128 samples and stores a per-device offset. This is needed because it is unverified whether the reported ASIO latencies include the driver safety offset.

### Track chain (built, `trackChain()` in `src/engine/MixerFx.h`)
Every track carries the same 16 slots in one fixed order, from the moment it exists:

| # | Slot | Why here |
|---|---|---|
| 1 | Whammy | Pitch tracking needs the cleanest, single-note signal: first, as on a pedalboard. |
| 2 | Wah | Before drive and amp, so the sweep is driven (the classic wah-into-fuzz order). |
| 3 | Auto-Funk | Envelope filter: reads the picking dynamics before anything compresses them. |
| 4 | Compressor | Before the drives and amp, like a comp pedal: evens picking and adds sustain into the gain stages. |
| 5 | Drive 1 | Tube-Screamer style, a little cleaner (`driveInstance (0)`). |
| 6 | Drive 2 | The same circuit tuned a little hotter (`driveInstance (1)`); both on stack in series. |
| 7 | Amp | NAM or native. |
| 8 | Cab | Built-in, AK-SPKRS or user IR. |
| 9 | EQ 1 | Post-cab tone shaping (presets: the cut near 200 Hz). |
| 10 | EQ 2 | Post-cab tone shaping (presets: the presence / mid lift). |
| 11 | Phaser | Modulation after the amp, where it does not get smeared by distortion. |
| 12 | Chorus | |
| 13 | Tremolo | Last of the modulation, so it chops the modulated sound. |
| 14 | Delay | Time effects last; the repeats go into the rooms. |
| 15 | Room | Early reflections. |
| 16 | Reverb | Last. |

- **Deviations from "every effect type once".** The chain is capped at 16 slots (`kMaxFxSlots`, the size of the per-clip `FxState` used by captured automation and `MixerFxPlayback`). Two Drives and two EQs are needed by the board (Drive 1 / Drive 2) and by the presets (two post-cab EQs; one EQ can not stand in for both, because each slot is mixed in parallel at 50 %), so **High-pass** and **Gain** are not in the track chain: High-pass duplicates the EQ and Cab low cuts, Gain duplicates the track fader and the Amp's Master. Buses and outputs keep free stacks with every type.
- **Presets, the board and the mixer only switch slots and set parameters.** A preset fills the chain (slots it does not use are off at their defaults) and is applied in place (`MixerFxStack::updateConfig`: same slot types, so no rebuild and no DSP reset). Effect switches flip a bypass; nothing is inserted, removed or reordered. The mixer shows all 16 rows for a track, each with an **On / Off** switch in its heading; an off row folds to its heading. The order is fixed: tracks have no reorder, add or remove buttons.
- **Mapping older stacks (`toTrackChain`).** A preset file or project from before the fixed chain is mapped type by type: the n-th effect of a type goes to the n-th chain slot of that type with its on/off, mix and parameters. What has no slot (High-pass, Gain, a third Drive, a second Cab, a third EQ ...) is left out, first come first served, and reported: the preset's notes ("High-pass left out (no free slot in the track chain)") and, for projects, `ProjectInfo::fxNotes` ("Track 2 [scene 3]: Drive 3 left out ..."), which the status line shows when the project opens. Projects are rebuilt into the chain on load (`ProjectIO::installTrackChains`) and always save the full chain.
- **Bypassed slots cost about nothing.** A slot whose mix ramp has settled at 0 is skipped entirely ("asleep"): no DSP, no copy. When it wakes, its history is reset, so it starts clean. Timed with `LoopMindRender --bench --nouser` (12 s of stereo audio, Release): before, Amp + Cab alone 232.5 ms and the same Amp + Cab inside a 16-slot chain with the rest bypassed 398.6 ms (1.71x); after, both about 133 ms (1.0x); every slot on about 380 ms. The `TrackChain` test checks it on every run: the chain with only Amp and Cab on costs within 1.3x of the pair alone, all off under 10 %, and all off is an exact pass-through.
- **Spillover.** Switching Delay, Room or Reverb off mutes what feeds it (a 10 ms send ramp) while the wet output and the dry level carry on, so the tail rings out; the slot sleeps once its output has been silent for 0.1 s (plus the delay time). Switching it on again resumes at once.

### Built-in native FX (shipped in the binary)
| Slot | Algorithm | Code / licence | Latency |
|---|---|---|---|
| **Amp (NAM)** (built, `src/engine/NamModel.cpp`, voicing "NAM model") | **Own inference code, no third-party code**: NeuralAmpModelerCore and Eigen were *not* fetched. `NamModel.cpp` parses `.nam` JSON (`juce::JSON`) and runs A1 WaveNet, **A2 WaveNet** (bottleneck, per-layer kernels, layer 1x1, conv head, LeakyReLU), LSTM and **SlimmableContainer** (the largest sub-model is played). Weight order was matched against the reference counts; a model whose weight count does not match is refused. `NamLibrary` scans `Documents/LoopMind/Models` on the message thread (in `FxSlot::prepare` and from the UI picker); each loaded model is immutable and shared. Each `AmpSim` owns a `NamRunner` whose state buffers are sized at prepare to the largest model, so binding a model on the audio thread is pointer and memset work only. A model change dips the output over 10 ms, binds, then fades back in. Models are played only at their own rate (a model whose rate differs from the device rate, or that would not fit, plays the fallback). The slot keeps the model as a hidden 24-bit file-name id (`AmpParam::Model`, appended). Gain is a ±12 dB input trim; Bass/Mid/Treble are a post EQ (120 Hz shelf, 650 Hz peak, 3 kHz shelf, ±8 dB); the output is levelled from the model's `metadata.loudness`. **Fallback:** a missing model plays the native Clean voicing with the stack at noon plus the same post EQ, so the preset still sounds right. The maintainer's 1973 Twin model (A2) runs at about 14x realtime on one channel (about 7 % of a core) with 0.8 % THD on a hot clean note. | Own code. Model files are the user's own and never ship. | 0 for WaveNet/LSTM (causal). |
| **Amp (Native)** (built, `src/engine/AmpCab.cpp`) | Voicings Clean (blackface), Crunch (plexi/JCM800), Lead (hot-rodded Marshall), Modern high gain and Bass (Bassman). The amp is mono (it runs on (L+R)/2 and writes every channel; the cab adds the width). **Input leveller:** a peak-hold detector (20 ms attack, 1.5 s hold, 2.5 s release, gate at -54 dBFS, fast acquisition on the first note after 8 s of silence) trims the input towards a DI peaking at -8 dBFS, within +18/-6 dB scaled by the voicing (Clean and Bass fully, Crunch 75 %, Lead and Modern about 40 %, so high gain still responds to picking), eased so it never pumps. **Input gate** (the Amp's Gate, 0 = Off .. 10, default 0): a downward expander keyed by the guitar's own level before the volume pedal (the chain input, never a pre-amp compressor or drive), so a pedal swell or a half-down pedal does not move it. Its threshold sits 2 + Gate dB over the input's measured noise floor (any 1.5 s whose 20 ms powers stay within 3 dB under -54 dBFS RMS: hum and hiss, never a decaying note), so a ringing note fades on its own until it reaches the floor; 2 dB down per dB for the first 3 dB under, then 6 dB per dB to at most 20 + 4 Gate dB, 250 ms hold, 350 ms release, opens within a millisecond (`LoopMindRender --gate` measures it on long sustains). Then input coupling high-pass and a bright cap, pre-gain, then at 2x through `juce::dsp::Oversampling` `filterHalfBandPolyphaseIIR`: one to three ADAA triode stages (biased algebraic sigmoid) with **grid-conduction bias shift** (1 ms charge, 40 ms discharge: hard notes push the operating point, which gives the "bloom" and sag feel), per-stage cathode shelves, coupling high-passes and Miller low-passes; the **passive Fender or Marshall tone stack** solved per sample by nodal analysis; a **push-pull power stage** with a slight imbalance (even harmonics), clipped against a **sagging supply rail** (`rail*(tanh(y/rail+b)-tanh(b))`, 8 ms / 150 ms recovery); **output transformer and speaker interaction** as a resonance bump (impedance peak near the cab resonance, deeper with less feedback) and a presence top shelf after the DC block; then master. Output trims match every voicing's perceived loudness. | Own code (ADAA from Parker et al., DAFx-16; stack topology after Yeh and Smith, DAFx-06). JUCE `juce_dsp`. | IIR group delay of the oversampler plus a quarter sample per stage, reported rounded in `MixerFxStack::latencySamples()` (1-3 samples at 48 kHz). |
| **Cab** (built, `src/engine/AmpCab.cpp`, `CabIrLibrary.cpp`) | Six built-in cabinets, each a **minimum-phase FIR of about 21 ms** (1024 taps at 48 kHz) that `CabIrLibrary::prepareBuiltIns` designs once per rate on the message thread: a measured-style magnitude curve (speaker resonance as a resonant high-pass, box low cut, cone/cabinet peaks and dips, a deterministic irregular "cone break-up" ripple of peaks and notches between ~1.5 and 7 kHz, a 4th-5th-order cone roll-off near 4.5-6 kHz) miked by a blend of a dynamic on the cap edge (proximity lift, presence peak) and an off-axis ribbon (darker, fuller), with a small mic path offset; each mic curve is made minimum phase by folding its real cepstrum (16384-point FFT), then summed, truncated and faded, and levelled over 150 Hz-3 kHz like user IRs: 1x12 open, 2x12 open, 4x12 closed modern (V30-style), 4x12 closed vintage (Greenback-style), 1x10 combo, 4x10 bass. **Eight measured AK-SPKRS cabinets** (Adventure Kid, CC BY 4.0) follow "User IR" in the cabinet list (indices 7-14, so older projects keep their indices): AK US 2x12 Vintage open (`VinUs_002`), AK US 4x12 80s (`80sUs_002`), AK US 4x12 Modern (`ModUs_003`), AK US 4x12 Modern warm (`ModUs_002`), AK UK 4x12 Vintage (`VinUk_002`), AK UK 4x12 80s (`80sUk_002`), AK UK 4x12 Modern (`ModUk_002`) and AK Lo-fi radio (`Radio_001`). The WAVs (44.1 kHz 32-bit float, 16-65 ms) are embedded with `juce_add_binary_data` (`LoopMindCabIrs`), decoded once and prepared per rate by `prepareBuiltIns` like user IRs, plus a pre-delay trim (from 2 samples before the first sample above -34 dB of the peak), so they start at once and add 0 latency; responses longer than 2048 taps get a raised-cosine fade over the last eighth. Of the pack's 36 files, the dark `_001` takes (60-96 ms, main energy 10-12 ms after onset), the 19 unlabelled top-level files (flatter full-range speakers, several only 31-480 samples long) and the `Speaker` folder (hi-fi style) were left out. These IRs have a strong 150-250 Hz hump and a 500 Hz-1 kHz dip compared with the designed cabinets, so the factory presets that use them pair them with less amp Bass, a cab low cut and two post-cab EQs (a cut near 200 Hz, a mid lift at 0.8-1.8 kHz): Crunch (AK UK 4x12 80s) and Lead (AK UK 4x12 Modern); Clean names a user IR with an AK fallback. Ambient keeps a designed cabinet (the AK version moved its balance too far). The settings came from a `--try` parameter sweep scored against the old band balance with about 1.5 dB more 80-250 Hz. `LoopMindRender --cabs` prints every cabinet's response (with its length and the share of energy in its first 5 ms) and `--cabsweep N` renders preset N through each cabinet. **User IR** runs a direct-form FIR (`FloatVectorOperations::addWithMultiply` per tap) over a user file that `CabIrLibrary` copied to `%APPDATA%\LoopMind\IRs`, folded to mono, resampled, trimmed below -60 dB, capped at 2048 taps, faded and normalised on the message thread. The slot stores the IR as a 24-bit id of its file name (a hidden float parameter), so projects and presets stay plain numbers; a missing IR falls back to the 2x12 model. Cabinet and IR changes crossfade over 12 ms. Low cut and high cut (off at 20 Hz and 20 kHz) and mix. `juce::dsp::Convolution` was not used: replay stacks switch cabinets on the audio thread, and its per-instance loader thread and load-time allocation did not fit that. **Stereo dual cab (appended params "Right cab" and "Stereo"):** a second cabinet is blended as mid/side, `L = A + k(B'-A)`, `R = A - k(B'-A)` with `k = Stereo/2`, so the mono sum is exactly the main cabinet (no comb filtering in mono). `B'` is the right IR time-aligned to the main one (lag 0-48 samples, the right side only delayed, and polarity, from the tap cross-correlation, worked out on the message thread). When both inputs have been identical for longer than the IR, the cab convolves once and reuses it (`dualMono`). **AK correction:** the embedded AK IRs get a measured cut near 160 Hz (Q 0.7) and 3.2 kHz (Q 0.9) until 100-250 Hz is at most +4 dB and 2.5-4 kHz at most +6 dB over the 500 Hz-2 kHz average (they measured +15-24 dB and +13-15 dB), then re-levelled; user IRs are untouched. **User IR folders:** `%APPDATA%\LoopMind\IRs` and also `Documents\LoopMind\IRs` (scanned in place, not copied). Capping a 0.5 s IR (the maintainer's Mesa 4x12) at 2048 taps changes its response by at most 0.7 dB from 40 Hz to 4 kHz (`LoopMindRender --irtrim file`), so the cap stays. A missing user IR falls back to AK UK 4x12 Vintage. | Own code. | 0 (direct convolution; tested). |
| **Compressor** (built, `MixerFx.cpp`) | Feed-forward, stereo-linked peak detector, 6 dB soft knee, gain smoothed in dB. Threshold, ratio, attack, release, makeup. A soft ceiling after makeup (linear to -7 dBFS, then a `tanh` approach to -1 dBFS) catches the attack overshoot that makeup would otherwise turn into peaks. In the track chain it sits before the drives and the amp, like a compressor pedal (Clean and Ambient use it there: a fast attack, so the amp sees an even level). | Own code. | 0. |
| **EQ** (built) | Post-cab tone shaping: low shelf (110 Hz), sweepable mid peak, high shelf (4 kHz), low cut and high cut (off at 20 Hz / 20 kHz). Biquads redesigned only when a value changes. | Own code. | 0. |
| **Room** (built) | Short stereo room / early reflections: eight taps per side (3-47 ms scaled by Size) off the mono sum, a Schroeder all-pass diffuser per side, tone low-pass and a 160 Hz low cut, mid/side width. The main source of width on a mono guitar. | Own code. | 0 (dry path is direct). |
| **Phaser** (built, `MixerFx.cpp`) | 4 or 6 first-order all-passes swept 200 Hz-2 kHz by an LFO (rate 0.05-5 Hz, depth), feedback, stereo LFO offset; the 50 % slot mix makes the notches. After amp/cab. | Own code. | 0. |
| **Tremolo** (built) | Amplitude LFO, sine to square, free (0.5-15 Hz) or synced to the scene tempo (1/2-1/16, 1/8T); stereo mode offsets the right channel half a cycle. After amp/cab. | Own code. | 0. |
| **Auto-Funk** (built) | Envelope filter: stereo-linked envelope follower (sensitivity, attack, release) sweeps a resonant state-variable band or low-pass filter up or down between Low and High. Before the amp. | Own code. | 0. |
| **Whammy** (built) | Granular pitch shifter for the pedal: two sin²-windowed grains on a short delay line at the pitch ratio, each new grain aligned by correlation. Nine modes (±1/±2 oct, +5th, +4th, -5th, detune, dive bomb). Heel = the dry input. First in the chain. | Own code. | Dry path 0; shifted path about 16 ms nominal (shown in the mixer slot, no PDC). |
| **Drive 1 / Drive 2** (board) | Two Drive instances in series before the amp (`driveInstance`), level-matched on a DI guitar: each alone about +0.5 dB over bypass, both on about +0.9 dB over one. | Own settings of the Drive below. | 0. |
| **Mix law** (built) | Delay, Reverb and Room are ambience effects: dry stays at unity up to 50 % mix and the wet signal is added (`dry = min(1, 2 - 2 mix)`, `wet = min(1, 2 mix)`); the endpoints are unchanged (0 = dry, 1 = wet). Every other effect crossfades. Before this, a 35 % delay plus a 40 % reverb cut the dry guitar by about 7 dB. Delay repeats now pass a damping low-pass and a 110 Hz low cut on the output and in the loop; the reverb input is band-limited (180 Hz-6.5 kHz). | Own code. | 0. |
| **Drive** (built, `MixerFx.cpp`) | Tube Screamer (TS808/TS9) model with the same params (Drive, Tone, Level). The op-amp gain path is a 720 Hz one-pole high-pass (4.7 kΩ / 0.047 µF) with gain `1 + (51k + 500k·pot)/4.7k`, the Drive knob mapped to the pot's log taper; the feedback diode pair is a soft symmetric `asinh` clip, followed by the 51 pF feedback low-pass whose corner falls as drive rises. The output is the input plus the clipped mids (the non-inverting stage), so lows pass clean and the mids hump and compress, then the tone low-pass and level. | Own code. | 0. |
| **Delay** | `juce::dsp::DelayLine` with `Lagrange3rd` interpolation. Syncs to the looper BPM or runs free in ms. The feedback path has HP/LP filters, soft-clip saturation and slow wow/flutter modulation. Has a ping-pong option. Airwindows TapeDelay2 (MIT) is a reference. | JUCE plus own code. | 0 added. |
| **Reverb** | Plate: el-visio `dattorro-verb`, plain C, wrapped. Has pre-delay, decay, damping and mix. `juce::dsp::Reverb` (Freeverb) is the "Room" alternative and the bring-up placeholder. | `dattorro-verb`: MIT. JUCE. | 0. |
| **Gate** (optional, off by default) | Simple RMS gate with hysteresis and no lookahead. | Own code. | 0. |

**v1.x candidates, not in the first build:** CloudSeedCore ambient reverb (MIT; credit Ghost Note Audio and do not imply endorsement), and Airwindows kPlate140, kCathedral5 and Galactic3 (MIT, tagged "Zero Latency" by the vendor).

**Kept out of the binary (GPL):** chowdsp_utils GPL modules (including `chowdsp_waveshapers` and `chowdsp_reverb`), BYOD, Dragonfly, MVerb, Guitarix, ToneTwistPlugs, Proteus, AIDA-X and the pelennor NAM models.

### Default content that ships
- **Cab IR:** eight IRs from **Adventure Kid's AK-SPKRS** pack are bundled (approved by the maintainer), licensed under **CC BY 4.0** (http://creativecommons.org/licenses/by/4.0/; source https://www.adventurekid.se/akrt/free-reverb-impulse-responses/, whose author asks for a credit when they ship in software). The original files sit unchanged in `assets/ir/ak-spkrs/` and are embedded in the binary. Attribution: `assets/ir/ak-spkrs/NOTICE.txt` (credit, licence link, list of files, and the changes LoopMind makes: mono fold, pre-delay and tail trim, resampling, 2048-tap cap and fade, level normalisation, LoopMind's own display names) is appended to `ThirdPartyNotices.txt` by `cmake/ThirdPartyNotices.cmake`, and About LoopMind shows a credit line above the notices. The designed cabinets are still synthesised at run time (own code). Another candidate if more are wanted: freesound user mansardian's cab-blend IRs (CC BY 4.0, https://freesound.org/people/mansardian/sounds/648392/). Users load their own IRs too.
- **Amp model:** no redistributable `.nam` exists (searched 2026-12: no CC0 or CC BY packs; pelennor2170/NAM_models is GPL-3.0; TONE3000 and ToneHunt terms forbid bundling). So:
  1. The Clean factory preset names a model file (`73 Twin Reverb V 555 DI 2.nam`) and a user IR (`TF MESA ST 4X12A V30 57 3 - Enhanced.wav`) by file-name id. When the user has them in `Documents/LoopMind/Models` and `Documents/LoopMind/IRs` it plays them; otherwise it falls back to the native Clean voicing and AK UK 4x12 Vintage, measured at -13.5 dB perceived against -14.6 dB with the model. Those files are TONE3000 personal-use captures: they are never copied into the repo, tests or installer (tests use synthetic models and skip the real one when absent).
  2. The Amp voicing list ends with "NAM model"; the mixer shows a model picker for it.
  3. Later, the maintainer may capture an amp he owns with the NAM trainer and ship that model as CC0. Not in v1.
- **Notices:** no NAM, Eigen, nlohmann or chowdsp code is in the binary (own code), so nothing to add for the amp, drive or NAM player.

### Amp-modelling research (2026-12, no downloads)
| Project | Licence | Use |
|---|---|---|
| NeuralAmpModelerCore (sdatkinson) | MIT (Eigen MPL-2.0, nlohmann MIT) | Reference player; could replace our inference if A2 grows new layer types. |
| NeuralAudio (mikeoliphant) | MIT | Best framework-free NAM/RTNeural loader if we ever drop our own. |
| RTNeural, RTNeural-NAM | BSD-3 | RTNeural-NAM is experimental. |
| chowdsp_wdf | BSD-3 | WDF building blocks (no triode model); good for a future native stack or clipper. |
| KlonCentaur (Chowdhury) | BSD-3 | Reference only. |
| SmartGuitarAmp | Apache-2.0 | Reference only. |
| chowdsp_utils waveshapers/filters, BYOD, AIDA-X, Proteus, Guitarix | GPL-3.0 / GPL | Kept out. |
| Koren triode equations | Paper | Implement from the equations, do not copy code. |

### Third-party plugin hosting
| OS | Formats | Notes |
|---|---|---|
| Windows | VST3 | `JUCE_PLUGINHOST_VST3=1`. Scans `%LOCALAPPDATA%\Programs\Common\VST3` and `%CommonProgramFiles%\VST3` (`C:\Program Files\Common Files\VST3`). |
| macOS | VST3, AU (v2 `.component` and v3 `.appex`) | Adds `JUCE_PLUGINHOST_AU=1`. AU plugins are found through the system component registry. As built, instances are created synchronously, so an AUv3 that needs asynchronous creation does not load yet. VST3 folders: `~/Library/Audio/Plug-Ins/VST3` and `/Library/Audio/Plug-Ins/VST3`. |
| Linux | VST3 | `~/.vst3`, `/usr/local/lib/vst3`, `/usr/lib/vst3`. LV2 is deferred. |
- **Not hosted in v1:** VST2 (no SDK licence for new developers; this rules out TSE 808 and TS-999) and CLAP (JUCE cannot host it; `juce_clap_hosting` is "super-alpha").
- **JUCE pin:** JUCE **8.0.11 or later** (or 9.0.x). It bundles VST3 SDK 3.8 (MIT) and the ASIO SDK. `JUCE_ASIO=1` is enough. Formats are registered with the free function `addDefaultFormatsToManager()`; `addDefaultFormats()` was deleted in 8.0.9.
- **As built (src/plugins):**
  - **Scan, out of process.** `PluginScanner` (background thread) walks each format's default folders plus `%LOCALAPPDATA%\Programs\Common\VST3` and the user's extra folders, and scans every new or changed file (modification time) in a child: `LoopMind.exe --plugin-scan <format> <file> <result.xml>`. A non-zero exit or missing result ("crashed") or a 30 s timeout (child killed) blacklists the file until **Retry** in the Plugins window. Results, the scanned-file list, the blacklist and the extra folders live in `plugins.xml` next to the settings (`PluginCatalog`; JUCE's `KnownPluginList` is not used). Startup runs the incremental scan; **Rescan all** rescans everything. Only scanning is protected: a plugin that crashes inside `processBlock` still takes the app down.
  - **Insert points.** The fixed 16-slot track chain stays. A track takes up to 4 plugins, each at one of three points: **Pre-amp** (after Compressor, before Drive 1), **Post-cab** (after Cab, before EQ 1) or **End** (after Reverb). `MixerFxStack` / `MixerFxPlayback::processWithInserts` split the chain at those boundaries (`insertPointBoundary`) and call `FxInsertTap::processPoint`. Buses and output pairs take up to 4 plugins after their own stack.
  - **Two instances per track slot.** Monitoring and loop playback run independent FX, so each track slot holds a live and a replay instance sharing one `PluginSlotControl` (bypass, auto-bypass, FBV switch). The editor edits the live instance; parameters follow to the replay one on a 10 Hz poll and the full state when the editor closes. Captured FX automation does not include plugin parameters.
  - **Real-time rules.** Instances are created, prepared and released on the message thread; every change builds a new immutable `PluginInsertSet` and swaps it in through the engine's chain slots (`Engine::setTrackInserts / setBusInserts / setOutputInserts`). `HostedPlugin::prepare` is idempotent for the same rate and block, so an instance can sit in the outgoing and incoming set. An instance that renders offline (a converted loop, an edit of a loop's MIDI) is one of its own: `HostedPlugin::restart` starts it from silence and from its first state, with `setNonRealtime (true)`. `process` uses buffers allocated in `prepare` (an `AudioBuffer` that refers to them, a pre-sized `MidiBuffer`), maps channels 0/1 onto the plugin's main buses (stereo requested, mono handled), takes any block size (split at 512) and is re-prepared when the device rate changes. `NoAllocation` tests cover it with a well-behaved fake plugin.
  - **Latency.** A plugin's reported latency is read when it is prepared and shown on its row. The live set's latency is added to the track's record compensation (`Engine::recordLatencyFor`), so a take through the plugin is written that much earlier and sits where it was played. Bypass keeps the latency (the dry path runs through a matching delay, ~10 ms crossfade), so switching never moves a loop. The live monitor path is not compensated (it is what you hear).
  - **Guards.** Output with NaN / inf / samples above +60 dBFS is replaced by the (delayed) dry signal for that block and the slot auto-bypasses, with a status message, until the user switches it on. Per-block time is measured against real time; a plugin above 80 % raises an overload warning and shows its load.
  - **Instruments.** A plugin instrument is a `PluginInstrument` (an `Instrument`) in the track's instrument slot: same menu (after the built-in presets), same `KeyboardHub` routing (the track's keyboard or all keyboards; FBV ports never reach it), same record path (output latency plus the plugin's latency). The five macro knobs drive its first five parameters.
  - **FBV.** A track slot can take an effects-bank switch (FX bank 1-3, A-D) in place of that switch's built-in effect; the press flips the slot on the audio thread.
- **State save:** each slot stores format, uid (`createIdentifierString`), file, name, version, the full `PluginDescription` XML, base64 `getStateInformation()`, its point, bypass and FBV switch, in the project (`"plugins"` on tracks, buses, outputs; `"plugin"` inside a track's `"instrument"`) and in user FX presets (a preset without plugins leaves the track's plugins alone). A plugin that is not installed on load becomes a "Missing: <name>" slot that passes audio dry (an instrument is silent) and keeps the state blob, so a save does not lose it.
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

### FX presets (built, `src/model/FxPresets.cpp`)
- A preset is the whole track chain with its slots on or off. Four factory presets ship in the binary: **Clean, Crunch, Lead, Ambient**. (Funk, Blues, Modern High Gain, Slapback, Acoustic-ish and Bass-ish were removed; a project that used one keeps its stack, which is stored in the project, and only its name is no longer offered.) User presets are JSON files (`"format": "loopmind-fx-preset"`, the project's FX JSON) in `%APPDATA%\LoopMind\presets`, sorted by name, after the factory ones in the FBV preset order. A user preset saved before the fixed chain is mapped onto it when it is read (see Track chain).
- **Conversion of the factory presets.** Crunch and Lead start with both drives off. Crunch uses Gain 7.5, Bass 4.5 and Mid 7. Lead uses Gain 8.5. Clean and Ambient had their compressor after the post-cab EQ; in the chain it is before the amp, which changed their level and crest, so both were retuned (Clean: heavy compression with makeup and the Amp Master down; Ambient: gentle compression, Amp Master up) and measured again: Clean about -13.2 to -15 dB (true peak -2.3 dBTP, crest about 15 dB, NAM and fallback paths alike), Ambient -13.0 to -14.7 dB, Crunch and Lead about -13.9 dB.
- Factory stacks are full rigs (compressor where it helps, amp, cab, post-cab EQ, Room, Reverb, Delay where it suits) and are **matched at -14 LUFS short-term** (the 90th percentile of 3 s windows, within 1.5 dB) and on **perceived loudness** (short-term less 0.25 dB per dB of crest factor over 12 dB, all within 2 dB), with true peak below -1 dBTP (4x oversampled), crest under 17 dB and a mono sum within 1.5 dB, for a DI guitar peaking near -8 dBFS. Thanks to the amp's input leveller, the cleans stay within 2 dB of Lead for a DI peaking anywhere from -6 to -18 dBFS. The presets use the dual cab at Stereo 0.5 for width (side 4.5-14 dB below mid). The `PresetTone` test enforces all of this; `ToneDsp` covers the amp, leveller, NAM fallback, dual cab, drive and compressor ceiling (finite, allocation-free, latency).
- **Tone tool:** `LoopMindRender [folder] [--mono]` (built with the tests) plays a synthetic DI guitar (Karplus-Strong strings through a bridge humbucker: single notes, palm-muted chugs, power chords, strummed open chords) through every factory preset, writes 24-bit WAVs to `renders/` (gitignored) and prints LUFS, peak, spectral centroid, side/mid width and band shares (<80, 80-250, 250-800, 800-2.5k, 2.5-5k, >6k Hz). `--amps` calibrates voicings (level, THD), `--cabs` prints cabinet responses, `--bench` times each effect, `--chain N` shows metrics after each slot of preset N, `--levels` measures every preset with the DI at -6, -12 and -18 dBFS (short-term, LUFS, true peak, crest, perceived, bands, side, mono loss), `--irtrim file` compares a full IR with its prepared taps, and `--nouser` points the model and IR folders at an empty folder to hear the fallbacks.
- The mixer's **Presets** menu replaces the edited stack (shared or scene) and saves or deletes user presets.
- FBV: in both modes, holding STOMP / MODULATION / DELAY / REVERB recalls slots 1–4 of the preset page (`PagePreset1-4`; PEDALBOARD A–D until 3.7.0). Holding BANK ▲ / ▼ (`NextPreset` / `PrevPreset`) steps the live track through the factory presets and then the user presets, wrapping; the internal banks (`RecallPreset1-4`, `Prev/NextPresetBank`, user mappings only) work as before. Both go from the audio thread to the message thread through `Engine::popUiRequest`. A recall sets the live track's chain for the current scene (its scene override when it has one), in place: the slot types never change, so DSP history and ramps carry over. Banks 2-4 switch single slots on the audio thread (a bypass flip).

### Duplicate track (built)
`ProjectIO::duplicateTrack` adds a track in the next free slot after its source, with the source's state in every scene (with the live bypass and wah state), input, routing, sends, levels and monitoring, solo off and no clips, and selects it. `Action::DuplicateTrack` (MIDI-learnable) runs it on the selected track. With all 16 tracks in use it refuses with a message.

### New tracks
Since 5.0 the looper has one chain, the Input FX on the board's input (INPUT-FX.md): presets, switches, TAP and the pedal target it whatever track is selected, loops are recorded with its sound, and a new project starts it on the saved default sound, else "Clean". A looper audio track has no chain; an instrument track has the whole track chain, all off (dry) until switched on, and a Multitrack track keeps its own. Total added latency stays 0 samples apart from the Amp oversampler's few reported samples.

### Open decision (maintainer)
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
