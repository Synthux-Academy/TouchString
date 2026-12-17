// SYNTHUX ACADEMY .........................................
// ARPEGGIATED STRING ......................................
#pragma once
#include <array>
#include <random>
#include <algorithm>

#include <daisysp.h>

#include "nocopy.h"
#include "config.h"

#include "synclock.h"
#include "trigger.h"
#include "cpattern.h"
#include "arp.h"
#include "scale.h"
#include "vox.h"
#include "xfade.h"
#include "latch.h"

namespace synthux {

class String {
public:
  static constexpr uint8_t kNotesCount = 16; // arp and latch capacity
  static constexpr uint8_t kVoicesCount = 7;

  String();
  ~String() {}

  void Init(const float sample_rate, const float buffer_size);

  // Clock control. These are called from the main loop and only record
  // requests; the clock itself is driven from the audio callback (_process_clock).
  void SetBpm(const float bpm);
  bool CheckBeatPulse() {
    bool p = _beat_pulse;
    _beat_pulse = false;
    return p;
  }
  void SpeedUp() { _bpm = std::min(_bpm + kBpmStep, kBpmMax); }
  void SlowDown() { _bpm = std::max(_bpm - kBpmStep, kBpmMin); }

  // External (MIDI) clock sync: explicit on/off, pulses counted per received clock message.
  void SetExternalClock(const bool on) { _is_ext_clock = on; }
  void ToggleExternalClock() { _is_ext_clock = !_is_ext_clock; }
  bool IsExternalClock() const { return _is_ext_clock; }
  void PushExternalClockPulse() { _ext_pulses_received = _ext_pulses_received + 1; }

  void SetArpOn(const bool value) {
    if (_is_arp_on != value) {
      Reset();
    }
    _is_arp_on = value;
  }

  bool IsLatched() { return _latch.on(); }
  void SetLatch(const bool new_latch);

  bool IsMono() const { return _is_mono; }
  void SetMono(const bool mono);
  void ToggleMono() { SetMono(!_is_mono); }
  // -1 if no note is held or a MIDI note has priority
  int8_t ActiveMonoPad() const {
    if (_mono_stack_size == 0) return -1;
    const uint8_t key = _mono_stack[_mono_stack_size - 1];
    return _is_midi_key(key) ? -1 : static_cast<int8_t>(key & ~kPadKey);
  }

  void NoteOn(const uint8_t note_num, const float velocity = 1.f);
  void NoteOff(const uint8_t note_num);

  // Chromatic MIDI notes, channel is 0..15. With MPE off all channels are treated as one.
  void MidiNoteOn(const uint8_t channel, const uint8_t note, const uint8_t velocity);
  void MidiNoteOff(const uint8_t channel, const uint8_t note);
  void SetMidiSustain(const bool down);

  // MPE lower zone: channel 0 is the master, 1..15 carry one note each.
  void SetMpe(const bool on);
  bool IsMpe() const { return _is_mpe; }
  // The channel a message applies to: 0 = all notes
  uint8_t MidiZoneChannel(const uint8_t channel) const { return _is_mpe ? channel : 0; }
  void MidiPitchBend(const uint8_t channel, const int16_t value); // -8192..8191
  void SetMidiBendRange(const uint8_t channel, const uint8_t semitones);
  void MidiPressure(const uint8_t channel, const float value);
  void MidiNotePressure(const uint8_t channel, const uint8_t note, const float value);
  void MidiSlide(const uint8_t channel, const float offset); // brightness offset
  // Bow pressure for all held notes. Takes over from velocity once it has been above 0.
  void SetMidiBow(const float value);
  float MidiBow() const { return _midi_bow; }
  void SetMidiDampen(const float value);
  void ResetMidiControllers();
  void AllNotesOff();
  // Applies bow pressure and aftertouch to held MIDI notes. Call once per UI tick, like the pad pressure.
  void ProcessMidiVoices();
  bool IsVoiceMidi(const uint8_t voice_num) const { return _is_midi_key(_voice_key[voice_num]); }

  void SetVoicePressure(const uint8_t voice_num, const float pressure);
  void SetVoiceSustain(const uint8_t voice_num, const bool sustain);
  void SetVoiceAftertouch(const uint8_t voice_num, const float pressure);

  void SetCurrentOctaveMult(const float mult) { _current_oct_mult = mult; }
  void SetDampenPad(const bool active, const float pressure);

