# MIDI Spec

MIDI is **USB-device, input-only**. Code: `StringUI::_process_midi()` in [ui/string_ui.cpp](../ui/string_ui.cpp); clock handling in [string/synclock.cpp](../string/synclock.cpp).

## 1. Enablement

- [common/config.h](../common/config.h): `#if !DEBUG → #define USB_MIDI`. A `DEBUG=1` build has **no MIDI** (the USB port is used for serial logging instead).
- `StringUI` member `daisy::MidiUsbHandler _midi`, initialised with a default `MidiUsbHandler::Config` in `StringUI::Init` (internal USB FS, Seed micro-USB).
- No UART/TRS MIDI is initialised. No MIDI output.
- Polled once per UI tick (~4 ms) at the start of `StringUI::Process`: `_midi.Listen()`, then drain `HasEvents()/PopEvent()`.
- **No channel filtering** — messages on all 16 channels are accepted.

## 2. Implemented messages

### 2.1 Control Change (value `v/127` → 0..1)

| CC | Target | Persists? |
|---|---|---|
| 1, 2, 11, 80 | Bow pressure, dampen (§2.4) | until CC 121 |
| 6, 98–101 | RPN 0 and 6 (§2.4). An NRPN cancels the selection | — |
| 64 | `SetMidiSustain` (§2.3) | until pedal up or CC 121 |
| 70 | `SetBrightness` + `_brightness_value.Set` | ✅ until S30 is moved (> 0.02) |
| 71 | `SetTransp` (pitch, ±12 st) + `_transp_value.Set` | ✅ until S31 is moved |
| 72 | `SetStructure` (timbre) + `_structure_value.Set` | ✅ until S32 is moved |
| 73 | `SetPattern` (density) + `_pattern_value.Set` | ✅ until S33 is moved without TO |
| 74 (zone channel 0) | `SetHumanNoteChance` + `_note_chance_value.Set` | ✅ until S34 is moved |
| 75 | `SetHumanStringChance` + `_human_string_value.Set` | ✅ until S35 is moved without TO |
| 76 | `SetDamping` + `_damping_value.Set` | ✅ until S37 is moved |
| 77 | `SetReverbMix` + `_verb_value.Set` | ✅ until TO + S35 is moved |
| 78 | `SetPatternShift` + `_shift_value.Set` | ✅ until TO + S33 is moved |
| 79 | `SetDrive` + `_drive_value.Set` | ✅ until S36 is moved without TO |
| 121 | `ResetMidiControllers()` | — |
| 120, 123 | `String::AllNotesOff()` (All Sound Off, All Notes Off). libDaisy delivers CC 120–127 as `ChannelMode` events, not `ControlChange` | — |

