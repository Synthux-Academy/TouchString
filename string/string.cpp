#include "string.h"
#include <functional>

using namespace synthux;

// Optimized for size. For code that runs at startup or in the main loop, never in the audio callback.
#define MAIN_LOOP __attribute__((cold))
// Also optimized for size. Runs in the audio callback, but only once per arp step.
#define PER_NOTE __attribute__((cold))

MAIN_LOOP String::String():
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
_last_age             { 0 },
_held_voices          { 0 },
_is_sustain_down      { false },
_is_mpe               { false },
_is_midi_bow_active   { false },
_midi_bow             { 0.f },
_midi_dampen          { 0.f },
_pad_dampen           { 0.f },
_bend_range           { 2, 48 },
_is_dampen_active     { false },
_dampen_pressure      { 0.f },
_clock_tick_counter   { 0 },
_beat_pulse           { false }
{
  _bright_offset.fill(0.f);
  _struct_offset.fill(0.f);
  _damp_offset.fill(0.f);
  _mono_stack.fill(0);
  _voice_oct_mult.fill(1.f);
  _voice_key.fill(kNoKey);
  _voice_age.fill(0);
  _hold_ticks.fill(0);
  for (auto& keys : _midi_key) keys.fill(kNoKey);
  _midi_key_count.fill(0);
  _midi_velocity.fill(0);
  _midi_channel.fill(0);
  _channel_bend.fill(1.f);
  _channel_slide.fill(0.f);
  _voice_channel.fill(0);
  _voice_bend.fill(1.f);
  _voice_slide.fill(0.f);
  _voice_pressure.fill(-1.f);
  _pad_pressure.fill(0.f);
  _reverb_in.fill(0.f);
  _reverb_out.fill(0.f);
  _bus.fill(0.f);
};

MAIN_LOOP void String::SetMono(const bool mono) {
  if (_is_mono != mono) {
    _is_mono = mono;
    _mono_stack_size = 0;
    _held_voices = 0;
    _voice_key.fill(kNoKey);
    for (auto& v : _vox) {
      v.Reset();
    }
  }
}

MAIN_LOOP void String::Init(const float sample_rate, const float buffer_size) {
  using namespace std::placeholders;

  _clock.init(static_cast<uint32_t>(1e6f * buffer_size / sample_rate), kPPQN);
  _clock.set_ppqn_in(kPPQNExtern);
  _clock.set_tempo(_bpm);
  auto on_clock = std::bind(&String::_on_clock_tick, this, _1);
  _clock.set_on_tick(on_clock);
  // No external clock pulse for 1 s => consider the clock gone
  _ext_timeout_blocks = static_cast<uint32_t>(sample_rate / buffer_size);

  _latch.set_callbacks(this, _on_latch_note_on, _on_latch_note_off);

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

MAIN_LOOP void String::SetLatch(const bool on) {
    _latch.set_on(on);
    if (_is_arp_on && !_arp.HasNote()) Reset();
};

void String::SetBpm(const float bpm) {
  _bpm = daisysp::fclamp(bpm, kBpmMin, kBpmMax);
  // Realign the beat phase to the tap (applied in _process_clock)
  _tempo_sync_request = true;
  _beat_pulse = true;
}

MAIN_LOOP void String::SetScaleIndex(const uint8_t index) {
  _scale.SetScaleIndex(index);
  for (size_t i = 0; i < kVoicesCount; i++) {
    if (IsVoiceMidi(i)) continue;
    _vox[i].SetFreq(_scale.FreqAt(i) * _voice_oct_mult[i]);
  }
}

MAIN_LOOP void String::SetTransp(const float value) {
  float new_mult = _scale.TransMult(value);
  if (fabsf(new_mult - _trans_mult) < 0.0005f) return;
  _trans_mult = new_mult;
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetMult(_trans_mult);
  }
}

MAIN_LOOP void String::_update_damping() {
  float base_d = _damping * (0.25f + 0.75f * _soft_scale);
  if (_is_dampen_active) {
    float choke = daisysp::fclamp(1.0f - 1.25f * _dampen_pressure, 0.001f, 1.0f);
    base_d *= choke;
  }
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetDamping(daisysp::fclamp(base_d + _damp_offset[i], 0.f, kMaxDamping));
  }
}

