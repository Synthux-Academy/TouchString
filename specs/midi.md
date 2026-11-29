# MIDI Spec

MIDI is **USB-device, input-only**. Code: `StringUI::_process_midi()` in [ui/string_ui.cpp](../ui/string_ui.cpp), voice and MPE routing in [string/string.cpp](../string/string.cpp), clock handling in [string/synclock.cpp](../string/synclock.cpp).

## 1. Enablement

- [common/config.h](../common/config.h): `#if !DEBUG → #define USB_MIDI`. A `DEBUG=1` build has **no MIDI** (the USB port is used for serial logging instead).
- `StringUI` member `daisy::MidiUsbHandler _midi`, initialised with a default `MidiUsbHandler::Config` in `StringUI::Init` (internal USB FS, Seed micro-USB).
- No UART/TRS MIDI is initialised. No MIDI output.
- Polled once per UI tick (~4 ms) at the start of `StringUI::Process`: `_midi.Listen()`, then drain `HasEvents()/PopEvent()`.
- **Lower-zone MPE channel layout**: Channel 1 (`ch = 0`) carries global CCs, global pitch bend, and standard chromatic notes. Channels 2–16 (`ch = 1..15`) act as MPE member channels with per-voice pitch bend, pressure, and Y-axis slide (CC 74). Global parameter CCs 70–73 and 75–79 still work on all channels.

## 2. Implemented messages

### 2.1 Notes and voice allocation

- `NoteOn` (velocity 0 treated as `NoteOff`) and `NoteOff` play **chromatic pitches** (`440 * 2^((n - 69)/12)` Hz), bypassing the pad scale.
- **Octave shift**: `P00`/`P02` octave shifts apply to incoming MIDI notes at note-on time (captured per note, matching pad behaviour).
- **Poly mode**: 7-voice dynamic allocator (`_alloc_midi_voice`). Reuses the voice on the same `(channel, note)` or the same MPE member channel (`ch > 0`), then picks an inactive untouched voice round-robin, then steals the oldest released voice, then steals the oldest held voice.
- **Mono mode**: Last-note-priority stack shared with the touch pads (`_mono_stack`), with legato pitch glide in Bow and Pluck + Bow modes.
- **Arp and Latch**: Chromatic MIDI notes and velocities pass through `Latch` and `Arp` alongside pad notes (pad keys are tagged with bit 7 `0x80`, MIDI notes use `0x00..0x7F`). In Arp mode, `S34` (Notes randomization) applies octave ±1 jumps to chromatic MIDI notes without snapping them to the pad scale.
- **Scale changes**: Changing the pad scale (`SetScaleIndex`) leaves active MIDI voices at their chromatic pitches.

### 2.2 Expressive performance and MPE

| Message | Channel | Target |
|---|---|---|
| `PitchBend` | Ch 1 | Global pitch bend (±2 st default, applies to all voices including pads) |
| `PitchBend` | Ch 2–16 | Per-voice MPE pitch bend (±48 st default, combines with Ch 1 global bend) |
| `ChannelPressure` | Ch 1 | Bow pressure (Modes 1–2) or aftertouch vibrato (Mode 0) on held Ch 1 voices |
| `ChannelPressure` | Ch 2–16 | Per-voice MPE Z pressure → bow pressure (Modes 1–2) or aftertouch vibrato (Mode 0) |
| `PolyphonicKeyPressure` | Any | Per-note pressure on matching `(channel, note)` voice |
| CC 74 | Ch 2–16 | Per-voice MPE Y slide → Brightness offset (`±0.45` around S30) |
| CC 1 / CC 2 / CC 11 | Ch 1 | Global Bow Pressure (for Touché, breath controller, slider, or mod wheel) |
| CC 80 | Ch 1 | Global Palm-Mute / Dampen (mirrors pad P01, takes `max(P01, CC 80)`) |
| CC 64 | Any | Sustain Pedal (holds MIDI notes in Poly, Mono, and Arp until released) |
| RPN 0 (CC 101=0, CC 100=0, CC 6) | Ch 1 / Ch 2–16 | Sets global (Ch 1, 1–48 st) or MPE member (Ch 2–16, 1–96 st) pitch bend range |