Every CC with a knob counterpart stores its value via `MValue::Set` (soft takeover, [ui.md §5](ui.md#5-soft-takeover--mvalue-uimvalueh)): the CC value holds until the knob (on the matching layer) moves more than 0.02 from where it was when the CC arrived; from then on the knob controls the parameter again. Knob positions are not changed or reported back, so the first knob movement may jump from the CC value to the knob position.

### 2.2 System Real-Time
- `TimingClock` (0xF8) → `String::PushExternalClockPulse()` (see §3).
- Start (0xFA) / Continue (0xFB) / Stop (0xFC) and Song Position are ignored.

### 2.3 Notes

`NoteOn`/`NoteOff` → `String::MidiNoteOn/MidiNoteOff(channel, note, velocity)`. libDaisy already turns velocity 0 into `NoteOff`.

- **Pitch**: `440 · 2^((key − 69)/12)`. `key` is the note plus the P00/P02 octave shift at note-on, kept inside 0..127 by leaving out octaves that don't fit. The pad scale is ignored, and a scale change leaves MIDI voices alone. S31/CC 71 transposes them like the pads.
- **No hanging notes**: `_midi_key[channel][note]` remembers which key each note started, so the octave shift can change while it is held. `_midi_key_count[key]` counts the notes holding a key, so the same pitch on two channels sounds until both are released.
- **Voices**: see [core-dsp.md §4.2](core-dsp.md#42-poly-vs-mono-setmono-toggled-from-ui). Pads and MIDI share voices, the mono stack, the latch and the arp.
- **Bow modes**: `ProcessMidiVoices()` bows held MIDI notes every UI tick with `velocity · (0.25 + 0.75·soft_scale)`. Pluck + Bow starts 5 ticks (~20 ms) after the pluck, at ×0.65.
- **Arp**: S34 adds octave jumps only (`_humanized_midi_freq`). In Pluck + Bow, MIDI steps keep their bow until the next step.
- **Sustain (CC 64, ≥ 64 = down)**: from any channel, for MIDI notes only. While down, `MidiNoteOff` only updates the bookkeeping. Pedal up releases every key with a count of 0. `Reset()` does not change the pedal. CC 121 releases it.
- Switching the arp or poly/mono drops held MIDI notes. Press the keys again.

### 2.4 MPE and expression

MPE (lower zone only) is off at startup and not persisted. `String::SetMpe` is called by TO + P04 and by the MPE setup message (RPN 6 on channel 1, data entry = number of note channels, 0 = off). It stops all notes, resets the controllers and restores the bend ranges. All of channels 2–16 become note channels, whatever number the message gives.

**Zone channel**: `MidiZoneChannel(channel)` is 0 with MPE off, so every message applies to all notes. With MPE on it is the channel index, where 0 is the master and 1..15 carry one note each.

| Message | Zone channel 0 | Zone channels 1..15 (MPE) |
|---|---|---|
| Pitch bend | All voices, pads too. ±2 st | Held notes of that channel, on top of the master bend. ±48 st |
| Channel pressure | Notes on zone channel 0 | Notes of that channel |
| Poly pressure | That note | That note |
| CC 74 | S34 (Notes) | Slide: brightness offset up to ±0.45 around S30 |
| CC 1, 2, 11 | `SetMidiBow`: held MIDI notes and touched pads | Ignored |
| CC 80 | `SetMidiDampen`: the stronger of P01 and CC 80 counts | Ignored |
| RPN 0 (CC 101, 100, 6) | Master bend range, up to 96 st | Range for all note channels |

- **Pressure** (`ProcessMidiVoices`, once per UI tick): bows in the bow modes, vibrato in Pluck mode (`Vox::SetMidiAftertouch`, at most ~+23 cents, without the pads' landing lockout).
  - A note starts with its velocity as pressure. MPE pressure and CC 1/2/11 then replace it, so 0 lifts the bow. Keyboard aftertouch with MPE off only adds to it.
  - CC 1/2/11 take over only after a value above 0, because hosts often send a 0 at startup.
- **Bend** is a ratio in `Vox::_bend_mult`. `Vox::Process` slews towards it and retunes every 16 samples, like a glide.
- **Released notes** keep their own bend and slide (`_voice_bend`, `_voice_slide`), because the controller may already use the channel for a new note. Bend and slide sent before a note-on apply from its start.
- **Same pitch on two channels**: two strings with MPE in poly, one otherwise. Mono and the arp hold each pitch once and use the channel that played it last.
- **Arp**: steps use the note's velocity, bend and slide at that moment. Note pressure has no effect, CC 1/2/11 do.
- CC 121 resets bend, pressure, slide, bow, dampen and sustain on all channels. `Reset()` leaves them alone.

### 2.5 Not handled
Upper zone, program change, SysEx.

## 3. External clock sync

- **Engaged explicitly with TO + P03** (toggle; LED 4 quick blinks = external, 1 long blink = internal). Not persisted; boots in internal mode. Engine API: `String::SetExternalClock/ToggleExternalClock/IsExternalClock`.
- Each `TimingClock` message calls `String::PushExternalClockPulse()` (increments a counter owned by the main loop). The audio callback consumes at most one pulse per 1 ms block and calls `SynClock::tick(true)`, so pulses arriving together in one UI poll are queued rather than merged. Pulses received while internal are discarded.
- `bleeptools::SynClock` (from Spotykach MK II) with `ppqn_in = 24`, `ppqn_out = 48`: interpolates between pulses and corrects the tempo on every pulse. Details: [core-dsp.md §5.2](core-dsp.md#52-synclock-and-_process_clock).
- The arp starts on the first pulse after the arp is switched on (or after enabling sync). If no pulse arrives for 1 s, the clock re-arms and the pattern restarts on the next pulse, so stopping and restarting the DAW realigns the arp.
- While external, tap tempo and TO + P00/P02 only change the stored internal BPM; it applies after switching back to internal.
- MIDI Start/Stop/Continue and Song Position are still ignored; sync follows clock pulses only.