MAIN_LOOP void String::SetDampenPad(const bool active, const float pressure) {
  _pad_dampen = active ? pressure : 0.0f;
  _update_dampen();
}

// The pad and CC 80 both dampen, the stronger one counts.
MAIN_LOOP void String::_update_dampen() {
  const float pressure = fmaxf(_pad_dampen, _midi_dampen);
  const bool active = pressure > 0.0f;
  if (!active && !_is_dampen_active) return;
  _is_dampen_active = active;
  _dampen_pressure = pressure;
  _update_damping();
  if (pressure > 0.40f) {
    for (auto& v : _vox) {
      v.SetBowPressure(0.0f);
      v.SetSustain(false);
    }
  }
}

MAIN_LOOP void String::SetBrightness(const float value) {
  if (fabsf(value - _brightness) < 0.0005f) return;
  _brightness = value;
  for (size_t i = 0; i < kVoicesCount; i++) _update_brightness(i);
}

PER_NOTE void String::_update_brightness(const uint8_t voice_num) {
  const float value = _brightness + _bright_offset[voice_num] + _voice_slide[voice_num];
  _vox[voice_num].SetBrightness(daisysp::fclamp(value, 0.f, 1.f));
}

MAIN_LOOP void String::SetStructure(const float value) {
  if (fabsf(value - _structure) < 0.0005f) return;
  _structure = value;
  for (size_t i = 0; i < kVoicesCount; i++) {
    _vox[i].SetStructure(daisysp::fclamp(value + _struct_offset[i], 0.f, 1.f));
  }
}

MAIN_LOOP void String::SetDamping(const float value) {
  float new_d = value * .7f;
  if (fabsf(new_d - _damping) < 0.0005f) return;
  _damping = new_d;
  _update_damping();
}

MAIN_LOOP void String::SetVoicePressure(const uint8_t voice_num, const float pressure) {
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

MAIN_LOOP void String::NoteOn(const uint8_t num, const float velocity) {
  if (num >= kVoicesCount) return;
  const float eff_vel = velocity * (0.15f + 0.85f * _soft_scale);
  _pad_pressure[num] = eff_vel;
  _voice_oct_mult[num] = _current_oct_mult;
  _key_on(kPadKey | num, eff_vel);
}

MAIN_LOOP void String::NoteOff(const uint8_t num) {
  if (num >= kVoicesCount) return;
  _pad_pressure[num] = 0.0f;
  if (!IsVoiceMidi(num)) _vox[num].SetAftertouch(0.0f);
  _key_off(kPadKey | num);
}

MAIN_LOOP void String::MidiNoteOn(const uint8_t channel, const uint8_t note, const uint8_t velocity) {
  MidiNoteOff(channel, note); // a repeated note-on without a note-off

  // Octave shift, as far as it stays inside the MIDI range
  uint8_t key = note;
  for (float m = _current_oct_mult; m > 1.5f && key < 116; m *= 0.5f) key += 12;
  for (float m = _current_oct_mult; m < 0.75f && key > 11; m *= 2.0f) key -= 12;

  _midi_key[channel][note] = key;
  _midi_key_count[key]++;
  _midi_velocity[key] = velocity;
  _midi_channel[key] = MidiZoneChannel(channel);
  _key_on(key, _key_pressure(key) * (0.15f + 0.85f * _soft_scale));
}

MAIN_LOOP void String::MidiNoteOff(const uint8_t channel, const uint8_t note) {
  const uint8_t key = _midi_key[channel][note];
  if (key == kNoKey) return;
  _midi_key[channel][note] = kNoKey;
  const bool is_last = --_midi_key_count[key] == 0;
  if (_is_sustain_down) return;
  // With MPE the same pitch on two channels plays two strings. Mono and arp hold a pitch once.
  const bool is_own_voice = _is_mpe && !_is_mono && !_is_arp_on;
  if (is_last || is_own_voice) _key_off(key, MidiZoneChannel(channel));
}

MAIN_LOOP void String::SetMidiSustain(const bool down) {
  if (_is_sustain_down == down) return;
  _is_sustain_down = down;
  if (down) return;
  if (_is_arp_on || _is_mono) {
    for (uint8_t key = 0; key < kPadKey; key++) {
      if (_midi_key_count[key] == 0) _key_off(key);
    }
    return;
  }
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_is_voice_held(i) && IsVoiceMidi(i) && !_is_voice_key_down(i)) _release_voice(i);
  }
}

