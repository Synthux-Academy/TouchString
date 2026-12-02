#include "string.h"
#include <cmath>
#include <cstring>
#include <functional>

using namespace synthux;

// Compile cold control and init paths for size so audio-rate DSP stays at -O2.
#define COLD_FN __attribute__((noinline, optimize("Os")))

COLD_FN String::String():
_trigger              { Trigger(kPPQN) },
_dice                 { std::uniform_int_distribution<uint8_t>(0, 100) },
_bpm                  { 120.f },
_is_ext_clock         { false },
_tempo_sync_request   { false },
_ext_pulses_received  { 0 },
_ext_pulses_consumed  { 0 },
_blocks_since_ext_pulse { 0 },
_ext_timeout_blocks   { 1000 },
_is_clock_started     { false },
_brightness           { 0.5f },
_structure            { 0.5f },
_damping              { 0.5f },
_human_note_chance    { 0 },
_human_string_chance  { 0 },
_volume               { 1.f },
_soft_scale           { 1.f },
_bus_env              { 0.f },
_is_arp_on            { false },
_exciter_mode         { 0 },
_input_volume         { 0.f },
_trans_mult           { 1.f },
_is_mono              { false },
_mono_stack_size      { 0 },
_current_oct_mult     { 1.f },
_is_dampen_active     { false },
_dampen_pressure      { 0.f },
_pad_dampen_active    { false },
_pad_dampen_pressure  { 0.f },
_midi_dampen_cc       { 0.f },
_midi_bow_cc          { 0.f },
_midi_bow_active      { false },
_sustain_pedal        { false },
_global_bend_range    { 2.f },
_mpe_bend_range       { 48.f },
_voice_age            { 0 },
_rr_voice             { 0 },
_clock_tick_counter   { 0 },
_beat_pulse           { false }
{
  memset(_bright_offset.data(), 0, sizeof(_bright_offset));
  memset(_struct_offset.data(), 0, sizeof(_struct_offset));
  memset(_damp_offset.data(), 0, sizeof(_damp_offset));
  memset(_mono_stack.data(), 0, sizeof(_mono_stack));
  memset(_pad_pressure.data(), 0, sizeof(_pad_pressure));
  memset(_reverb_in.data(), 0, sizeof(_reverb_in));
  memset(_reverb_out.data(), 0, sizeof(_reverb_out));
  memset(_bus.data(), 0, sizeof(_bus));
  memset(_vstate.data(), 0, sizeof(_vstate));
  memset(_ch_y_offset.data(), 0, sizeof(_ch_y_offset));
  memset(_ch_has_y.data(), 0, sizeof(_ch_has_y));
  for (auto& o : _voice_oct_mult) o = 1.f;
  for (auto& m : _arp_meta) m = { kEmptyNote, 0, 1.f, false };
  for (auto& b : _ch_bend_mult) b = 1.f;
};

COLD_FN void String::_latch_on_thunk(void* ctx, uint8_t num, uint8_t vel) {
  static_cast<String*>(ctx)->_arp.NoteOn(num, vel);
}

COLD_FN void String::_latch_off_thunk(void* ctx, uint8_t num) {
  auto* self = static_cast<String*>(ctx);
  self->_arp.NoteOff(num);
  if ((num & kPadKeyFlag) == 0) {
    if (auto* m = self->_find_arp_meta(num)) {
      m->note = kEmptyNote;
      m->sustained = false;
    }
  }
}

COLD_FN void String::SetMono(const bool mono) {
  if (_is_mono != mono) {
    _is_mono = mono;
    _mono_stack_size = 0;
    memset(_vstate.data(), 0, sizeof(_vstate));
    for (auto& v : _vox) {
      v.Reset();
    }
  }
}

COLD_FN void String::Init(const float sample_rate, const float buffer_size) {
  using namespace std::placeholders;

  _clock.init(static_cast<uint32_t>(1e6f * buffer_size / sample_rate), kPPQN);
  _clock.set_ppqn_in(kPPQNExtern);
  _clock.set_tempo(_bpm);
  auto on_clock = std::bind(&String::_on_clock_tick, this, _1);
  _clock.set_on_tick(on_clock);
  // No external clock pulse for 1 s => consider the clock gone
  _ext_timeout_blocks = static_cast<uint32_t>(sample_rate / buffer_size);

  _latch.set_callbacks(this, &String::_latch_on_thunk, &String::_latch_off_thunk);

  auto on_arp_note_on = std::bind(&String::_on_arp_note_on, this, _1, _2);
  auto on_arp_note_off = std::bind(&String::_on_arp_note_off, this, _1);
  _arp.SetOnNoteOn(on_arp_note_on);
  _arp.SetOnNoteOff(on_arp_note_off);

  _arp.SetDirection(ArpDirection::fwd);
  _arp.SetRandChance(0);
  _arp.SetAsPlayed(true);
  _arp.SetNonLegato(true);

  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].Init(sample_rate, _scale.FreqAt(i), 123456789u + static_cast<uint32_t>(i) * 987654321u);
  }

  _drive.Init();

  _body_filter_l.Init(sample_rate);
  _body_filter_r.Init(sample_rate);
  _body_filter_l.SetFreq(310.0f);
  _body_filter_l.SetRes(0.40f);
  _body_filter_r.SetFreq(310.0f);
  _body_filter_r.SetRes(0.40f);

  _dc_block_l.Init(sample_rate);
  _dc_block_r.Init(sample_rate);

  _reverb.Init(sample_rate);
  _reverb.SetFeedback(kReverbFeedback);
  _reverb.SetLpFreq(kReverLPFreq);
};

