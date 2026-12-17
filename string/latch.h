#pragma once

#include <array>
#include <cstdint>

namespace synthux {

// Holds up to `note_count` notes of any number below 0xFE.
template<uint8_t note_count>
class Latch {
public:
    using Callback = void (*)(void* context, uint8_t num);

    Latch() { clear(); }
    ~Latch() = default;

    bool on() const { return _on; }
    bool is_held(const uint8_t num) const { return _find(num) < note_count; }

    // Forgets all notes without calling on_note_off.
    void clear() { _slots.fill({ kEmpty, false }); }

    void set_on(const bool on) {
        const bool was_on = _on;
        _on = on;
        if (was_on && !on) _release_lifted();
    }

    void note_on(const uint8_t num) {
        uint8_t i = _find(num);
        const bool is_new = i == note_count;
        if (!is_new) _slots[i].down = true;

        // A new touch replaces the latched notes whose pads are no longer held.
        _release_lifted();

        if (!is_new) return;
        i = _find(kEmpty);
        if (i == note_count) return;
        _slots[i] = { num, true };
        _on_note_on(_context, num);
    }

    void note_off(const uint8_t num) {
        const uint8_t i = _find(num);
        if (i == note_count) return;
        _slots[i].down = false;
        if (!_on) _release(i);
    }

    // Must be called before the first note.
    void set_callbacks(void* context, Callback on_note_on, Callback on_note_off) {
        _context = context;
        _on_note_on = on_note_on;
        _on_note_off = on_note_off;
    }

private:
    static constexpr uint8_t kEmpty = 0xFE;

    struct Slot {
        uint8_t num;
        bool    down;
    };

    uint8_t _find(const uint8_t num) const {
        uint8_t i = 0;
        while (i < note_count && _slots[i].num != num) i++;
        return i;
    }

    void _release(const uint8_t i) {
        const uint8_t num = _slots[i].num;
        _slots[i].num = kEmpty;
        _on_note_off(_context, num);
    }

    // Lowest note first: the order decides which arp step comes next.
    void _release_lifted() {
        while (true) {
            uint8_t lowest = note_count;
            for (uint8_t i = 0; i < note_count; i++) {
                if (_slots[i].num == kEmpty || _slots[i].down) continue;
                if (lowest == note_count || _slots[i].num < _slots[lowest].num) lowest = i;
            }
            if (lowest == note_count) return;
            _release(lowest);
        }
    }

    void*    _context     = nullptr;
    Callback _on_note_on  = nullptr;
    Callback _on_note_off = nullptr;
    std::array<Slot, note_count> _slots;
    bool     _on          = false;
};

}