MAIN_LOOP bool String::_is_voice_key_down(const uint8_t voice_num) const {
  const uint8_t key = _voice_key[voice_num];
  if (!_is_mpe) return _midi_key_count[key] > 0;
  for (const uint8_t k : _midi_key[_voice_channel[voice_num]]) {
    if (k == key) return true;
  }
  return false;
}

MAIN_LOOP void String::SetMpe(const bool on) {
  _bend_range = { 2, 48 };
  if (_is_mpe == on) return;
  AllNotesOff();
  ResetMidiControllers();
  _is_mpe = on;
}

MAIN_LOOP void String::MidiPitchBend(const uint8_t channel, const int16_t value) {
  const uint8_t ch = MidiZoneChannel(channel);
  const float bend = powf(2.f, value * _bend_range[ch > 0] / (8192.f * 12.f));
  _channel_bend[ch] = bend;
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (ch > 0) {
      if (_voice_channel[i] != ch || !_is_voice_held(i)) continue;
      _voice_bend[i] = bend;
    }
    _update_bend(i);
  }
}

MAIN_LOOP void String::SetMidiBendRange(const uint8_t channel, const uint8_t semitones) {
  _bend_range[MidiZoneChannel(channel) > 0] = std::min<uint8_t>(semitones, 96);
}

MAIN_LOOP void String::MidiPressure(const uint8_t channel, const float value) {
  const uint8_t ch = MidiZoneChannel(channel);
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_voice_channel[i] == ch) _voice_pressure[i] = value;
  }
}

MAIN_LOOP void String::MidiNotePressure(const uint8_t channel, const uint8_t note, const float value) {
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_voice_key[i] == _midi_key[channel][note]) _voice_pressure[i] = value;
  }
}

MAIN_LOOP void String::MidiSlide(const uint8_t channel, const float offset) {
  _channel_slide[channel] = offset;
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_voice_channel[i] != channel || !_is_voice_held(i)) continue;
    _voice_slide[i] = offset;
    _update_brightness(i);
  }
}

MAIN_LOOP void String::SetMidiBow(const float value) {
  // Hosts often send a 0 at startup, which must not silence the bow
  if (value > 0.f) _is_midi_bow_active = true;
  _midi_bow = value;
}

MAIN_LOOP void String::SetMidiDampen(const float value) {
  _midi_dampen = value;
  _update_dampen();
}

MAIN_LOOP void String::ResetMidiControllers() {
  SetMidiSustain(false);
  SetMidiDampen(0.f);
  _is_midi_bow_active = false;
  _midi_bow = 0.f;
  _channel_bend.fill(1.f);
  _channel_slide.fill(0.f);
  _voice_bend.fill(1.f);
  _voice_slide.fill(0.f);
  _voice_pressure.fill(-1.f);
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    _update_bend(i);
    _update_brightness(i);
  }
}

MAIN_LOOP void String::AllNotesOff() {
  for (auto& keys : _midi_key) keys.fill(kNoKey);
  _midi_key_count.fill(0);
  Reset();
}

MAIN_LOOP void String::ProcessMidiVoices() {
  const float scale = 0.25f + 0.75f * _soft_scale;
  if (_is_arp_on) {
    if (!_is_midi_bow_active || _exciter_mode == 0) return;
    for (uint8_t i = 0; i < kVoicesCount; i++) {
      if (_vox[i].IsBowing()) SetVoicePressure(i, _midi_bow * scale);
    }
    return;
  }

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (!_is_voice_held(i) || !IsVoiceMidi(i)) continue;
    const float live = fmaxf(_voice_pressure[i], _is_midi_bow_active ? _midi_bow : -1.f);
    if (_exciter_mode == 0) {
      if (live >= 0.f) _vox[i].SetMidiAftertouch(live);
      continue;
    }

    float pressure = _key_pressure(_voice_key[i]);
    const bool is_pluck_bow = _exciter_mode == 1;
    if (is_pluck_bow) {
      // The bow follows ~20 ms after the pluck, as on the pads
      if (_hold_ticks[i] < 5) { _hold_ticks[i]++; pressure = 0.f; }
      pressure *= 0.65f;
    }
    if (live >= 0.f) {
      const float live_pressure = is_pluck_bow ? live * 0.85f : live;
      // MPE and the bow CCs replace the velocity, keyboard aftertouch only adds to it
      const bool is_replacing = _is_midi_bow_active || _voice_channel[i] > 0;
      pressure = is_replacing ? live_pressure : fmaxf(pressure, live_pressure);
    }
    SetVoicePressure(i, pressure * scale);
    SetVoiceSustain(i, pressure > 0.001f);
  }
}