COLD_FN void String::SetLatch(const bool on) {
  _latch.set_on(on);
  if (_is_arp_on && !_arp.HasNote()) Reset();
};

void String::SetBpm(const float bpm) {
  _bpm = daisysp::fclamp(bpm, kBpmMin, kBpmMax);
  // Realign the beat phase to the tap (applied in _process_clock)
  _tempo_sync_request = true;
  _beat_pulse = true;
}

COLD_FN void String::SetScaleIndex(const uint8_t index) {
  _scale.SetScaleIndex(index);
  for (size_t i = 0; i < kVoicesCount; i++) {
    if (!_vstate[i].is_midi) {
      _vox[i].SetFreq(_scale.FreqAt(i) * _voice_oct_mult[i]);
    }
  }
}

COLD_FN void String::SetTransp(const float value) {
  float new_mult = _scale.TransMult(value);
  if (fabsf(new_mult - _trans_mult) < 0.0005f) return;
  _trans_mult = new_mult;
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetMult(_trans_mult);
  }
}

COLD_FN void String::_update_damping() {
  float base_d = _damping * (0.25f + 0.75f * _soft_scale);
  if (_is_dampen_active) {
    float choke = daisysp::fclamp(1.0f - 1.25f * _dampen_pressure, 0.001f, 1.0f);
    base_d *= choke;
  }
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetDamping(daisysp::fclamp(base_d + _damp_offset[i], 0.f, 0.72f));
  }
}

COLD_FN void String::_update_dampen_state() {
  float eff = _pad_dampen_active ? _pad_dampen_pressure : 0.0f;
  if (_midi_dampen_cc > eff) eff = _midi_dampen_cc;
  bool active = eff > 0.005f;
  if (!active && !_is_dampen_active) return;
  _is_dampen_active = active;
  _dampen_pressure = active ? eff : 0.0f;
  _update_damping();
  if (active && eff > 0.40f) {
    for (auto& v : _vox) {
      v.SetBowPressure(0.0f);
      v.SetSustain(false);
    }
  }
}

COLD_FN void String::SetDampenPad(const bool active, const float pressure) {
  if (active == _pad_dampen_active && !active) return;
  _pad_dampen_active = active;
  _pad_dampen_pressure = active ? pressure : 0.0f;
  _update_dampen_state();
}

COLD_FN void String::SetMidiDampenCC(const float value) {
  _midi_dampen_cc = daisysp::fclamp(value, 0.0f, 1.0f);
  _update_dampen_state();
}

COLD_FN void String::_apply_voice_brightness(uint8_t voice_num) {
  if (voice_num >= kVoicesCount) return;
  float y = _vstate[voice_num].is_midi ? _vstate[voice_num].bright_y : 0.0f;
  _vox[voice_num].SetBrightness(daisysp::fclamp(_brightness + _bright_offset[voice_num] + y, 0.f, 1.f));
}

COLD_FN void String::SetBrightness(const float value) {
  if (fabsf(value - _brightness) < 0.0005f) return;
  _brightness = value;
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    _apply_voice_brightness(i);
  }
}

COLD_FN void String::SetStructure(const float value) {
  if (fabsf(value - _structure) < 0.0005f) return;
  _structure = value;
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetStructure(daisysp::fclamp(value + _struct_offset[i], 0.f, 1.f));
  }
}

COLD_FN void String::SetDamping(const float value) {
  float new_d = value * .7f;
  if (fabsf(new_d - _damping) < 0.0005f) return;
  _damping = new_d;
  _update_damping();
}

COLD_FN void String::SetVoicePressure(const uint8_t voice_num, const float pressure) {
  if (voice_num < kVoicesCount) {
    float eff_p = pressure;
    if (_is_dampen_active) {
      eff_p *= daisysp::fclamp(1.0f - 1.4f * _dampen_pressure, 0.0f, 1.0f);
    }
    _vox[voice_num].SetBowPressure(eff_p);
  }
}

void String::SetVoiceSustain(const uint8_t voice_num, const bool sustain) {
  if (voice_num < kVoicesCount) {
    _vox[voice_num].SetSustain(sustain);
  }
}

void String::SetVoiceAftertouch(const uint8_t voice_num, const float pressure) {
  if (voice_num < kVoicesCount) {
    _vox[voice_num].SetAftertouch(pressure);
  }
}

void String::SetBowPressure(const float pressure) {
  for (auto& v : _vox) {
    v.SetBowPressure(pressure);
  }
}

void String::SetSustain(const bool sustain) {
  for (auto& v : _vox) {
    v.SetSustain(sustain);
  }
}

void String::SetNoteFreq(const uint8_t note_num) {
  if (note_num < kVoicesCount) {
    _vox[note_num].SetFreq(_scale.FreqAt(note_num));
  }
}

COLD_FN float String::_midi_note_to_freq(uint8_t note) const {
  return 440.0f * powf(2.0f, (static_cast<float>(note) - 69.0f) * (1.0f / 12.0f));
}

