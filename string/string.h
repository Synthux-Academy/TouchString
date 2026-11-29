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

class String final {
public:
  static constexpr uint8_t kNotesCount = 8;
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
  int8_t ActiveMonoPad() const {
    if (_mono_stack_size == 0) return -1;
    const auto& top = _mono_stack[_mono_stack_size - 1];
    return top.is_midi ? -1 : static_cast<int8_t>(top.note);
  }
  bool IsVoiceMidi(const uint8_t voice_num) const {
    return voice_num < kVoicesCount && _vstate[voice_num].is_midi;
  }
  bool IsMonoMidi() const {
    return _is_mono && _mono_stack_size > 0 && _mono_stack[_mono_stack_size - 1].is_midi;
  }
  bool IsMidiBowActive() const { return _midi_bow_active; }
  float MidiBowCC() const { return _midi_bow_cc; }

  void NoteOn(const uint8_t note_num, const float velocity = 1.f);
  void NoteOff(const uint8_t note_num);

  // Chromatic MIDI & MPE (Ch 1 = global, Ch 2..16 = per-voice MPE)
  void MidiNoteOn(const uint8_t ch, const uint8_t note, const uint8_t velocity);
  void MidiNoteOff(const uint8_t ch, const uint8_t note);
  void MidiPitchBend(const uint8_t ch, const float norm_bend);
  void MidiChannelPressure(const uint8_t ch, const float pressure);
  void MidiPolyPressure(const uint8_t ch, const uint8_t note, const float pressure);
  void MidiChannelSlide(const uint8_t ch, const float value);
  void SetMidiBowCC(const float value);
  void SetMidiDampenCC(const float value);
  void SetMidiSustain(const bool down);
  void SetMidiBendRange(const uint8_t ch, const uint8_t semitones);
  void ResetMidiControllers();
  void ProcessMidiVoices();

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
      for (size_t i = 0; i < kVoicesCount; i++) {
        _vox[i].SetBowPressure(0.0f);
        _vox[i].SetSustain(false);
        _vstate[i].hold_ticks = 0;
      }
    }
  }
  void SetNoteFreq(const uint8_t note_num);
  void SetPadPressure(const uint8_t voice_num, const float pressure) {
    if (voice_num < kVoicesCount) {
      _pad_pressure[voice_num] = pressure;
      if (!_vstate[voice_num].is_midi) {
        _vox[voice_num].SetAftertouch(pressure);
      }
    }
  }

  bool IsNoteLatched(const uint8_t num) const {
    return _is_arp_on && _latch.on() && _latch.is_held(kPadKeyFlag | num);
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
      new_soft = 1.0f;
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

  static constexpr uint8_t kPadKeyFlag = 0x80;
  static constexpr uint8_t kMidiChannels = 16;
  static constexpr uint8_t kEmptyNote = 0xFE;

  struct VoiceState {
    bool     is_midi;
    bool     held;
    bool     sustained;
    bool     has_pressure;
    uint8_t  midi_ch;
    uint8_t  midi_note;
    float    velocity;
    float    pressure;
    float    bright_y;
    uint16_t hold_ticks;
    uint32_t age;
  };

  struct MonoEntry {
    bool    is_midi;
    bool    sustained;
    uint8_t ch;
    uint8_t note;
    float   freq;
    float   velocity;
  };

  struct ArpMidiMeta {
    uint8_t note;
    uint8_t ch;
    float   oct_mult;
    bool    sustained;
  };

  static void _latch_on_thunk(void* ctx, uint8_t num, uint8_t vel);
  static void _latch_off_thunk(void* ctx, uint8_t num);

  void _process_clock();
  void _reset_rhythm();
  void _on_clock_tick(const bool external);
  void _on_arp_note_on(uint8_t num, uint8_t vel);
  void _on_arp_note_off(uint8_t num);

  float _humanized_note_freq(uint8_t note);
  float _humanized_midi_freq(float base_freq);
  void _humanize_and_apply(uint8_t voice_num);
  void _apply_voice_brightness(uint8_t voice_num);
  void _update_damping();
  void _update_dampen_state();

  float _midi_note_to_freq(uint8_t note) const;
  float _effective_bend(uint8_t voice_num) const;
  float _midi_bow_pressure(uint8_t voice_num) const;
  uint8_t _alloc_midi_voice(uint8_t ch, uint8_t note);
  void _trigger_voice(uint8_t voice_num, float freq, float eff_vel, float bow_p, bool bow_on_pluck);
  void _mono_push(const MonoEntry& entry);
  void _mono_restore_top();
  void _apply_midi_voice_expr(uint8_t voice_num);
  void _release_midi_voice(uint8_t voice_num);
  void _release_mono_entry(uint8_t idx);
  void _upsert_arp_meta(uint8_t note, uint8_t ch, float oct_mult);
  ArpMidiMeta* _find_arp_meta(uint8_t note);

  static constexpr uint8_t kPPQN = 48;
  static constexpr uint8_t kPPQNExtern = 24;
  static constexpr float kBpmMin = 40.f;
  static constexpr float kBpmMax = 240.f;
  static constexpr float kBpmStep = 10.f;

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
  std::array<MonoEntry, kNotesCount> _mono_stack;
  uint8_t _mono_stack_size;
  float _current_oct_mult;
  std::array<float, kVoicesCount> _voice_oct_mult;
  bool _is_dampen_active;
  float _dampen_pressure;
  bool _pad_dampen_active;
  float _pad_dampen_pressure;
  float _midi_dampen_cc;
  float _midi_bow_cc;
  bool _midi_bow_active;
  bool _sustain_pedal;
  float _global_bend_range;
  float _mpe_bend_range;
  uint32_t _voice_age;
  uint8_t _rr_voice;
  std::array<VoiceState, kVoicesCount> _vstate;
  std::array<ArpMidiMeta, kNotesCount> _arp_meta;
  std::array<float, kMidiChannels> _ch_bend_mult;
  std::array<float, kMidiChannels> _ch_y_offset;
  std::array<bool, kMidiChannels> _ch_has_y;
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
