#pragma once
#ifndef TL8125A_MODEL_H
#define TL8125A_MODEL_H
namespace TL8125A {
    enum { ResetLatch = 0x2E, ModeMask = 0x20, GroupMask = 0x10 };
    struct Mapping { unsigned low, high; };
    inline bool DecodesWrite(unsigned address) { return address >= 0xC000 && address <= 0xFFFF; }
    inline Mapping Decode(unsigned data) {
        Mapping m;
        if (!(data & ModeMask)) {
            m.low = 0x10 | (data & 0x0F); m.high = 0x1F;
        }
        else {
            const unsigned base = (data & GroupMask) ? 0 : 8;
            m.low = base | (data & 7); m.high = base | 7;
        }
        return m;
    }
}
#endif