COLD_FN float String::_effective_bend(uint8_t voice_num) const {
  if (voice_num < kVoicesCount && _vstate[voice_num].is_midi && _vstate[voice_num].midi_ch > 0) {
    return _ch_bend_mult[0] * _ch_bend_mult[_vstate[voice_num].midi_ch];
  }
  return _ch_bend_mult[0];
}

COLD_FN float String::_midi_bow_pressure(uint8_t voice_num) const {
  const auto& vs = _vstate[voice_num];
  float p = vs.has_pressure ? vs.pressure : (_midi_bow_active ? _midi_bow_cc : vs.velocity);
  if (_midi_bow_active && vs.has_pressure && _midi_bow_cc > p) {
    p = _midi_bow_cc;
  }
  return p;
}

COLD_FN uint8_t String::_alloc_midi_voice(uint8_t ch, uint8_t note) {
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_vstate[i].is_midi && _vstate[i].midi_ch == ch && _vstate[i].midi_note == note) {
      return i;
    }
  }
  if (ch > 0) {
    for (uint8_t i = 0; i < kVoicesCount; i++) {
      if (_vstate[i].is_midi && _vstate[i].midi_ch == ch) {
        return i;
      }
    }
  }
  for (uint8_t k = 0; k < kVoicesCount; k++) {
    uint8_t i = (_rr_voice + k) % kVoicesCount;
    if (!_vox[i].IsActive() && !(_vstate[i].is_midi && _vstate[i].held) && _pad_pressure[i] < 0.01f) {
      _rr_voice = (i + 1) % kVoicesCount;
      return i;
    }
  }
  uint8_t best = kVoicesCount;
  uint32_t oldest = 0xFFFFFFFFu;
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (!(_vstate[i].is_midi && _vstate[i].held) && _pad_pressure[i] < 0.01f) {
      if (_vstate[i].age < oldest) {
        oldest = _vstate[i].age;
        best = i;
      }
    }
  }
  if (best >= kVoicesCount) {
    best = 0;
    oldest = _vstate[0].age;
    for (uint8_t i = 1; i < kVoicesCount; i++) {
      if (_vstate[i].age < oldest) {
        oldest = _vstate[i].age;
        best = i;
      }
    }
  }
  _rr_voice = (best + 1) % kVoicesCount;
  return best;
}

COLD_FN void String::_trigger_voice(uint8_t v, float freq, float eff_vel, float bow_p, bool bow_on_pluck) {
  _vox[v].SetMult(_trans_mult, false);
  _vox[v].SetBendMult(_effective_bend(v));
  _humanize_and_apply(v);

  if (_exciter_mode == 2) {
    _vox[v].SetFreq(freq);
    SetVoicePressure(v, bow_p);
    SetVoiceSustain(v, bow_p > 0.001f);
  } else {
    _vox[v].SetSustain(false);
    _vox[v].SetBowPressure(0.0f);
    _vox[v].NoteOn(freq, eff_vel);
    if (_exciter_mode == 1 && bow_on_pluck && bow_p > 0.001f) {
      SetVoicePressure(v, bow_p);
      SetVoiceSustain(v, true);
    }
  }
}

COLD_FN void String::_mono_push(const MonoEntry& entry) {
  for (uint8_t i = 0; i < _mono_stack_size; i++) {
    if (_mono_stack[i].is_midi == entry.is_midi &&
        _mono_stack[i].ch == entry.ch &&
        _mono_stack[i].note == entry.note) {
      _release_mono_entry(i);
      break;
    }
  }
  if (_mono_stack_size >= kNotesCount) {
    _release_mono_entry(0);
  }
  _mono_stack[_mono_stack_size++] = entry;
}

COLD_FN void String::_release_mono_entry(uint8_t idx) {
  for (uint8_t j = idx; j + 1 < _mono_stack_size; j++) {
    _mono_stack[j] = _mono_stack[j + 1];
  }
  _mono_stack_size--;
}

COLD_FN void String::_mono_restore_top() {
  if (_mono_stack_size == 0) {
    _release_midi_voice(0);
    _vstate[0].is_midi = false;
    return;
  }

  const auto& prev = _mono_stack[_mono_stack_size - 1];
  auto& vs = _vstate[0];
  vs.is_midi = prev.is_midi;
  if (prev.is_midi) {
    vs.held = true;
    vs.sustained = prev.sustained;
    vs.has_pressure = false;
    vs.midi_ch = prev.ch;
    vs.midi_note = prev.note;
    vs.velocity = prev.velocity;
    vs.pressure = prev.velocity;
    vs.bright_y = _ch_has_y[prev.ch] ? _ch_y_offset[prev.ch] : 0.f;
    vs.hold_ticks = 0;
  } else {
    vs.held = false;
    vs.sustained = false;
    vs.bright_y = 0.f;
  }
  _vox[0].SetBendMult(_effective_bend(0));
  _apply_voice_brightness(0);

  float prev_freq = prev.is_midi ? prev.freq : (_scale.FreqAt(prev.note) * _voice_oct_mult[prev.note]);
  float prev_press = prev.is_midi
    ? (_midi_bow_pressure(0) * (0.25f + 0.75f * _soft_scale))
    : _pad_pressure[prev.note];
  if (!prev.is_midi && prev_press < 0.2f) prev_press = 0.6f;

  if (_exciter_mode == 2) {
    _vox[0].SetFreq(prev_freq);
    SetVoicePressure(0, prev_press);
    SetVoiceSustain(0, prev_press > 0.001f);
  } else if (_exciter_mode == 1 && _vox[0].IsBowing()) {
    _vox[0].SetFreq(prev_freq);
    SetVoicePressure(0, prev_press * 0.65f);
  }
}

