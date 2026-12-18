# This is TouchString

Polyphonic physical modeling string synthesizer for the Synthux Touch synthesizer and Daisy Seed.

## Controls

<img src="touch.jpeg" width="300"/>

### Pads
- **P00** - Keyboard Octave Down (steps down up to -2 octaves) | Tap both P00 + P02 to reset to unison (0)
- **P01** - String Dampen / Palm-Mute Choke (squeeze to damp ringing strings, tap to mute)
- **P02** - Keyboard Octave Up (steps up up to +2 octaves) | Tap both P00 + P02 to reset to unison (0)
- **P03...P09** - Note pads (strings 1 to 7)
- **P10 (TO)** - Tap tempo & Modifier:
  - **Tap P10** in rhythm to set arpeggiator tempo (40–240 BPM)
  - Hold P10 + P00 - Tempo down (−10 BPM)
  - Hold P10 + P02 - Tempo up (+10 BPM)
  - Hold P10 + P03 - Toggle external MIDI clock sync (4 quick blinks = External, 1 long blink = Internal)
  - Hold P10 + P04 - Toggle MPE (4 quick blinks = On, 1 long blink = Off)
  - Hold P10 + S33 - Pattern Shift
  - Hold P10 + S35 - Reverb Mix
  - Hold P10 + S36 - External Audio Input Volume
- **P11 (CH)** - Modifier | Hold for scale and voice mode selection:
  - P11 + P00 - Previous scale (cycles through all 7 scales)
  - P11 + P02 - Next scale (cycles through all 7 scales)
  - P11 + P03...P09 - Direct scale select (P03: Amara, P04: Oxalis, P05: Pigmy, P06: Major, P07: Natural Minor, P08: Minor Pentatonic, P09: Major Pentatonic)
  - P11 + P01 - Poly / Mono toggle (LED double-blink = Mono, single blink = Poly)
- **P10 + P11 (TO + CH)** - Hold both together for ~0.5s to recalibrate touch pad baselines (3 rapid blinks)

### Knobs (clockwise)
- S30 **Brightness** | Exciter filter cutoff & string brightness
- S31 **Pitch** | Global tuning across ±1 octave (center = unison)
- S32 **Timbre** | String structure / harmonic content
- S33 **Density** | Arpeggiator pattern density (Hold TO: Pattern Shift)
- S34 **Notes** | Arpeggiator pitch randomization (chance of octave jumps & random scale notes)
- S35 **String** | Per-note acoustic timbre variation (randomizes brightness, structure, damping) | Hold TO: Reverb Mix

### Faders
- S36 (left) **Drive / Volume** | Pull down to soften plucks and fade to quiet mute; push up for warm overdrive (Hold TO: External Input Gain)
- S37 (right) **Damp** | String sustain decay time

### Switches
- **Left Switch — Exciter Mode**
  - **Up**: Pluck (velocity-sensitive, soft tap to snappy strike)
  - **Center**: Pluck + Bow on hold (squeeze pad to swell into singing bowed sustain)
  - **Down**: Bow (continuous violin-like bowing & scratch sensitivity)

- **Right Switch — Arpeggiator**
  - **Up**: Latched (hands-free arpeggio loop)
  - **Center**: Momentary (arpeggiates while holding pads)
  - **Down**: Off

### Polyphony & Expression
- **Poly / Mono Modes**: Toggle with P11 + P01. In Poly mode, all 7 strings run in stereo. In Mono mode, notes have last-note priority with centered stereo panning and smooth portamento.
- **Pluck + Bow Arpeggiator**: In Mode 1 (Left Switch center), holding a chord lets you bow a singing background chord while the arpeggiator plucks through the notes over top.
- **Bowed Arpeggiator**: In Bow mode (Left Switch down), the arpeggiator plays smooth bowed notes in sequence (stereo *bariolage* in Poly mode, singing legato in Mono mode).
- **Keyboard Octaves & Bass Drones**: Tapping P00 or P02 shifts the keyboard for new notes without interrupting currently held notes. You can hold a low bass drone with one hand, shift octaves, and pluck high melodies over it.
- **String Dampen (P01)**: Squeeze P01 for acoustic palm-muting across all strings, or tap it to silence resonance.
- **Velocity Sensitivity**: Responsive touch tracking from whisper-quiet soft plucks to bright, punchy fortissimo.
- **Aftertouch**: In Pluck mode, gently rocking a held pad adds subtle acoustic finger vibrato. In Bow mode, pad pressure modulates bow friction and timbre.

### Scales
Hold **P11 (CH)** and tap a note pad to jump directly to any scale, or use **P00 / P02** to cycle:
- **P03 — Amara**: Celtic minor handpan tuning (`C3, G3, Bb3, C4, D4, Eb4, G4`)
- **P04 — Oxalis**: Folk major handpan tuning (`C3, E3, F3, G3, A3, C4, F4`)
- **P05 — Pigmy**: Dorian Pygmy minor tuning (`C3, D3, Eb3, G3, Bb3, C4, Eb4`)
- **P06 — Major**: Diatonic Major (`C3, D3, E3, F3, G3, A3, C4`)
- **P07 — Natural Minor**: Diatonic Minor (`C3, D3, Eb3, F3, G3, Ab3, C4`)
- **P08 — Minor Pentatonic**: Blues & folk (`C3, Eb3, F3, G3, Bb3, C4, Eb4`)
- **P09 — Major Pentatonic**: Bright & sweet (`C3, D3, E3, G3, A3, C4, D4`)