  void SetBowPressure(const float pressure);
  void SetSustain(const bool sustain);
  void SetExciterMode(const int mode) {
    if (_exciter_mode != mode) {
      _exciter_mode = mode;
      for (auto& v : _vox) {
        v.SetBowPressure(0.0f);
        v.SetSustain(false);
      }
    }
  }
  void SetNoteFreq(const uint8_t note_num);
  void SetPadPressure(const uint8_t voice_num, const float pressure) {
    if (voice_num < kVoicesCount) {
      _pad_pressure[voice_num] = pressure;
      if (!IsVoiceMidi(voice_num)) _vox[voice_num].SetAftertouch(pressure);
    }
  }

  bool IsNoteLatched(const uint8_t num) const {
    return _is_arp_on && _latch.on() && _latch.is_held(kPadKey | num);
  }

  void Reset();

  uint8_t ScalesCount() { return _scale.ScalesCount(); }
  void SetScaleIndex(const uint8_t index);

  void SetTransp(const float value);

  void SetBrightness(const float value);
  void SetStructure(const float value);
  void SetDamping(const float value);

  void SetHumanNoteChance(const float value) {
    _human_note_chance = static_cast<uint8_t>(daisysp::fmap(value, 0.f, 100.f));
  }
  void SetHumanStringChance(const float value) {
    _human_string_chance = static_cast<uint8_t>(daisysp::fmap(value, 0.f, 100.f));
  }

  void SetPattern(const float value) { _pattern.SetOnsets(value); }
  void SetPatternShift(const float value) { _pattern.SetShift(value); }

  void SetReverbMix(const float value) { _xfade.SetStage(value); }

  void SetDrive(const float value) {
    const float kBreak = 0.30f;
    float new_soft = 1.0f;
    if (value <= kBreak) {
      _drive.SetDrive(0.2f);
      float atten = value / kBreak;
      _volume = atten * atten;
      new_soft = atten;
    } else {
      float u = (value - kBreak) / (1.0f - kBreak);
      _drive.SetDrive(0.2f + u * 0.22f);
      float comp = 1.0f - u * 0.50f;
      _volume = comp * comp;
    }
    if (fabsf(new_soft - _soft_scale) > 0.001f) {
      _soft_scale = new_soft;
      _update_damping();
    }
  }

  void SetInputVolume(const float value) { _input_volume = daisysp::fclamp(value, 0.f, 1.f); }
  float InputVolume() const { return _input_volume; }

  void Process(const float * const *in, float **out, size_t size);
  void Process(float **out, size_t size) { Process(nullptr, out, size); }

private:
  NOCOPY(String)

  void _process_clock();
  void _reset_rhythm();
  void _on_clock_tick(const bool external);
  void _on_arp_note_on(uint8_t key, uint8_t vel);
  void _on_arp_note_off(uint8_t key);

  static void _on_latch_note_on(void* self, uint8_t key);
  static void _on_latch_note_off(void* self, uint8_t key);

  // A key is what the voices, mono stack, latch and arp hold:
  // 0..127 = sounding MIDI note (octave shift included), kPadKey | 0..6 = pad.
  static constexpr uint8_t kPadKey = 0x80;
  static constexpr uint8_t kNoKey  = 0xFF;
  static constexpr bool _is_midi_key(const uint8_t key) { return key < kPadKey; }

  void  _key_on(const uint8_t key, const float velocity);
  void  _key_off(const uint8_t key, const uint8_t channel = 0);
  bool  _is_voice_key_down(const uint8_t voice_num) const;
  void  _release_voice(const uint8_t voice_num);
  bool  _mono_remove(const uint8_t key);
  float _key_freq(const uint8_t key);
  float _key_pressure(const uint8_t key) const;
  uint8_t _voice_for(const uint8_t key);
  void  _assign_voice(const uint8_t voice_num, const uint8_t key);
  bool  _is_voice_held(const uint8_t voice_num) const { return _held_voices & (1 << voice_num); }

  float _humanized_note_freq(uint8_t note);
  float _humanized_midi_freq(uint8_t key);
  void _humanize_and_apply(uint8_t voice_num);
  void _update_damping();
  void _update_dampen();
  void _update_bend(const uint8_t voice_num) { _vox[voice_num].SetBendMult(_channel_bend[0] * _voice_bend[voice_num]); }
  void _update_brightness(const uint8_t voice_num);

  static constexpr uint8_t kPPQN = 48;
  static constexpr uint8_t kPPQNExtern = 24;
  static constexpr float kBpmMin = 40.f;
  static constexpr float kBpmMax = 240.f;
  static constexpr float kBpmStep = 10.f;
  // Higher voice damping plus the per-note accent can build up into runaway feedback.
  static constexpr float kMaxDamping = 0.72f;