COLD_FN void String::_upsert_arp_meta(uint8_t note, uint8_t ch, float oct_mult) {
  for (auto& m : _arp_meta) {
    if (m.note == note) {
      m.ch = ch;
      m.oct_mult = oct_mult;
      m.sustained = false;
      return;
    }
  }
  for (auto& m : _arp_meta) {
    if (m.note == kEmptyNote) {
      m = { note, ch, oct_mult, false };
      return;
    }
  }
  _arp_meta[0] = { note, ch, oct_mult, false };
}

COLD_FN String::ArpMidiMeta* String::_find_arp_meta(uint8_t note) {
  for (auto& m : _arp_meta) {
    if (m.note == note) return &m;
  }
  return nullptr;
}

COLD_FN void String::NoteOn(const uint8_t num, const float velocity) {
  if (num < kVoicesCount) {
    float eff_vel = velocity * (0.15f + 0.85f * _soft_scale);
    _pad_pressure[num] = eff_vel;
    _voice_oct_mult[num] = _current_oct_mult;

    if (!_is_arp_on) {
      float freq = _scale.FreqAt(num) * _current_oct_mult;
      uint8_t v = _is_mono ? 0 : num;
      if (_is_mono) {
        _mono_push({ false, false, 0, num, freq, eff_vel });
      }
      _vstate[v].is_midi = false;
      _vstate[v].held = false;
      _vstate[v].sustained = false;
      _vstate[v].bright_y = 0.f;
      _vstate[v].age = ++_voice_age;
      _trigger_voice(v, freq, eff_vel, eff_vel, false);
      return;
    }
  }

  uint8_t vel7 = static_cast<uint8_t>(daisysp::fclamp(velocity, 0.f, 1.f) * 127.f);
  _latch.note_on(kPadKeyFlag | num, vel7);
  if (!_arp.HasNote()) Reset();
};

COLD_FN void String::NoteOff(const uint8_t num) {
  if (num < kVoicesCount) {
    _pad_pressure[num] = 0.0f;
    if (!_vstate[num].is_midi) {
      _vox[num].SetAftertouch(0.0f);
    }
    if (!_is_arp_on) {
      if (_is_mono) {
        for (uint8_t i = 0; i < _mono_stack_size; i++) {
          if (!_mono_stack[i].is_midi && _mono_stack[i].note == num) {
            _release_mono_entry(i);
            break;
          }
        }
        _mono_restore_top();
        return;
      }
      if (!_vstate[num].is_midi) {
        _vox[num].SetSustain(false);
        _vox[num].SetBowPressure(0.0f);
      }
      return;
    }
  }

  if (_is_arp_on) {
    _latch.note_off(kPadKeyFlag | num);
    if (!_arp.HasNote()) Reset();
  }
};

COLD_FN void String::MidiNoteOn(const uint8_t raw_ch, const uint8_t raw_note, const uint8_t velocity) {
  uint8_t ch = raw_ch & 0x0F;
  uint8_t note = raw_note & 0x7F;
  if (velocity == 0) {
    MidiNoteOff(ch, note);
    return;
  }

  if (_is_arp_on) {
    // Write arp metadata before updating latch so the audio ISR reads valid octave/channel data.
    _upsert_arp_meta(note, ch, _current_oct_mult);
    _latch.note_on(note, velocity);
    if (!_arp.HasNote()) Reset();
    return;
  }

  float vel = static_cast<float>(velocity) / 127.0f;
  float eff_vel = vel * (0.15f + 0.85f * _soft_scale);
  float freq = _midi_note_to_freq(note) * _current_oct_mult;

  uint8_t v = _is_mono ? 0 : _alloc_midi_voice(ch, note);
  if (_is_mono) {
    _mono_push({ true, false, ch, note, freq, vel });
  }

  auto& vs = _vstate[v];
  vs.is_midi = true;
  vs.held = true;
  vs.sustained = false;
  vs.has_pressure = false;
  vs.midi_ch = ch;
  vs.midi_note = note;
  vs.velocity = vel;
  vs.pressure = vel;
  vs.bright_y = _ch_has_y[ch] ? _ch_y_offset[ch] : 0.f;
  vs.hold_ticks = 0;
  vs.age = ++_voice_age;

  float bow_p = (_exciter_mode == 2 ? _midi_bow_pressure(v) : _midi_bow_cc) * (0.25f + 0.75f * _soft_scale);
  _trigger_voice(v, freq, eff_vel, bow_p, _midi_bow_active);
}

COLD_FN void String::_release_midi_voice(uint8_t v) {
  auto& vs = _vstate[v];
  vs.held = false;
  vs.sustained = false;
  vs.has_pressure = false;
  vs.hold_ticks = 0;
  _vox[v].SetSustain(false);
  _vox[v].SetBowPressure(0.0f);
  _vox[v].SetAftertouch(0.0f);
}

