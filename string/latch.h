#pragma once

#include <array>
#include <cstdint>

namespace synthux {

template<uint8_t note_count>
class Latch {
public:
    using OnNoteOnFn  = void (*)(void*, uint8_t, uint8_t);
    using OnNoteOffFn = void (*)(void*, uint8_t);

    Latch():
        _ctx { nullptr },
        _on_note_on { nullptr },
        _on_note_off { nullptr },
        _on { false }
    {
        clear();
    }
    ~Latch() = default;

    bool on() const { return _on; }

    bool is_held(const uint8_t num) const {
        for (const auto& s : _slots) {
            if (s.note == num) return true;
        }
        return false;
    }

    void clear() {
        for (auto& s : _slots) {
            s.note = kEmpty;
            s.vel  = 127;
            s.down = false;
        }
    }

    void set_on(const bool on) {
        auto was_on = _on;
        _on = on;
        if (was_on && !on) {
            for (auto& s : _slots) {
                if (s.note != kEmpty && !s.down) {
                    uint8_t n = s.note;
                    s.note = kEmpty;
                    if (_on_note_off) _on_note_off(_ctx, n);
                }
            }
        }
    }

    void note_on(const uint8_t num, const uint8_t vel = 127) {
        // Release latched notes that are no longer physically held when starting a new chord.
        for (auto& s : _slots) {
            if (s.note != kEmpty && !s.down && s.note != num) {
                uint8_t n = s.note;
                s.note = kEmpty;
                if (_on_note_off) _on_note_off(_ctx, n);
            }
        }

        for (auto& s : _slots) {
            if (s.note == num) {
                s.down = true;
                s.vel  = vel;
                return;
            }
        }

        uint8_t free_idx = note_count;
        for (uint8_t i = 0; i < note_count; i++) {
            if (_slots[i].note == kEmpty) {
                free_idx = i;
                break;
            }
        }

        if (free_idx == note_count) {
            uint8_t evicted = _slots[0].note;
            for (uint8_t i = 0; i + 1 < note_count; i++) {
                _slots[i] = _slots[i + 1];
            }
            free_idx = note_count - 1;
            _slots[free_idx].note = kEmpty;
            if (_on_note_off && evicted != kEmpty) _on_note_off(_ctx, evicted);
        }

        _slots[free_idx] = { num, vel, true };
        if (_on_note_on) _on_note_on(_ctx, num, vel);
    }

    void note_off(const uint8_t num) {
        for (auto& s : _slots) {
            if (s.note == num) {
                s.down = false;
                if (!_on) {
                    s.note = kEmpty;
                    if (_on_note_off) _on_note_off(_ctx, num);
                }
                return;
            }
        }
    }

    void set_callbacks(void* ctx, OnNoteOnFn on_note_on, OnNoteOffFn on_note_off) {
        _ctx = ctx;
        _on_note_on = on_note_on;
        _on_note_off = on_note_off;
    }

private:
    static constexpr uint8_t kEmpty = 0xFE;

    struct Slot {
        uint8_t note;
        uint8_t vel;
        bool    down;
    };

    void*       _ctx;
    OnNoteOnFn  _on_note_on;
    OnNoteOffFn _on_note_off;
    std::array<Slot, note_count> _slots;
    bool        _on;
};

}