  Scale _scale;
  std::array<Vox, kVoicesCount> _vox;
  bleeptools::SynClock _clock;
  Trigger  _trigger;
  CPattern _pattern;
  Arp<kNotesCount, 4> _arp;
  daisysp::Overdrive _drive;
  daisysp::ReverbSc  _reverb;
  XFade _xfade;
  Latch<kNotesCount> _latch;

  std::default_random_engine _rand_engine;
  std::uniform_int_distribution<uint8_t> _dice;

  std::array<float, 2> _reverb_in;
  std::array<float, 2> _reverb_out;
  std::array<float, 2> _bus;

  float _bpm;
  // Clock requests: written by the main loop, applied in the audio callback.
  volatile bool _is_ext_clock;
  volatile bool _tempo_sync_request;
  volatile uint32_t _ext_pulses_received;
  // Audio-callback-owned clock state.
  uint32_t _ext_pulses_consumed;
  uint32_t _blocks_since_ext_pulse;
  uint32_t _ext_timeout_blocks;
  bool _is_clock_started;
  float _brightness;
  float _structure;
  float _damping;
  std::array<float, kVoicesCount> _bright_offset;
  std::array<float, kVoicesCount> _struct_offset;
  std::array<float, kVoicesCount> _damp_offset;
  uint8_t _human_note_chance;
  uint8_t _human_string_chance;
  float _volume;
  float _soft_scale;
  float _bus_env;
  bool _is_arp_on;
  int _exciter_mode;
  float _input_volume;
  float _trans_mult;
  std::array<float, kVoicesCount> _pad_pressure;
  bool _is_mono;
  std::array<uint8_t, kNotesCount> _mono_stack;
  uint8_t _mono_stack_size;
  float _current_oct_mult;
  std::array<float, kVoicesCount> _voice_oct_mult;

  // The key each voice played last. Stays set while the string rings out.
  std::array<uint8_t, kVoicesCount> _voice_key;
  std::array<uint32_t, kVoicesCount> _voice_age;
  std::array<uint8_t, kVoicesCount> _hold_ticks;
  uint32_t _last_age;
  uint8_t _held_voices; // bit per voice: its pad or MIDI note is down

  // Which key each channel's note started. A later octave shift can't leave it hanging.
  std::array<std::array<uint8_t, 128>, 16> _midi_key;
  std::array<uint8_t, 128> _midi_key_count; // notes holding each key down
  std::array<uint8_t, 128> _midi_velocity;
  std::array<uint8_t, 128> _midi_channel; // zone channel that played each key last
  bool _is_sustain_down;

  // MPE and expression. Index 0 applies to all voices, 1..15 to the notes of that channel.
  bool _is_mpe;
  bool _is_midi_bow_active;
  float _midi_bow;
  float _midi_dampen;
  float _pad_dampen;
  std::array<uint8_t, 2> _bend_range; // semitones: master, note channels
  std::array<float, 16> _channel_bend;
  std::array<float, 16> _channel_slide;
  // A released voice keeps its own bend and slide, its channel may already carry a new note.
  std::array<uint8_t, kVoicesCount> _voice_channel;
  std::array<float, kVoicesCount> _voice_bend;
  std::array<float, kVoicesCount> _voice_slide;
  std::array<float, kVoicesCount> _voice_pressure; // -1 = none received for this note
  bool _is_dampen_active;
  float _dampen_pressure;
  daisysp::Svf _body_filter_l;
  daisysp::Svf _body_filter_r;
  daisysp::DcBlock _dc_block_l;
  daisysp::DcBlock _dc_block_r;
  uint8_t _clock_tick_counter;
  bool _beat_pulse;

  // Stereo panning mapped to physical touchpad layout:
  // Voice 0 (P03): Far Left,    Voice 1 (P04): Mid Left,     Voice 2 (P05): Center,
  // Voice 3 (P06): Mid Right,   Voice 4 (P07): Far Right,
  // Voice 5 (P08): Center Left, Voice 6 (P09): Center Right
  static constexpr std::array<float, kVoicesCount> kPanL = { 0.860f, 0.815f, 0.707f, 0.580f, 0.510f, 0.763f, 0.646f };
  static constexpr std::array<float, kVoicesCount> kPanR = { 0.510f, 0.580f, 0.707f, 0.815f, 0.860f, 0.646f, 0.763f };
};

};
