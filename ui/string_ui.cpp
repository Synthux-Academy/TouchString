#include "string_ui.h"
#include "daisysp.h"
#include "config.h"

using namespace synthux;
using namespace daisy;
using namespace daisysp;

float norm(const uint8_t value) {
    return static_cast<float>(value) / 127.f;
};

#define UI_COLD __attribute__((optimize("Os")))

UI_COLD void StringUI::Init(daisy::DaisySeed& hw) {
    // Callbacks ................................................
    using namespace std::placeholders;
    auto on_touch = std::bind(&StringUI::_on_pad_touch, this, _1);
    auto on_release = std::bind(&StringUI::_on_pad_release, this, _1);
    _touch.pads().SetOnTouch(on_touch);
    _touch.pads().SetOnRelease(on_release);

    _pattern_value.Set(1.f);
    _shift_value.Set(0.f);
    _drive_value.Set(0.f);
    _in_vol_value.Set(0.f);

    _octave_shift = 0;
    _update_octave();

    // Initialize MIDI //////////////////////////////////////////
    /////////////////////////////////////////////////////////////
    #ifdef USB_MIDI
    daisy::MidiUsbHandler::Config midi_cfg;
    _midi.Init(midi_cfg);
    #endif
};

UI_COLD void StringUI::Process(DaisySeed& hw) {
    #ifdef USB_MIDI
    _process_midi();
    #endif

    // Process touch ////////////////////////////////////////////
    /////////////////////////////////////////////////////////////
    _touch.Process();
    _is_to_touched = _touch.pads().IsTouched(10);
    _is_ch_touched = _touch.pads().IsTouched(11);
    // Recalibration clears pad state without release callbacks
    if (!_touch.pads().IsTouched(kFirstNotePad)) _is_ext_sync_pad_held = false;

    // Baseline Recalibration: Touch both modifier pads (P10 & P11) simultaneously for ~0.5s
    if (_is_to_touched && _is_ch_touched) {
        _recal_counter++;
        if (_recal_counter > 120 && !_recal_latched) {
            _recal_latched = true;
            _touch.pads().Recalibrate();
            _trigger_blink_pattern(3, 8, 8); // 3 rapid blinks confirm recalibration
        }
    } else {
        _recal_counter = 0;
        _recal_latched = false;
    }

    if (_is_first_run) {
        _is_first_run = false;
        auto initial_s36 = _touch.knobs().s36().Process();
        _drive_value.SetTracking(initial_s36);
        _string.SetDrive(initial_s36);

        auto initial_s33 = _touch.knobs().s33().Process();
        _pattern_value.SetTracking(initial_s33);
        _string.SetPattern(initial_s33);

        auto initial_s35 = _touch.knobs().s35().Process();
        _human_string_value.SetTracking(initial_s35);
        _string.SetHumanStringChance(initial_s35);

        _brightness_value.SetTracking(_touch.knobs().s30().Process());
        _transp_value.SetTracking(_touch.knobs().s31().Process());
        _structure_value.SetTracking(_touch.knobs().s32().Process());
        _note_chance_value.SetTracking(_touch.knobs().s34().Process());
        _damping_value.SetTracking(_touch.knobs().s37().Process());
    }

    // Arpeggiator (Switch 2 / Right switch) .....................
    auto switch_value = _touch.switches().A();

    // Exciter mode (Switch 1 / Left switch) .....................
    auto exciter_switch = _touch.switches().B();
    if (exciter_switch == daisy::Switch3::POS_UP) {
        _exciter_mode = 0; // Pluck
    } else if (exciter_switch == daisy::Switch3::POS_DOWN) {
        _exciter_mode = 2; // Bow
    } else {
        _exciter_mode = 1; // Pluck + Bow on hold
    }
    _string.SetExciterMode(_exciter_mode);

    // Arpeggiator (Switch 2 / Right switch) .....................
    bool is_arp_on = switch_value != daisy::Switch3::POS_DOWN;
    bool arp_just_enabled = is_arp_on && !_was_arp_on;
    _was_arp_on = is_arp_on;

    _string.SetLatch(switch_value == daisy::Switch3::POS_UP);
    _string.SetArpOn(is_arp_on);

    if (arp_just_enabled) {
        for (uint8_t i = 0; i < 7; i++) {
            uint16_t p_idx = i + kFirstNotePad;
            if (_is_note_pad_touched(i)) {
                _string.NoteOn(i, _touch.pads().Velocity(p_idx));
            }
        }
    }

    // String Dampen Pad (P01)
    bool p01_touched = _touch.pads().IsTouched(1);
    bool ch_touched = _is_ch_touched || _touch.pads().IsTouched(11);
    if (p01_touched && !ch_touched) {
        float p01_press = _touch.pads().Pressure(1);
        _string.SetDampenPad(true, p01_press);
    } else {
        _string.SetDampenPad(false, 0.0f);
    }

    // Continuous pressure handling for bowing / hold ...........
    if (!ch_touched) {
        int8_t active_mono = _string.IsMono() ? _string.ActiveMonoPad() : -1;
        float mono_bow_p = 0.0f;
        float active_mono_press = 0.0f;

        for (uint8_t i = 0; i < 7; i++) {
            uint16_t p_idx = i + kFirstNotePad;
            bool touched = _is_note_pad_touched(i);
            float press = touched ? _touch.pads().Pressure(p_idx) : 0.0f;
            _string.SetPadPressure(i, press);

            float voice_bow_p = 0.0f;
            if (_exciter_mode == 2) {
                if (!is_arp_on) {
                    voice_bow_p = press;
                }
            } else if (_exciter_mode == 1) {
                if (touched) {
                    _hold_ticks[i]++;
                    if (_hold_ticks[i] > 5 && press > 0.08f) {
                        float bow_amt = (press - 0.08f) / 0.92f;
                        voice_bow_p = daisysp::fclamp(bow_amt * 0.70f, 0.0f, 0.85f);
                    }
                } else {
                    _hold_ticks[i] = 0;
                }
            }

            if (_exciter_mode != 0 && touched && _string.IsMidiBowActive()) {
                float midi_bow = _string.MidiBowCC();
                if (midi_bow > voice_bow_p) voice_bow_p = midi_bow;
            }

            if (!_string.IsMono()) {
                if (touched || !_string.IsVoiceMidi(i)) {
                    if (!is_arp_on || _exciter_mode == 1) {
                        _string.SetVoicePressure(i, voice_bow_p);
                        _string.SetVoiceSustain(i, voice_bow_p > 0.001f);
                    }
                    if (_exciter_mode == 0) {
                        _string.SetVoiceAftertouch(i, press);
                    }
                }
            } else {
                if (active_mono == i) {
                    active_mono_press = press;
                    mono_bow_p = voice_bow_p;
                }
            }
        }

        if (_string.IsMono() && !_string.IsMonoMidi()) {
            if (!is_arp_on || _exciter_mode == 1) {
                _string.SetVoicePressure(0, mono_bow_p);
                _string.SetVoiceSustain(0, mono_bow_p > 0.001f);
            }
            _string.SetVoiceAftertouch(0, (_exciter_mode == 0 && active_mono >= 0) ? active_mono_press : 0.0f);
        }
    }

    _string.ProcessMidiVoices();

    // Single-layer knobs are always active; after a MIDI CC Set()
    // they only take over again once physically moved.
    // Pitch (real-time) ..........................................
    _string.SetTransp(_transp_value.Process(_touch.knobs().s31().Process(), true));

    // Timbre (real-time) .........................................
    _string.SetDamping(_damping_value.Process(_touch.knobs().s37().Process(), true));
    _string.SetStructure(_structure_value.Process(_touch.knobs().s32().Process(), true));
    _string.SetBrightness(_brightness_value.Process(_touch.knobs().s30().Process(), true));

    // Note randomization (arp only) ..............................
    _string.SetHumanNoteChance(_note_chance_value.Process(_touch.knobs().s34().Process(), true));

    // Human string chance <-> reverb mix .........................
    auto human_verb_knob_value = _touch.knobs().s35().Process();
    auto verb_stage = _verb_value.Process(human_verb_knob_value, _is_to_touched);
    auto human_string_raw = _human_string_value.Process(human_verb_knob_value, !_is_to_touched);
    _string.SetHumanStringChance(human_string_raw);
    _string.SetReverbMix(verb_stage);

    // Pattern density <-> pattern shift ..........................
    auto pattern_shift_value = _touch.knobs().s33().Process();
    auto pattern_amt = _pattern_value.Process(pattern_shift_value, !_is_to_touched);
    auto shift_amt = _shift_value.Process(pattern_shift_value, _is_to_touched);
    _string.SetPattern(pattern_amt);
    _string.SetPatternShift(shift_amt);

    // Drive / volume compensation <-> External Input Volume (shifted with TO) ....
    auto drive_fader_value = _touch.knobs().s36().Process();
    auto drive_amt = _drive_value.Process(drive_fader_value, !_is_to_touched);
    auto in_vol_amt = _in_vol_value.Process(drive_fader_value, _is_to_touched);
    _string.SetDrive(drive_amt);
    _string.SetInputVolume(in_vol_amt);

    if (_string.CheckBeatPulse()) {
        _beat_pulse_timer = 6; // ~24ms beat pulse
    } else if (_beat_pulse_timer > 0) {
        _beat_pulse_timer--;
    }

    bool led_state = false;
    if (_blink_pulses_remaining > 0) {
        if (_blink_is_on) {
            led_state = true;
            if (--_blink_pulse_timer == 0) {
                _blink_is_on = false;
                _blink_pulse_timer = _blink_off_ticks;
                if (_blink_off_ticks == 0) {
                    _blink_pulses_remaining--;
                }
            }
        } else {
            led_state = false;
            if (--_blink_pulse_timer == 0) {
                _blink_pulses_remaining--;
                if (_blink_pulses_remaining > 0) {
                    _blink_is_on = true;
                    _blink_pulse_timer = _blink_on_ticks;
                }
            }
        }
    } else {
        if (_string.IsLatched()) {
            // Latched: Solid ON, dips OFF on each beat pulse
            led_state = (_beat_pulse_timer == 0);
        } else if (is_arp_on) {
            // Momentary Arp: Pulses ON on each beat pulse
            led_state = (_beat_pulse_timer > 0);
        } else {
            led_state = false;
        }
    }
    hw.SetLed(led_state);
};