MAIN_LOOP void String::_key_on(const uint8_t key, const float velocity) {
  if (_is_arp_on) {
    if (!_is_midi_key(key)) _held_voices |= 1 << (key & ~kPadKey);
    _latch.note_on(key);
    if (!_arp.HasNote()) Reset();
    return;
  }

  if (_is_mono) {
    // Last-note priority
    _mono_remove(key);
    if (_mono_stack_size == kNotesCount) _mono_remove(_mono_stack[0]);
    _mono_stack[_mono_stack_size++] = key;
  }

  const uint8_t v = _voice_for(key);
  _assign_voice(v, key);
  _held_voices |= 1 << v;
  _hold_ticks[v] = 0;

  auto& vox = _vox[v];
  const float freq = _key_freq(key);
  vox.SetMult(_trans_mult, false);
  _humanize_and_apply(v);

  if (_exciter_mode == 2) {
    // Mono glides to the new note. A voice taken over by a MIDI note must not.
    if (!_is_mono && _is_midi_key(key)) vox.SetSustain(false);
    vox.SetFreq(freq);
    vox.SetBowPressure(velocity);
    return;
  }
  // In mono Pluck + Bow the bow keeps going under the new pluck
  if (!_is_mono || _exciter_mode == 0) {
    vox.SetSustain(false);
    vox.SetBowPressure(0.0f);
  }
  vox.NoteOn(freq, velocity);
}

// Does nothing if the key isn't sounding.
MAIN_LOOP void String::_key_off(const uint8_t key, const uint8_t channel) {
  if (_is_arp_on) {
    if (!_is_midi_key(key)) _held_voices &= ~(1 << (key & ~kPadKey));
    if (!_latch.is_held(key)) return;
    _latch.note_off(key);
    if (!_arp.HasNote()) Reset();
    return;
  }

  if (_is_mono) {
    if (!_mono_remove(key) && _is_midi_key(key)) return;
    auto& vox = _vox[0];
    if (_mono_stack_size == 0) {
      _release_voice(0);
      return;
    }

    // Return to the previous held note without plucking it again
    const uint8_t prev_key = _mono_stack[_mono_stack_size - 1];
    const float slide = _voice_slide[0];
    _assign_voice(0, prev_key);
    if (slide != _voice_slide[0]) _update_brightness(0);
    float pressure = _key_pressure(prev_key);
    if (!_is_midi_key(prev_key) && pressure < 0.2f) pressure = 0.6f;
    if (_exciter_mode == 1) pressure *= 0.65f;
    if (_exciter_mode == 2 || (_exciter_mode == 1 && vox.IsBowing())) {
      vox.SetFreq(_key_freq(prev_key));
      vox.SetBowPressure(pressure);
    } else if (_exciter_mode == 1 && _is_midi_key(prev_key)) {
      vox.SetFreq(_key_freq(prev_key)); // ProcessMidiVoices() bows it next
    }
    return;
  }

  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_voice_key[i] == key && _voice_channel[i] == channel && _is_voice_held(i)) _release_voice(i);
  }
}

MAIN_LOOP void String::_release_voice(const uint8_t voice_num) {
  _held_voices &= ~(1 << voice_num);
  _vox[voice_num].SetSustain(false);
  _vox[voice_num].SetBowPressure(0.0f);
  _vox[voice_num].SetAftertouch(0.0f);
}

MAIN_LOOP bool String::_mono_remove(const uint8_t key) {
  uint8_t i = 0;
  while (i < _mono_stack_size && _mono_stack[i] != key) i++;
  if (i == _mono_stack_size) return false;
  _mono_stack_size--;
  for (; i < _mono_stack_size; i++) _mono_stack[i] = _mono_stack[i + 1];
  return true;
}