- **Bow mode pressure priority**: A MIDI note in Bow mode (Mode 2) starts bowing from `NoteOn` velocity so standard keyboards work immediately. Once `ChannelPressure` or `PolyphonicKeyPressure` arrives for that voice, or once CC 1/2/11 moves on Ch 1, continuous pressure controls the bow (so dropping pressure to 0 lifts the bow off the string). When CC 1/2/11 is active, it also bows held touch pads (`max(pad_bow, midi_bow)`).
- **Pluck + Bow mode (Mode 1)**: `NoteOn` plucks the string. Continuous Z pressure or CC 1/2/11 swells the bow immediately. Plain keyboards without pressure swell into a bow after holding for ~20 ms.
- **Pluck mode (Mode 0)**: `NoteOn` velocity sets pluck strength. `NoteOff` lets strings decay naturally. Z pressure or CC 1/2/11 drives immediate aftertouch vibrato without the capacitive pad's 250 ms landing lockout.

### 2.3 Control Change (value `v/127` → 0..1)

| CC | Channel | Target | Persists? |
|---|---|---|---|
| 70 | Any | `SetBrightness` + `_brightness_value.Set` | ✅ until S30 is moved (> 0.02) |
| 71 | Any | `SetTransp` (pitch, ±12 st) + `_transp_value.Set` | ✅ until S31 is moved |
| 72 | Any | `SetStructure` (timbre) + `_structure_value.Set` | ✅ until S32 is moved |
| 73 | Any | `SetPattern` (density) + `_pattern_value.Set` | ✅ until S33 is moved without TO |
| 74 | Ch 1 | `SetHumanNoteChance` + `_note_chance_value.Set` | ✅ until S34 is moved |
| 74 | Ch 2–16 | `MidiChannelSlide` (MPE Y → per-voice Brightness offset) | per-channel |
| 75 | Any | `SetHumanStringChance` + `_human_string_value.Set` | ✅ until S35 is moved without TO |
| 76 | Any | `SetDamping` + `_damping_value.Set` | ✅ until S37 is moved |
| 77 | Any | `SetReverbMix` + `_verb_value.Set` | ✅ until TO + S35 is moved |
| 78 | Any | `SetPatternShift` + `_shift_value.Set` | ✅ until TO + S33 is moved |
| 79 | Any | `SetDrive` + `_drive_value.Set` | ✅ until S36 is moved without TO |
| 1 / 2 / 11 | Ch 1 | `SetMidiBowCC` (Global Bow Pressure) | until Reset / CC 121 |
| 64 | Any | `SetMidiSustain` (Sustain Pedal, `>= 64` down) | while held |
| 80 | Ch 1 | `SetMidiDampenCC` (Palm-Mute / Dampen) | live |

Every parameter CC (70–79) stores its value via `MValue::Set` (soft takeover, [ui.md §5](ui.md#5-soft-takeover--mvalue-uimvalueh)): the CC value holds until the knob (on the matching layer) moves more than 0.02 from where it was when the CC arrived. Knob positions are not changed or reported back, so the first knob movement may jump from the CC value to the knob position.

### 2.4 Channel Mode and System Real-Time

- `ChannelMode::AllNotesOff` (CC 123) and `AllSoundOff` (CC 120) → `String::Reset()`.
- `ChannelMode::ResetAllControllers` (CC 121) → `String::ResetMidiControllers()` (resets pitch bends, MPE Y offsets, bow CC, dampen CC, and sustain pedal).
- `SystemRealTime::TimingClock` (0xF8) → `String::PushExternalClockPulse()` (see §3).
- Start (0xFA) / Continue (0xFB) / Stop (0xFC), Song Position, Program Change, and SysEx are ignored.

## 3. External clock sync

- **Engaged explicitly with TO + P03** (toggle; LED 4 quick blinks = external, 1 long blink = internal). Not persisted; boots in internal mode. Engine API: `String::SetExternalClock/ToggleExternalClock/IsExternalClock`.
- Each `TimingClock` message calls `String::PushExternalClockPulse()` (increments a counter owned by the main loop). The audio callback consumes at most one pulse per 1 ms block and calls `SynClock::tick(true)`, so pulses arriving together in one UI poll are queued rather than merged. Pulses received while internal are discarded.
- `bleeptools::SynClock` (from Spotykach MK II) with `ppqn_in = 24`, `ppqn_out = 48`: interpolates between pulses and corrects the tempo on every pulse. Details: [core-dsp.md §5.2](core-dsp.md#52-synclock-and-_process_clock).
- The arp starts on the first pulse after the arp is switched on (or after enabling sync). If no pulse arrives for 1 s, the clock re-arms and the pattern restarts on the next pulse, so stopping and restarting the DAW realigns the arp.
- While external, tap tempo and TO + P00/P02 only change the stored internal BPM; it applies after switching back to internal.
- MIDI Start/Stop/Continue and Song Position are still ignored; sync follows clock pulses only.