UI_COLD void StringUI::_on_pad_touch(uint16_t pad) {
    // Scale, Tempo & Octave
    if (pad == 0) {
        if (_is_to_touched) {
            _string.SlowDown();
            _trigger_blink_pattern(1, 8, 0);
        } else if (_is_ch_touched) {
            _prev_scale();
        } else {
            if (_touch.pads().IsTouched(2)) {
                _octave_reset();
            } else {
                _octave_down();
            }
        }
        return;
    }
    if (pad == 2) {
        if (_is_to_touched) {
            _string.SpeedUp();
            _trigger_blink_pattern(1, 8, 0);
        } else if (_is_ch_touched) {
            _next_scale();
        } else {
            if (_touch.pads().IsTouched(0)) {
                _octave_reset();
            } else {
                _octave_up();
            }
        }
        return;
    }
    if (pad == 1) {
        if (_touch.pads().IsTouched(11) || _is_ch_touched) {
            _string.ToggleMono();
            if (_string.IsMono()) {
                _trigger_blink_pattern(2, 10, 10); // Double blink = Mono
            } else {
                _trigger_blink_pattern(1, 28, 0);  // Single long blink = Poly
            }
        }
        return;
    }
    if (pad == 10) {
        uint32_t now = daisy::System::GetNow();
        uint32_t interval = now - _last_to_touch_time;
        _last_to_touch_time = now;
        if (interval >= 250 && interval <= 1500) {
            float bpm = 60000.0f / static_cast<float>(interval);
            _string.SetBpm(bpm);
            _trigger_blink_pattern(1, 12, 0); // instant flash acknowledging tap
        }
        return;
    }
    if (pad == 11) {
        return;
    }

    if (pad < kFirstNotePad || pad >= kFirstNotePad + String::kVoicesCount) return;
    if (_touch.pads().IsTouched(11) || _is_ch_touched) {
        _set_scale(pad - kFirstNotePad);
        return;
    }
    if (pad == kFirstNotePad && (_touch.pads().IsTouched(10) || _is_to_touched)) {
        // TO + P03: toggle external (MIDI) clock sync
        _is_ext_sync_pad_held = true;
        _string.ToggleExternalClock();
        if (_string.IsExternalClock()) {
            _trigger_blink_pattern(4, 5, 5);  // 4 quick blinks = External sync ON
        } else {
            _trigger_blink_pattern(1, 50, 0); // 1 long blink = Internal clock
        }
        return;
    }
    auto note_num = pad - kFirstNotePad;
    // In Bow mode, continuous pressure directly seeds bowing so feather touches swell smoothly from zero
    float vel = (_exciter_mode == 2) ? _touch.pads().Pressure(pad) : _touch.pads().Velocity(pad);
    _hold_ticks[note_num] = 0;
    _string.NoteOn(note_num, vel);
};