COLD_FN void String::MidiNoteOff(const uint8_t raw_ch, const uint8_t raw_note) {
  uint8_t ch = raw_ch & 0x0F;
  uint8_t note = raw_note & 0x7F;

  if (_is_arp_on) {
    if (_sustain_pedal) {
      if (auto* m = _find_arp_meta(note)) m->sustained = true;
      return;
    }
    _latch.note_off(note);
    if (!_arp.HasNote()) Reset();
    return;
  }

  if (_is_mono) {
    bool was_top = (_mono_stack_size > 0 &&
                    _mono_stack[_mono_stack_size - 1].is_midi &&
                    _mono_stack[_mono_stack_size - 1].ch == ch &&
                    _mono_stack[_mono_stack_size - 1].note == note);
    for (uint8_t i = 0; i < _mono_stack_size; i++) {
      if (_mono_stack[i].is_midi && _mono_stack[i].ch == ch && _mono_stack[i].note == note) {
        if (_sustain_pedal) {
          _mono_stack[i].sustained = true;
          if (was_top) _vstate[0].sustained = true;
          return;
        }
        _release_mono_entry(i);
        break;
      }
    }
    if (was_top) _mono_restore_top();
    return;
  }

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_vstate[i].is_midi && _vstate[i].held &&
        _vstate[i].midi_ch == ch && _vstate[i].midi_note == note) {
      if (_sustain_pedal) {
        _vstate[i].sustained = true;
      } else {
        _release_midi_voice(i);
      }
    }
  }
}

COLD_FN void String::MidiPitchBend(const uint8_t raw_ch, const float norm_bend) {
  uint8_t ch = raw_ch & 0x0F;
  float range = (ch == 0) ? _global_bend_range : _mpe_bend_range;
  _ch_bend_mult[ch] = powf(2.0f, (daisysp::fclamp(norm_bend, -1.0f, 1.0f) * range) * (1.0f / 12.0f));

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (ch == 0 || (_vstate[i].is_midi && _vstate[i].midi_ch == ch)) {
      _vox[i].SetBendMult(_effective_bend(i));
    }
  }
}

COLD_FN void String::SetMidiBendRange(const uint8_t raw_ch, const uint8_t semitones) {
  uint8_t ch = raw_ch & 0x0F;
  float s = static_cast<float>(semitones);
  if (ch == 0) {
    _global_bend_range = daisysp::fclamp(s, 1.0f, 48.0f);
  } else {
    _mpe_bend_range = daisysp::fclamp(s, 1.0f, 96.0f);
  }
}

COLD_FN void String::_apply_midi_voice_expr(uint8_t v) {
  auto& vs = _vstate[v];
  if (!vs.is_midi || !vs.held) return;

  float p = _midi_bow_pressure(v);
  float soft_scale = 0.25f + 0.75f * _soft_scale;

  if (_exciter_mode == 2) {
    float bow_p = p * soft_scale;
    SetVoicePressure(v, bow_p);
    SetVoiceSustain(v, bow_p > 0.001f);
  } else if (_exciter_mode == 1) {
    if (vs.has_pressure || _midi_bow_active) {
      float bow_p = (p > 0.04f)
        ? daisysp::fclamp(((p - 0.04f) / 0.96f) * 0.85f, 0.0f, 0.85f) * soft_scale
        : 0.0f;
      SetVoicePressure(v, bow_p);
      SetVoiceSustain(v, bow_p > 0.001f);
    }
  } else if (vs.has_pressure || _midi_bow_active) {
    _vox[v].SetMidiAftertouch(p);
  }
}

COLD_FN void String::MidiChannelPressure(const uint8_t raw_ch, const float pressure) {
  uint8_t ch = raw_ch & 0x0F;
  float p = daisysp::fclamp(pressure, 0.0f, 1.0f);
  uint8_t limit = _is_mono ? 1 : kVoicesCount;
  for (uint8_t i = 0; i < limit; i++) {
    if (_vstate[i].is_midi && _vstate[i].held && _vstate[i].midi_ch == ch) {
      _vstate[i].has_pressure = true;
      _vstate[i].pressure = p;
      if (!_is_arp_on) _apply_midi_voice_expr(i);
    }
  }
}

COLD_FN void String::MidiPolyPressure(const uint8_t raw_ch, const uint8_t raw_note, const float pressure) {
  uint8_t ch = raw_ch & 0x0F;
  uint8_t note = raw_note & 0x7F;
  float p = daisysp::fclamp(pressure, 0.0f, 1.0f);
  uint8_t limit = _is_mono ? 1 : kVoicesCount;
  for (uint8_t i = 0; i < limit; i++) {
    if (_vstate[i].is_midi && _vstate[i].held &&
        _vstate[i].midi_ch == ch && _vstate[i].midi_note == note) {
      _vstate[i].has_pressure = true;
      _vstate[i].pressure = p;
      if (!_is_arp_on) _apply_midi_voice_expr(i);
    }
  }
}

COLD_FN void String::MidiChannelSlide(const uint8_t raw_ch, const float value) {
  uint8_t ch = raw_ch & 0x0F;
  float offset = (daisysp::fclamp(value, 0.0f, 1.0f) - 0.5f) * 0.9f;
  _ch_y_offset[ch] = offset;
  _ch_has_y[ch] = true;

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_vstate[i].is_midi && _vstate[i].midi_ch == ch) {
      _vstate[i].bright_y = offset;
      _apply_voice_brightness(i);
    }
  }
}

