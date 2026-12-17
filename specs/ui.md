# UI Spec — `ui/`

`synthux::StringUI` ([ui/string_ui.h](../ui/string_ui.h), [ui/string_ui.cpp](../ui/string_ui.cpp)) maps the Simple Touch controls (via `Touch`, see [hardware.md](hardware.md)) onto `String` setters (see [core-dsp.md](core-dsp.md)) and drives the Seed's onboard LED. It runs entirely in the **main loop**; one call to `StringUI::Process` = one **tick** ≈ 4 ms (`System::Delay(4)`) + I2C read time. All timing constants below are in ticks.

User-facing description of controls: [README.md](../README.md#controls). This spec is the code-level truth; where they differ, see §8.

## 1. `Process()` order (one tick)

1. `_process_midi()` (only if `USB_MIDI`) — [midi.md](midi.md)
2. `_touch.Process()` → MPR121 read → may fire `_on_pad_touch` / `_on_pad_release` callbacks synchronously
3. Latch modifier flags: `_is_to_touched = P10`, `_is_ch_touched = P11` (⚠️ updated *after* step 2, so callbacks see the previous tick's modifier state)
4. Recalibration gesture (§3)
5. First tick only: seed `_drive_value`, `_pattern_value`, `_human_string_value` with `SetTracking(knob)` and push to engine
6. Switches → exciter mode and arp mode (§2.3)
7. If arp just switched on: `NoteOn` for every currently held note pad (velocity = `Velocity(pad)`)
8. P01 dampen (§4)
9. Note-pad pressure routing (§4) — skipped entirely while CH (P11) is held
10. Knobs / faders (§2.2)
11. Beat pulse + LED (§6)

## 2. Control map

### 2.1 Pads (MPR121 electrode index = pad number)

| Pad | Plain | + TO (P10) held | + CH (P11) held | Release |
|---|---|---|---|---|
| P00 | Octave −1 (min −2); if P02 held → octave reset to 0 | `SlowDown()` (−10 BPM, min 40), blink(1,8,0) | Previous scale | — |
| P01 | Dampen/palm-mute (continuous, §4) | — | Toggle poly/mono | `SetDampenPad(false)` |
| P02 | Octave +1 (max +2); if P00 held → reset | `SpeedUp()` (+10 BPM, max 240), blink(1,8,0) | Next scale | — |
| P03 | `NoteOn(0, vel)` | Toggle external MIDI clock sync (`ToggleExternalClock`); this touch is not a note until released (`_gesture_pads`) | Select scale 0 | `NoteOff(0)` (skipped after the sync gesture) |
| P04–P09 | `NoteOn(pad−3, vel)` — vel = `Pressure()` in Bow mode, else `Velocity()` | P04: toggle MPE (`SetMpe`), not a note, like P03. P05–P09: same as plain | Select scale `pad−3` directly | `NoteOff(pad−3)` |
| P10 (TO) | Tap tempo: interval 250–1500 ms → `SetBpm(60000/interval)` (40–240 BPM), blink(1,12,0) | modifier | — | — |
| P11 (CH) | Modifier only | — | — | — |
| P10+P11 | Hold > 120 ticks (~0.5 s) → `Pads::Recalibrate()`, blink(3,8,8); latched until one is released | | | |

Octave multipliers: `{-2:0.25, -1:0.5, 0:1, +1:2, +2:4}` → `String::SetCurrentOctaveMult` (applies to subsequently played notes only).

### 2.2 Knobs & faders

| Control | ADC | Plain | + TO held (soft takeover) |
|---|---|---|---|
| S30 knob | A0 | `SetBrightness` | — |
| S31 knob | A1 | `SetTransp` (±12 semitones, 25 steps) | — |
| S32 knob | A2 | `SetStructure` (timbre) | — |
| S33 knob | A3 | `SetPattern` (density 1..16 onsets) via `_pattern_value` | `SetPatternShift` via `_shift_value` |
| S34 knob | A4 | `SetHumanNoteChance` | — |
| S35 knob | A5 | `SetHumanStringChance` via `_human_string_value` | `SetReverbMix` via `_verb_value` |
| S36 fader (left) | A6 | `SetDrive` (volume/soft/drive) via `_drive_value` | `SetInputVolume` via `_in_vol_value` |
| S37 fader (right) | A7 | `SetDamping` | — |

Every knob goes through an `MValue` (§5). Single-layer knobs (S30, S31, S32, S34, S37) use an always-active `MValue`, so they behave like plain knobs but a MIDI CC value persists until the knob is physically moved.

### 2.3 Switches (`Switch3`: `POS_UP` / `POS_CENTER` / `POS_DOWN`)

| Physical | Code | UP | CENTER | DOWN |
|---|---|---|---|---|
| Left — exciter | `switches().B()` (D9/D8) | 0 Pluck | 1 Pluck + Bow on hold | 2 Bow |
| Right — arp | `switches().A()` (D7/D6) | Arp on, latched | Arp on, momentary | Arp off |

Every tick: `SetExciterMode(mode)`, `SetLatch(pos == UP)`, `SetArpOn(pos != DOWN)` (engine only reacts to changes, except `SetLatch` which `Reset()`s while the arp is idle).

## 3. Modifier & gesture state

| Field | Meaning |
|---|---|
| `_is_to_touched`, `_is_ch_touched` | Modifier pads held (previous tick when read in callbacks) |
| `_hold_ticks[7]` | Ticks each note pad has been held (Pluck+Bow onset delay) |
| `_octave_shift` | −2..+2 |
| `_scale_index` | 0..`ScalesCount()−1` (mirrors engine) |
| `_exciter_mode` | 0/1/2 |
| `_was_arp_on` | Edge detect for step 7 |
| `_last_to_touch_time` | ms timestamp of last P10 touch (tap tempo) |
| `_recal_counter`, `_recal_latched` | Recalibration gesture |
| `_gesture_pads` | Bit per note pad held as part of TO + P03 or TO + P04; `_is_note_pad_touched()` reports false for it, so it's excluded from pressure routing and arp re-trigger. Cleared on release, or whenever the pad isn't touched (e.g. after recalibration) |

## 4. Pressure routing (step 8–9)

**P01 dampen**: if P01 touched and CH not held → `SetDampenPad(true, Pressure(1))` each tick, else `SetDampenPad(false, 0)`.

**Note pads** (only when CH not held). For each voice `i` (pad `i+3`), `press = touched ? Pressure(pad) : 0`:

1. `SetPadPressure(i, press)` always (feeds arp dynamics + voice aftertouch).
2. Compute bow amount `bow_p`:
   - Mode 2 (Bow): `press` if arp off, else 0 (arp sets bow itself).
   - Mode 1 (Pluck+Bow): if held > 5 ticks (~20 ms) and `press > 0.08`: `clamp((press−0.08)/0.92 · 0.70, 0, 0.85)`, else 0.
   - Mode 0: 0.
   - Modes 1 and 2, touched pads: at least `MidiBow()` (CC 1/2/11).
3. **Poly**: skipped for voices playing a MIDI note (`IsVoiceMidi(i)`). If arp off **or** mode 1 → `SetVoicePressure(i, bow_p)`, `SetVoiceSustain(i, bow_p > 0.001)`. In mode 0 also `SetVoiceAftertouch(i, press)`.
   - Consequence: in Pluck+Bow with arp on, voices whose pads are not physically held get bow forced to 0 every tick, so only fingers on pads sustain a bowed chord under the arp.
4. **Mono**: only the pad at `ActiveMonoPad()` (top of mono stack) drives voice 0: pressure/sustain as above; aftertouch only in mode 0. Skipped while voice 0 plays a MIDI note.

Afterwards `ProcessMidiVoices()` bows the held MIDI notes, also while CH is held.

## 5. Soft takeover — `MValue` ([ui/mvalue.h](../ui/mvalue.h))

Used where one physical control has two layers (plain / +TO). Each layer has its own `MValue`; `Process(knob, active)` is called for both every tick with complementary `active` flags.

- `Process(v, active)`: inactive → returns stored value. On becoming active, remembers `init = v`; it starts following only after `|v − init| ≥ 0.02` (threshold `kTreshold`), then tracks until deactivated.
- `SetTracking(v)`: start already tracking (used at first tick so base layers match knob positions on boot).
- `Set(v)`: store a value without tracking (used by MIDI CC so the knob must move before overriding).

Single-layer (always active): S30 `_brightness_value`, S31 `_transp_value`, S32 `_structure_value`, S34 `_note_chance_value`, S37 `_damping_value`.

Pairs: S33 `_pattern_value`/`_shift_value`, S35 `_human_string_value`/`_verb_value`, S36 `_drive_value`/`_in_vol_value`. Boot values of the TO layers: shift 0, reverb 0, input volume 0.

## 6. LED

Single LED (`hw.SetLed`). Priority:
1. Active blink pattern (`_trigger_blink_pattern(count, on_ticks, off_ticks)`)
2. Latched arp: ON, dips OFF for 6 ticks on each beat
3. Momentary arp: OFF, pulses ON for 6 ticks on each beat
4. Off

Beat = `String::CheckBeatPulse()` (every quarter note from the clock, and on tap tempo). With `off_ticks = 0` each pulse is a single on-phase.

| Event | count, on, off (ticks) |
|---|---|
| Scale select (index n) | n+1, 7, 7 |
| Octave 0 / +1 / +2 | 1,35,0 / 2,6,6 / 3,6,6 |
| Octave −1 / −2 | 1,16,12 / 2,16,12 |
| Mono / Poly | 2,10,10 / 1,28,0 |
| Tempo up/down | 1,8,0 |
| Valid tap | 1,12,0 |
| External sync on / off, MPE on / off | 4,5,5 / 1,50,0 |
| Recalibrate | 3,8,8 |

A new pattern replaces the running one.

## 7. Recipes

- **New pad gesture**: add a branch in `_on_pad_touch` (and `_on_pad_release` if needed). Remember callbacks see last tick's modifier flags; query `_touch.pads().IsTouched(n)` for the current state.
- **New shifted knob layer**: add an `MValue` member pair, call both `Process` with complementary `active` each tick, and `SetTracking` the base one on first run.
- **New LED feedback**: call `_trigger_blink_pattern`; keep patterns distinguishable from existing ones (§6).
- **New engine parameter**: add setter in `String` (normalised 0..1), feed it through an `MValue` in `Process` step 10 (`SetTracking` on first run); if adding a MIDI CC, call that `MValue`'s `Set(v)` in `_process_midi` ([midi.md](midi.md)).

## 8. Known issues / discrepancies

- Pressing TO (P10) as a modifier also counts as a tap; two TO presses 250–1500 ms apart change the tempo.
- Modifier flags lag one tick behind pad callbacks; pressing TO/CH and a target pad in the same ~4 ms tick is treated as unmodified.
- `Knobs` are initialised with `hw.AudioCallbackRate()` (1 kHz) but processed at ~250 Hz, so the `AnalogControl` slew is ~4× slower than its nominal 2 ms (harmless, but wrong if you rely on it).
- `kNotesCount = 8` in `StringUI` is unused.