void StringUI::_on_pad_release(uint16_t pad) {
    if (pad == 1) {
        _string.SetDampenPad(false, 0.0f);
        return;
    }
    if (pad < kFirstNotePad || pad >= kFirstNotePad + String::kVoicesCount) return;
    if (pad == kFirstNotePad && _is_ext_sync_pad_held) {
        _is_ext_sync_pad_held = false;
        return;
    }
    auto note_num = pad - kFirstNotePad;
    _hold_ticks[note_num] = 0;
    _string.NoteOff(note_num);
};

#ifdef USB_MIDI
UI_COLD void StringUI::_process_midi() {
    _midi.Listen();
    while(_midi.HasEvents()) {
        auto msg = _midi.PopEvent();
        switch(msg.type) {
            case SystemRealTime: {
                if (msg.srt_type == TimingClock) {
                    _string.PushExternalClockPulse();
                }
            }
            break;

            case NoteOn: {
                auto n = msg.AsNoteOn();
                _string.MidiNoteOn(n.channel, n.note, n.velocity);
            }
            break;

            case NoteOff: {
                auto n = msg.AsNoteOff();
                _string.MidiNoteOff(n.channel, n.note);
            }
            break;

            case PitchBend: {
                auto pb = msg.AsPitchBend();
                _string.MidiPitchBend(pb.channel, static_cast<float>(pb.value) / 8192.0f);
            }
            break;

            case ChannelPressure: {
                auto cp = msg.AsChannelPressure();
                _string.MidiChannelPressure(cp.channel, norm(cp.pressure));
            }
            break;

            case PolyphonicKeyPressure: {
                auto pkp = msg.AsPolyphonicKeyPressure();
                _string.MidiPolyPressure(pkp.channel, pkp.note, norm(pkp.pressure));
            }
            break;

            case ChannelMode: {
                if (msg.cm_type == AllNotesOff || msg.cm_type == AllSoundOff) {
                    _string.Reset();
                } else if (msg.cm_type == ResetAllControllers) {
                    _string.ResetMidiControllers();
                }
            }
            break;

            case ControlChange: {
                auto ctrl_msg = msg.AsControlChange();
                uint8_t ch = ctrl_msg.channel & 0x0F;
                uint8_t zone = (ch == 0) ? 0 : 1;
                auto num = ctrl_msg.control_number;
                auto norm_value = norm(ctrl_msg.value);

                switch (num) {
                    case 1:
                    case 2:
                    case 11:
                        if (ch == 0) _string.SetMidiBowCC(norm_value);
                        break;
                    case 6:
                        if (_rpn_msb[zone] == 0 && _rpn_lsb[zone] == 0) {
                            _string.SetMidiBendRange(ch, ctrl_msg.value);
                        }
                        break;
                    case 64:
                        _string.SetMidiSustain(ctrl_msg.value >= 64);
                        break;
                    case 70: _brightness_value.Set(norm_value); _string.SetBrightness(norm_value); break;
                    case 71: _transp_value.Set(norm_value); _string.SetTransp(norm_value); break;
                    case 72: _structure_value.Set(norm_value); _string.SetStructure(norm_value); break;
                    case 73: _pattern_value.Set(norm_value); _string.SetPattern(norm_value); break;
                    case 74:
                        if (ch == 0) {
                            _note_chance_value.Set(norm_value);
                            _string.SetHumanNoteChance(norm_value);
                        } else {
                            // MPE Y-axis (Slide) modulates per-voice brightness on Ch 2..16.
                            _string.MidiChannelSlide(ch, norm_value);
                        }
                        break;
                    case 75: _human_string_value.Set(norm_value); _string.SetHumanStringChance(norm_value); break;
                    case 76: _damping_value.Set(norm_value); _string.SetDamping(norm_value); break;
                    case 77: _verb_value.Set(norm_value); _string.SetReverbMix(norm_value); break;
                    case 78: _shift_value.Set(norm_value); _string.SetPatternShift(norm_value); break;
                    case 79: _drive_value.Set(norm_value); _string.SetDrive(norm_value); break;
                    case 80:
                        if (ch == 0) _string.SetMidiDampenCC(norm_value);
                        break;
                    case 100: _rpn_lsb[zone] = ctrl_msg.value; break;
                    case 101: _rpn_msb[zone] = ctrl_msg.value; break;
                    default: break;
                }
            }
            break;

            default: break;
        }
    }
};
#endif