COLD_FN void String::SetMidiBowCC(const float value) {
  _midi_bow_cc = daisysp::fclamp(value, 0.0f, 1.0f);
  _midi_bow_active = true;
  if (!_is_arp_on) {
    uint8_t limit = _is_mono ? 1 : kVoicesCount;
    for (uint8_t i = 0; i < limit; i++) {
      if (_vstate[i].is_midi && _vstate[i].held) {
        _apply_midi_voice_expr(i);
      }
    }
  }
}

COLD_FN void String::SetMidiSustain(const bool down) {
  if (_sustain_pedal == down) return;
  _sustain_pedal = down;
  if (down) return;

  if (_is_arp_on) {
    for (auto& m : _arp_meta) {
      if (m.note != kEmptyNote && m.sustained) {
        m.sustained = false;
        _latch.note_off(m.note);
      }
    }
    if (!_arp.HasNote()) Reset();
    return;
  }

  if (_is_mono) {
    uint8_t i = 0;
    while (i < _mono_stack_size) {
      if (_mono_stack[i].is_midi && _mono_stack[i].sustained) {
        _release_mono_entry(i);
      } else {
        i++;
      }
    }
    _mono_restore_top();
    return;
  }

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_vstate[i].is_midi && _vstate[i].sustained) {
      _release_midi_voice(i);
    }
  }
}

COLD_FN void String::ResetMidiControllers() {
  for (auto& b : _ch_bend_mult) b = 1.f;
  memset(_ch_y_offset.data(), 0, sizeof(_ch_y_offset));
  memset(_ch_has_y.data(), 0, sizeof(_ch_has_y));
  _midi_bow_active = false;
  _midi_bow_cc = 0.f;
  _midi_dampen_cc = 0.f;
  SetMidiSustain(false);
  _update_dampen_state();
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    _vstate[i].has_pressure = false;
    _vstate[i].bright_y = 0.f;
    _vox[i].SetBendMult(1.f);
    _apply_voice_brightness(i);
  }
}

COLD_FN void String::ProcessMidiVoices() {
  uint8_t limit = _is_mono ? 1 : kVoicesCount;
  if (_is_arp_on) {
    if (_midi_bow_active && _exciter_mode != 0) {
      float bow_p = _midi_bow_cc * (0.25f + 0.75f * _soft_scale);
      for (uint8_t i = 0; i < limit; i++) {
        if (_vox[i].IsBowing()) {
          SetVoicePressure(i, bow_p);
        }
      }
    }
    return;
  }

  for (uint8_t i = 0; i < limit; i++) {
    auto& vs = _vstate[i];
    if (!vs.is_midi || !vs.held) continue;

    if (_exciter_mode == 1 && !vs.has_pressure && !_midi_bow_active) {
      // Plain keyboard held in Pluck + Bow mode: swell into bow after ~20 ms.
      if (vs.hold_ticks <= 6) vs.hold_ticks++;
      if (vs.hold_ticks > 5) {
        float bow_p = daisysp::fclamp(vs.velocity * 0.65f, 0.0f, 0.85f) * (0.25f + 0.75f * _soft_scale);
        SetVoicePressure(i, bow_p);
        SetVoiceSustain(i, bow_p > 0.001f);
      }
    } else {
      _apply_midi_voice_expr(i);
    }
  }
}

COLD_FN void String::Reset() {
  _trigger.Reset();
  _pattern.Reset();
  _arp.Clear();
  _latch.clear();
  _mono_stack_size = 0;
  for (auto& o : _voice_oct_mult) o = _current_oct_mult;
  memset(_bright_offset.data(), 0, sizeof(_bright_offset));
  memset(_struct_offset.data(), 0, sizeof(_struct_offset));
  memset(_damp_offset.data(), 0, sizeof(_damp_offset));
  for (auto& m : _arp_meta) m = { kEmptyNote, 0, 1.f, false };
  memset(_vstate.data(), 0, sizeof(_vstate));
  _bus_env = 0.f;
  _sustain_pedal = false;
  _midi_bow_active = false;
  _midi_bow_cc = 0.f;
  _midi_dampen_cc = 0.f;
  _update_dampen_state();
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetSustain(false);
    _vox[i].SetBowPressure(0.0f);
    _vox[i].SetAftertouch(0.0f);
    _vox[i].SetBendMult(_ch_bend_mult[0]);
    _apply_voice_brightness(i);
  }
};