PER_NOTE float String::_key_freq(const uint8_t key) {
  if (_is_midi_key(key)) return 440.f * powf(2.f, (key - 69) / 12.f);
  const uint8_t pad = key & ~kPadKey;
  return _scale.FreqAt(pad) * _voice_oct_mult[pad];
}

float String::_key_pressure(const uint8_t key) const {
  return _is_midi_key(key) ? _midi_velocity[key] / 127.f : _pad_pressure[key & ~kPadKey];
}

PER_NOTE void String::_assign_voice(const uint8_t voice_num, const uint8_t key) {
  const uint8_t ch = _is_midi_key(key) ? _midi_channel[key] : 0;
  _voice_key[voice_num] = key;
  _voice_age[voice_num] = ++_last_age;
  _voice_channel[voice_num] = ch;
  _voice_pressure[voice_num] = -1.f;
  _voice_slide[voice_num] = _channel_slide[ch];
  _voice_bend[voice_num] = ch > 0 ? _channel_bend[ch] : 1.f;
  _update_bend(voice_num);
}

// Pads always play their own string. A MIDI note takes, in this order: the string that
// played it last, a silent one, the oldest released one, the oldest held one.
PER_NOTE uint8_t String::_voice_for(const uint8_t key) {
  if (_is_mono) return 0;
  if (!_is_midi_key(key)) return key & ~kPadKey;

  uint8_t best = 0;
  uint32_t best_rank = 0;
  for (uint8_t i = 0; i < kVoicesCount; i++) {
    if (_voice_key[i] == key && _voice_channel[i] == _midi_channel[key]) return i;
    uint32_t rank = (_last_age - _voice_age[i]) & 0x3FFFFFFF;
    if (!_is_voice_held(i)) rank |= _vox[i].IsActive() ? 0x40000000 : 0x80000000;
    if (rank > best_rank) { best_rank = rank; best = i; }
  }
  return best;
}

