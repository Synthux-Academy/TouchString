#include "pads.h"
#include "daisysp.h"
#include <cmath>

using namespace synthux;
using namespace daisy;

void Pads::WriteRegister(uint8_t reg, uint8_t val) {
    uint8_t buf[2] = { reg, val };
    // A stuck bus costs 10 ms per write, so give up on the rest after the first failure.
    if (!_bus_ok) return;
    _bus_ok = _i2c.TransmitBlocking(kMpr121Addr, buf, 2, 10) == I2CHandle::Result::OK;
}

bool Pads::ReadBurst(uint8_t start_reg, uint8_t* buffer, uint16_t size) {
    if (_i2c.TransmitBlocking(kMpr121Addr, &start_reg, 1, 10) != I2CHandle::Result::OK) {
        return false;
    }
    return (_i2c.ReceiveBlocking(kMpr121Addr, buffer, size, 10) == I2CHandle::Result::OK);
}

void Pads::_init_i2c() {
    I2CHandle::Config i2c_conf;
    i2c_conf.mode = I2CHandle::Config::Mode::I2C_MASTER;
    i2c_conf.periph = I2CHandle::Config::Peripheral::I2C_1;
    i2c_conf.speed = I2CHandle::Config::Speed::I2C_400KHZ;
    i2c_conf.pin_config.scl = Pin(PORTB, 8);
    i2c_conf.pin_config.sda = Pin(PORTB, 9);
    _i2c.Init(i2c_conf);
}

bool Pads::_configure_mpr121() {
    _bus_ok = true;

    // Soft reset, then clear a latched over-current fault (OVCF)
    WriteRegister(0x80, 0x63);
    System::Delay(5);
    WriteRegister(0x01, 0x80);

    // Stop mode to configure registers
    WriteRegister(0x5E, 0x00);

    // Touch and Release thresholds for all 12 electrodes
    for (uint8_t i = 0; i < 12; i++) {
        WriteRegister(0x41 + i * 2, 10); // ELEx Touch threshold
        WriteRegister(0x42 + i * 2, 4);  // ELEx Release threshold
    }

    // Baseline Filter Configuration (NXP AN3891)
    // Rising baseline filter (quick recovery when finger releases)
    WriteRegister(0x2B, 0x01); // MHDR
    WriteRegister(0x2C, 0x01); // NHDR
    WriteRegister(0x2D, 0x0E); // NCLR
    WriteRegister(0x2E, 0x00); // FDLR

    // Falling baseline filter (slow adaptation prevents finger press from being absorbed)
    WriteRegister(0x2F, 0x01); // MHDF
    WriteRegister(0x30, 0x01); // NHDF
    WriteRegister(0x31, 0x10); // NCLF (16 consecutive samples)
    WriteRegister(0x32, 0x04); // FDLF

    // Touched baseline filter
    WriteRegister(0x33, 0x00); // NHDT
    WriteRegister(0x34, 0x00); // NCLT
    WriteRegister(0x35, 0x00); // FDLT

    // Debounce: 1 consecutive matching sample to confirm touch & release
    WriteRegister(0x5B, 0x11);

    // Analog Front-End (AFE) Configuration (NXP AN3889 / AN3890)
    // CONFIG1 (0x5C): FFI = 11 (34 filter iterations for maximum noise rejection), CDC = 16uA seed
    WriteRegister(0x5C, 0xD0);

    // CONFIG2 (0x5D): CDT = 1uS (0b010 in bits 7:5), SFI = 10 (10 samples in bits 4:3), ESI = 2ms (0b001 in bits 2:0)
    WriteRegister(0x5D, 0x51);

    // Auto-Configuration Registers (NXP AN3889)
    WriteRegister(0x7D, 200);  // USL: Upper search limit
    WriteRegister(0x7E, 130);  // LSL: Lower search limit
    WriteRegister(0x7F, 180);  // TL: Target level

    WriteRegister(0x7B, 0xCB); // Auto-configuration control 0
    WriteRegister(0x7C, 0x00); // Auto-configuration control 1

    // Run mode: 12 electrodes enabled, baseline tracking active
    WriteRegister(0x5E, 0x8C);
    return _bus_ok;
}

void Pads::Init(DaisySeed& hw) {
    (void)hw;
    _init_i2c();
    _configure_mpr121();
    System::Delay(80);
}

void Pads::Recalibrate() {
    _release_all_pads();
    _bus_ok = true;
    WriteRegister(0x5E, 0x00);
    System::Delay(5);
    WriteRegister(0x5E, 0x8C);
    System::Delay(80);
}

void Pads::_release_all_pads() {
    uint16_t prev = _state;
    _state = 0;
    for (uint16_t i = 0; i < 12; i++) {
        _pressure[i] = 0.0f;
        _velocity[i] = 0.0f;
        _debounce_cnt[i] = 0;
        _strike_window[i] = 0;
        _strike_peak_delta[i] = 0;
        _release_lockout[i] = 0;
        if ((prev & (1u << i)) && _on_release) _on_release(i);
    }
}

// Runs in the main loop, which also handles MIDI and knobs. Settling and retries
// are counted in polls so a missing or shorted sensor cannot stall it.
void Pads::_recover() {
    _release_all_pads();
    if (_is_recovering) {
        // The last attempt did not produce a single good frame.
        _is_recovering = false;
        _holdoff = kRetryPolls;
        return;
    }
    _init_i2c();
    _is_recovering = _configure_mpr121();
    _holdoff = _is_recovering ? kSettlePolls : kRetryPolls;
}