void String::Process(const float * const *in, float **out, size_t size) {
  _process_clock();
  for (size_t i = 0; i < size; i++) {
    float ext_audio = 0.f;
    if (in != nullptr && _input_volume > 0.005f) {
      ext_audio = (in[0][i] + in[1][i]) * 0.5f * _input_volume;
      ext_audio = daisysp::SoftLimit(ext_audio * 1.5f);
    }

    float sum_l = 0.f;
    float sum_r = 0.f;
    if (_is_mono) {
      float s = _vox[0].Process(ext_audio * 0.40f);
      sum_l = s * 0.7071f;
      sum_r = s * 0.7071f;
    } else {
      for (size_t v = 0; v < kVoicesCount; v++) {
        float s = _vox[v].Process(ext_audio * 0.40f);
        sum_l += s * kPanL[v];
        sum_r += s * kPanR[v];
      }
      sum_l *= 0.52f;
      sum_r *= 0.52f;
    }

    // Acoustic wooden body soundboard formant resonance (~310 Hz)
    _body_filter_l.Process(sum_l);
    _body_filter_r.Process(sum_r);
    sum_l = sum_l * 0.76f + _body_filter_l.Band() * 0.24f;
    sum_r = sum_r * 0.76f + _body_filter_r.Band() * 0.24f;

    sum_l = _dc_block_l.Process(sum_l);
    sum_r = _dc_block_r.Process(sum_r);

    // Smooth bus headroom leveler before overdrive so sustained chords and
    // simultaneous chord strikes stay below hard clipping without reducing single notes.
    float peak = fmaxf(fabsf(sum_l), fabsf(sum_r));
    float env_coeff = (peak > _bus_env) ? 0.08f : 0.0004f;
    _bus_env += (peak - _bus_env) * env_coeff;
    constexpr float kBusKnee = 0.35f;
    if (_bus_env > kBusKnee) {
      float bus_gain = (kBusKnee + (_bus_env - kBusKnee) * 0.12f) / _bus_env;
      sum_l *= bus_gain;
      sum_r *= bus_gain;
    }

    _bus[0] = _drive.Process(sum_l) * _volume;
    _bus[1] = _drive.Process(sum_r) * _volume;
    _xfade.Process(0, 0, _bus[0], _bus[1], _reverb_in[0], _reverb_in[1]);
    _reverb.Process(_reverb_in[0], _reverb_in[1], &(_reverb_out[0]), &(_reverb_out[1]));
    out[0][i] = daisysp::SoftClip(_bus[0] + _reverb_out[0]);
    out[1][i] = daisysp::SoftClip(_bus[1] + _reverb_out[1]);
  }
};

void String::_reset_rhythm() {
  _trigger.Reset();
  _pattern.Reset();
  _clock_tick_counter = 0;
}

// Called once per audio block. Applies clock requests from the main loop
// and advances the clock, feeding at most one external pulse per block.
void String::_process_clock() {
  const bool ext = _is_ext_clock;
  if (ext != _clock.external_clock()) {
    _clock.stop();
    _is_clock_started = false;
    _clock.set_external_clock(ext);
    _ext_pulses_consumed = _ext_pulses_received;
    _blocks_since_ext_pulse = 0;
    _reset_rhythm();
  }

  if (!ext) _clock.set_tempo(_bpm);

  if (_tempo_sync_request) {
    _tempo_sync_request = false;
    _clock.reset();
    _clock_tick_counter = 0;
  }

  // The clock runs while the arp is on. In external mode run() only arms it:
  // ticking starts on the next external pulse.
  if (_is_arp_on != _is_clock_started) {
    _is_clock_started = _is_arp_on;
    if (_is_arp_on) _clock.run(); else _clock.stop();
  }

  bool pulse = false;
  if (ext) {
    if (_ext_pulses_consumed != _ext_pulses_received) {
      _ext_pulses_consumed++;
      _blocks_since_ext_pulse = 0;
      pulse = true;
    }
    else if (_is_clock_started && ++_blocks_since_ext_pulse > _ext_timeout_blocks) {
      // External clock stopped: re-arm so the pattern restarts on its next pulse
      _blocks_since_ext_pulse = 0;
      _clock.stop();
      _clock.run();
      _reset_rhythm();
    }
  }
  else {
    _ext_pulses_consumed = _ext_pulses_received;
  }

  _clock.tick(pulse);
}

void String::_on_clock_tick(const bool /*external*/) {
  _clock_tick_counter = (_clock_tick_counter + 1) % kPPQN;
  if (_clock_tick_counter == 0) {
    _beat_pulse = true;
  }
  if (_trigger.Tick() && _pattern.Tick()) {
    _arp.Trigger();
  }
};

COLD_FN void String::_on_arp_note_on(uint8_t key, uint8_t vel) {
  bool is_pad = (key & kPadKeyFlag) != 0;
  uint8_t voice_idx = 0;
  float freq = 220.f;
  float p = 0.f;

  if (is_pad) {
    uint8_t num = key & 0x07;
    if (num >= kVoicesCount) return;
    voice_idx = _is_mono ? 0 : num;
    _vstate[voice_idx].is_midi = false;
    _vstate[voice_idx].bright_y = 0.f;
    auto base_f = _is_arp_on ? _humanized_note_freq(num) : _scale.FreqAt(num);
    freq = base_f * _voice_oct_mult[num];
    p = _pad_pressure[num];
  } else {
    uint8_t note = key & 0x7F;
    uint8_t ch = 0;
    float oct_mult = _current_oct_mult;
    if (auto* m = _find_arp_meta(note)) {
      ch = m->ch;
      oct_mult = m->oct_mult;
    }
    voice_idx = _is_mono ? 0 : _alloc_midi_voice(ch, note);
    auto& vs = _vstate[voice_idx];
    vs.is_midi = true;
    vs.held = false;
    vs.sustained = false;
    vs.midi_ch = ch;
    vs.midi_note = note;
    vs.bright_y = _ch_has_y[ch] ? _ch_y_offset[ch] : 0.f;
    vs.age = ++_voice_age;

    freq = _humanized_midi_freq(_midi_note_to_freq(note) * oct_mult);
    p = static_cast<float>(vel) / 127.0f;
  }

  if (_is_mono) {
    for (size_t i = 1; i < kVoicesCount; i++) {
      _vox[i].Reset();
    }
  }

  float pluck_vel = ((p > 0.05f) ? daisysp::fclamp(sqrtf(p), 0.25f, 1.0f) : 0.85f) * (0.15f + 0.85f * _soft_scale);
  float bow_p = 0.0f;
  if (_exciter_mode == 2) {
    bow_p = _midi_bow_active
      ? _midi_bow_cc
      : ((p > 0.05f) ? (0.24f + 0.36f * daisysp::fclamp(p, 0.0f, 1.0f)) : 0.35f);
  } else if (_exciter_mode == 1) {
    bow_p = _midi_bow_active
      ? _midi_bow_cc
      : ((p > 0.08f) ? daisysp::fclamp(((p - 0.08f) / 0.92f) * 0.50f, 0.20f, 0.70f) : 0.35f);
  }
  bow_p *= (0.25f + 0.75f * _soft_scale);

  _trigger_voice(voice_idx, freq, pluck_vel, bow_p, true);
};