MAIN_LOOP void String::Reset() {
  _trigger.Reset();
  _pattern.Reset();
  _arp.Clear();
  _latch.clear();
  _mono_stack_size = 0;
  _held_voices = 0;
  _voice_oct_mult.fill(_current_oct_mult);
  _bright_offset.fill(0.f);
  _struct_offset.fill(0.f);
  _damp_offset.fill(0.f);
  _bus_env = 0.f;
  for (auto& v : _vox) {
    v.SetSustain(false);
    v.SetBowPressure(0.0f);
    v.SetAftertouch(0.0f);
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

    // Level loud chords before the overdrive (shared by both channels, so the stereo image holds).
    // Attack ~0.3 ms, release ~50 ms, gain reduction starts at 0.35.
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

void String::_on_latch_note_on(void* self, uint8_t key) {
  static_cast<String*>(self)->_arp.NoteOn(key, 127);
}
void String::_on_latch_note_off(void* self, uint8_t key) {
  static_cast<String*>(self)->_arp.NoteOff(key);
}

PER_NOTE void String::_on_arp_note_on(uint8_t key, uint8_t /*vel*/) {
  const uint8_t voice_idx = _voice_for(key);
  _assign_voice(voice_idx, key);
  if (_is_mono) {
    for (size_t i = 1; i < kVoicesCount; i++) {
      _vox[i].Reset();
    }
  }
  _vox[voice_idx].SetMult(_trans_mult, false);
  float freq;
  if (_is_midi_key(key)) {
    freq = _humanized_midi_freq(key);
  } else {
    const uint8_t num = key & ~kPadKey;
    freq = (_is_arp_on ? _humanized_note_freq(num) : _scale.FreqAt(num)) * _voice_oct_mult[num];
  }
  _humanize_and_apply(voice_idx);
  const float p = _key_pressure(key);

  if (_exciter_mode == 2) {
    // Pure Bow mode: musical, singing stick-slip bowing excitation.
    // Moderate, warm bow pressure (0.35 default when latched, scaling gently 0.24-0.60 with touch)
    // without harsh over-pressing or helicopter chopping noise.
    float bow_p = (p > 0.05f) ? (0.24f + 0.36f * daisysp::fclamp(p, 0.0f, 1.0f)) : 0.35f;
    bow_p *= (0.25f + 0.75f * _soft_scale);
    _vox[voice_idx].SetFreq(freq);
    _vox[voice_idx].SetBowPressure(bow_p);
    _vox[voice_idx].SetSustain(true);
  } else if (_exciter_mode == 1) {
    // Pluck + Bow mode: full pluck strike + warm bowed sustain cushion
    float pluck_vel = (p > 0.05f) ? daisysp::fclamp(sqrtf(p), 0.25f, 1.0f) : 0.85f;
    pluck_vel *= (0.15f + 0.85f * _soft_scale);
    _vox[voice_idx].NoteOn(freq, pluck_vel);
    float bow_p = (p > 0.08f) ? daisysp::fclamp(((p - 0.08f) / 0.92f) * 0.50f, 0.20f, 0.70f) : 0.35f;
    bow_p *= (0.25f + 0.75f * _soft_scale);
    _vox[voice_idx].SetBowPressure(bow_p);
    _vox[voice_idx].SetSustain(true);
  } else {
    // Pure Pluck mode: crisp pluck strike, zero bow pressure
    float pluck_vel = (p > 0.05f) ? daisysp::fclamp(sqrtf(p), 0.25f, 1.0f) : 0.85f;
    pluck_vel *= (0.15f + 0.85f * _soft_scale);
    _vox[voice_idx].SetSustain(false);
    _vox[voice_idx].SetBowPressure(0.0f);
    _vox[voice_idx].NoteOn(freq, pluck_vel);
  }
};

PER_NOTE void String::_on_arp_note_off(uint8_t key) {
  const uint8_t num = key & ~kPadKey;
  const bool is_pad = !_is_midi_key(key) && num < kVoicesCount;
  const bool is_pad_held = is_pad && _pad_pressure[num] > 0.08f;
  if (_is_mono) {
    if (_exciter_mode == 2 || (_exciter_mode == 1 && is_pad_held)) {
      // In Bow mode or sustained Pluck+Bow when physically holding pad: sustain bow across steps!
      return;
    }
    _vox[0].SetBowPressure(0.0f);
    _vox[0].SetSustain(false);
  } else {
    // Voice is physically held down by finger: do not kill bow sustain on note-off!
    if (_exciter_mode == 1 && is_pad_held) return;
    for (uint8_t i = 0; i < kVoicesCount; i++) {
      // A pad ends its own string, unless a MIDI note has taken it over
      const bool is_own = is_pad ? (i == num && !IsVoiceMidi(i)) : _voice_key[i] == key;
      if (!is_own) continue;
      _vox[i].SetBowPressure(0.0f);
      _vox[i].SetSustain(false);
    }
  }
}

PER_NOTE float String::_humanized_note_freq(uint8_t note) {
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
    return freq; // 60% of freq passes through unchanged
  }
};

// MIDI notes keep their pitch class: S34 only adds octave jumps.
PER_NOTE float String::_humanized_midi_freq(uint8_t key) {
  const float freq = _key_freq(key);
  if (_human_note_chance <= 2 || _dice(_rand_engine) >= _human_note_chance) return freq;
  return (_dice(_rand_engine) < 50) ? freq * .5f : freq * 2.f;
}

PER_NOTE void String::_humanize_and_apply(uint8_t voice_num) {
  if (voice_num >= kVoicesCount) return;
  if (_human_string_chance > 2) {
    auto chance_dice = _dice(_rand_engine);
    if (chance_dice < _human_string_chance) {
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
  } else {
    _bright_offset[voice_num] = 0.f;
    _struct_offset[voice_num] = 0.f;
    _damp_offset[voice_num]   = 0.f;
  }
  _update_brightness(voice_num);
  _vox[voice_num].SetStructure(daisysp::fclamp(_structure + _struct_offset[voice_num], 0.f, 1.f));
  float base_d = _damping * (0.25f + 0.75f * _soft_scale);
  if (_is_dampen_active) {
    base_d *= daisysp::fclamp(1.0f - 1.25f * _dampen_pressure, 0.001f, 1.0f);
  }
  _vox[voice_num].SetDamping(daisysp::fclamp(base_d + _damp_offset[voice_num], 0.f, kMaxDamping));
};