void Pads::Process() {
    if (_holdoff > 0) {
        _holdoff--;
        return;
    }

    uint8_t raw[42];
    if (!ReadBurst(0x00, raw, 42)) {
        if (_i2c_fail_cnt < kFaultPolls) _i2c_fail_cnt++;
        if (_i2c_fail_cnt >= kFaultPolls) _recover();
        return;
    }
    _i2c_fail_cnt = 0;

    // The MPR121 sets OVCF (reg 0x01 bit 7) and enters Stop mode on an over-current fault.
    if ((raw[1] & 0x80) != 0) {
        _recover();
        return;
    }

    // After a brownout reset the chip is in Stop mode and all data and baselines read 0.
    bool all_zero = true;
    for (uint8_t i = 0; i < 12; i++) {
        if (raw[0x1E + i] != 0 || raw[4 + i * 2] != 0 || (raw[4 + i * 2 + 1] & 0x03) != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        if (_zero_frame_cnt < kFaultPolls) _zero_frame_cnt++;
        if (_zero_frame_cnt >= kFaultPolls) _recover();
        return;
    }
    _zero_frame_cnt = 0;
    _is_recovering = false;

    uint16_t raw_state = (static_cast<uint16_t>(raw[1] & 0x0F) << 8) | raw[0];

    for (uint16_t i = 0; i < 12; i++) {
        uint16_t mask = 1 << i;
        bool raw_touched = (raw_state & mask) != 0;
        bool was_touched = (_state & mask) != 0;
        bool state_changed = false;

        uint16_t filt = (static_cast<uint16_t>(raw[4 + i * 2 + 1] & 0x03) << 8) | raw[4 + i * 2];
        uint16_t base = static_cast<uint16_t>(raw[0x1E + i]) << 2;

        int32_t delta = static_cast<int32_t>(base) - static_cast<int32_t>(filt);
        if (delta < 0) delta = 0;

        // Anti-stuck guard: if measured delta has fallen below release threshold (< 4),
        // enforce raw_touched = false regardless of transient hardware register lag.
        if (delta < 4) {
            raw_touched = false;
        }

        if (_release_lockout[i] > 0) {
            _release_lockout[i]--;
        }

        if (raw_touched != was_touched) {
            if (raw_touched) {
                if (_release_lockout[i] == 0) {
                    _state |= mask;
                    state_changed = true;
                    _debounce_cnt[i] = 0;
                    _strike_window[i] = 4;
                    _strike_peak_delta[i] = delta;
                }
            } else {
                _debounce_cnt[i]++;
                if (_debounce_cnt[i] >= 2) {
                    _debounce_cnt[i] = 0;
                    _state &= ~mask;
                    state_changed = true;
                }
            }
        } else {
            _debounce_cnt[i] = 0;
        }

        bool is_touched = (_state & mask) != 0;

        if (is_touched) {
            float target_p = 0.0f;
            if (delta >= 8) {
                float effective_max = _pad_max_delta[i] - 5.0f;
                if (effective_max < 30.0f) effective_max = 30.0f;

                float norm = static_cast<float>(delta - 5) / effective_max;
                if (norm > 1.0f) norm = 1.0f;
                if (norm < 0.0f) norm = 0.0f;

                target_p = norm * norm;
            }

            if (_strike_window[i] > 0) {
                if (delta > _strike_peak_delta[i]) {
                    _strike_peak_delta[i] = delta;
                }
                _pressure[i] = target_p;
                _strike_window[i]--;

                bool peak_passed = (_strike_peak_delta[i] > 30 && delta < (_strike_peak_delta[i] - 12));
                if (_strike_window[i] == 0 || peak_passed) {
                    _strike_window[i] = 0;

                    float effective_max = _pad_max_delta[i] - 5.0f;
                    if (effective_max < 30.0f) effective_max = 30.0f;

                    float norm = static_cast<float>(_strike_peak_delta[i] - 5) / effective_max;
                    norm = daisysp::fclamp(norm, 0.0f, 1.0f);

                    float vel = 0.35f * norm + 0.65f * sqrtf(norm);
                    _velocity[i] = daisysp::fclamp(vel, 0.03f, 1.0f);
                    _pressure[i] = target_p;

                    if (_on_touch) _on_touch(i);
                }
            } else {
                _pressure[i] += (target_p - _pressure[i]) * 0.40f;
            }
        } else {
            if (_strike_window[i] > 0) {
                _strike_window[i] = 0;
                if (_strike_peak_delta[i] >= 12 && _release_lockout[i] == 0) {
                    float effective_max = _pad_max_delta[i] - 5.0f;
                    if (effective_max < 30.0f) effective_max = 30.0f;

                    float norm = static_cast<float>(_strike_peak_delta[i] - 5) / effective_max;
                    norm = daisysp::fclamp(norm, 0.0f, 1.0f);

                    float vel = 0.35f * norm + 0.65f * sqrtf(norm);
                    _velocity[i] = daisysp::fclamp(vel, 0.03f, 1.0f);
                    _pressure[i] = 0.0f;

                    if (_on_touch) _on_touch(i);
                }
            }

            _pressure[i] += (0.0f - _pressure[i]) * 0.40f;
            if (_pressure[i] < 0.01f) _pressure[i] = 0.0f;

            if (state_changed && !raw_touched) {
                _pressure[i] = 0.0f;
                // 8 polls (~32 ms) ignore the capacitive bounce of a lifting finger.
                _release_lockout[i] = 8;
                if (_on_release) _on_release(i);
            }
        }
    }
}