COLD_FN void String::_on_arp_note_off(uint8_t key) {
  bool is_pad = (key & kPadKeyFlag) != 0;
  uint8_t pad_num = key & 0x07;

  if (_is_mono) {
    if (_exciter_mode == 2 || (is_pad && _exciter_mode == 1 && _pad_pressure[pad_num] > 0.08f)) {
      return;
    }
    _vox[0].SetBowPressure(0.0f);
    _vox[0].SetSustain(false);
    return;
  }

  if (is_pad) {
    if (pad_num < kVoicesCount) {
      if (_exciter_mode == 1 && _pad_pressure[pad_num] > 0.08f) return;
      _vox[pad_num].SetBowPressure(0.0f);
      _vox[pad_num].SetSustain(false);
    }
  } else {
    uint8_t note = key & 0x7F;
    for (uint8_t i = 0; i < kVoicesCount; i++) {
      if (_vstate[i].is_midi && _vstate[i].midi_note == note) {
        _vox[i].SetBowPressure(0.0f);
        _vox[i].SetSustain(false);
      }
    }
  }
}

COLD_FN float String::_humanized_note_freq(uint8_t note) {
  auto freq = _scale.FreqAt(note);
  if (_human_note_chance <= 2) return freq;

  auto human_note_chance_dice = _dice(_rand_engine);
  auto note_dice = _dice(_rand_engine);
  auto octave_dice = _dice(_rand_engine);

  if (_human_note_chance < 33) {
    if (human_note_chance_dice < _human_note_chance) {
      return (octave_dice < 50) ? freq * .5f : freq * 2.f;
    }
    return freq;
  }
  else if (_human_note_chance < 66) {
    if (human_note_chance_dice < _human_note_chance) {
      if (note_dice < 50) freq = _scale.Random();
      if (octave_dice < 25) return freq * .5f;
      else if (octave_dice > 75) return freq * 2.f;
      else return freq;
    }
    return freq;
  }
  else {
    if (note_dice < _human_note_chance) freq = _scale.Random();
    if (octave_dice < 20) return freq * 2.f;
    else if (octave_dice > 80) return freq * .5f;
    return freq;
  }
};

COLD_FN float String::_humanized_midi_freq(float base_freq) {
  // Chromatic MIDI notes keep their pitch and only randomize octaves with S34.
  if (_human_note_chance <= 2) return base_freq;

  auto chance_dice = _dice(_rand_engine);
  auto octave_dice = _dice(_rand_engine);

  if (chance_dice < _human_note_chance) {
    return (octave_dice < 50) ? base_freq * 0.5f : base_freq * 2.0f;
  }
  return base_freq;
}

COLD_FN void String::_humanize_and_apply(uint8_t voice_num) {
  if (voice_num >= kVoicesCount) return;
  if (_human_string_chance > 2 && _dice(_rand_engine) < _human_string_chance) {
    auto bright_dice = _dice(_rand_engine);
    auto structure_dice = _dice(_rand_engine);
    auto damping_dice = _dice(_rand_engine);

    // Bipolar variations around center (dice 0..100 -> -50..+50)
    _bright_offset[voice_num] = (static_cast<float>(bright_dice) - 50.f) * 0.003f;
    _struct_offset[voice_num] = (static_cast<float>(structure_dice) - 50.f) * 0.003f;
    _damp_offset[voice_num]   = (static_cast<float>(damping_dice) - 50.f) * 0.002f;
  } else {
    _bright_offset[voice_num] = 0.f;
    _struct_offset[voice_num] = 0.f;
    _damp_offset[voice_num]   = 0.f;
  }
  _apply_voice_brightness(voice_num);
  _vox[voice_num].SetStructure(daisysp::fclamp(_structure + _struct_offset[voice_num], 0.f, 1.f));
  float base_d = _damping * (0.25f + 0.75f * _soft_scale);
  if (_is_dampen_active) {
    base_d *= daisysp::fclamp(1.0f - 1.25f * _dampen_pressure, 0.001f, 1.0f);
  }
  _vox[voice_num].SetDamping(daisysp::fclamp(base_d + _damp_offset[voice_num], 0.f, 0.72f));
};