### LED Indicator
The onboard LED provides rich visual feedback:
- **Visual Tempo Pulse**: When arpeggiator is active:
  - *Momentary Arp*: Pulses ON in rhythm with each quarter-note beat.
  - *Latched Arp*: Solid ON, dipping OFF briefly with each quarter-note beat.
- **Scale Confirmation**: Blinks $N$ times corresponding to scale 1 through 7 (Amara = 1 blink, ..., Major Pentatonic = 7 blinks).
- **Octave Shift**:
  - *Unison (0)*: 1 solid medium confirmation blink
  - *+1 / +2 Octaves*: 2 or 3 quick crisp blinks
  - *-1 / -2 Octaves*: 1 or 2 slow pulses
- **Voice Mode**: Double blink = Mono, single long blink = Poly.
- **Tap Tempo**: Flashes instantly on valid taps to confirm tempo sync.
- **Clock Source**: 4 quick blinks = external MIDI clock sync on, 1 long blink = back to internal clock.
- **MPE**: 4 quick blinks = on, 1 long blink = off.
- **Recalibration**: 3 rapid blinks confirm capacitive sensor baseline reset.

### MIDI
TouchString appears as a USB MIDI device when connected via the Daisy Seed's USB port. It listens on all MIDI channels.

- **Notes**: Play chromatic notes with velocity on any channel, alongside the pads. The scale does not affect them, the octave pads (P00 / P02) and Pitch do.
- **Strings**: MIDI notes share the 7 strings with the pads and use free strings first. Mono mode, the arpeggiator and latch work as on the pads.
- **Bow**: In the two bow modes, velocity sets the bow pressure for as long as the key is held.
- **Notes knob (S34)**: Adds only octave jumps to MIDI notes, no random scale notes.
- **Pitch bend**: ±2 semitones for all strings, pads included.
- **Aftertouch** (channel or per note): Adds bow pressure in the bow modes, vibrato in Pluck mode.

| CC | Control |
|---|---|
| 1, 2, 11 | Bow pressure for held notes and pads, vibrato for MIDI notes in Pluck mode |
| 64 | Sustain pedal for MIDI notes |
| 70 | S30 **Brightness** |
| 71 | S31 **Pitch** |
| 72 | S32 **Timbre** |
| 73 | S33 **Density** |
| 74 | S34 **Notes** (with MPE on: only on channel 1) |
| 75 | S35 **String** |
| 76 | S37 **Damp** |
| 77 | **Reverb Mix** (TO + S35) |
| 78 | **Pattern Shift** (TO + S33) |
| 79 | S36 **Drive / Volume** |
| 80 | Dampen, like squeezing P01 |
| 121 | Reset bend, pressure, slide, dampen and sustain |
| 120, 123 | All Notes Off (stops bowed strings and clears the arpeggiator) |

#### MPE
MPE is off at startup, so every channel plays chords. Switch it on with P10 + P04, or let the controller do it with the MPE setup message. Switching stops all notes.

- **Note channels (2 to 16)**: Each note has its own bend (±48 semitones), pressure (bow or vibrato) and slide (CC 74, brightness).
- **Master channel (1)**: Pitch bend, CC 1, 2, 11 and CC 80 affect all notes.
- **Bend range**: Set the controller to ±48 semitones, or let it send its range (RPN 0).
- **Zone**: Only the lower zone is supported (master channel 1).

- **Soft Takeover**: A value set via MIDI CC is kept until the corresponding knob or fader is moved; from then on the physical control takes over again.
- **MIDI Clock Sync**: Hold P10 + P03 to toggle external MIDI clock sync. When on, the arpeggiator follows incoming MIDI clock and starts on the next clock pulse; if the clock stops for more than a second, the pattern restarts with the next pulse.

## Project Structure
```
TouchString/
├── TouchString.cpp      # Main application entry point
├── Makefile             # Build configuration
|-- common               # Configuration and utilities
├── string/              # Instrument core
├── touch/               # Simple Touch wrapper (pads, knobs, switches)
├── ui/                  # UI connecting instrument core with touch wrapper
└── lib/                 # Libraries
    ├── libDaisy/        # Daisy hardware abstraction
    └── DaisySP/         # DSP library
```

## Project Setup
```shell
$ git clone --recurse-submodules https://github.com/Synthux-Academy/TouchString.git
$ make libs -j8
$ make clean; make -j8
```

## Configuration
Edit [config.h](https://github.com/Synthux-Academy/TouchString/blob/main/common/config.h) to customize the instrument.
