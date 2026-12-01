// BMC-TL8125A r2: compatibility model, reconstructed logical PRG layout.
#include "mapinc.h"
#include "TL8125A.h"

static uint8 latch;
static void SyncPRG(void) {
    const TL8125A::Mapping m = TL8125A::Decode(latch);
    setprg16(0x8000, m.low);
    setprg16(0xC000, m.high);
}
static void Sync(void) {
    SyncPRG();
    setchr8(0);
    setmirror(MI_V);
}
static DECLFW(TLWrite) {
    if (!TL8125A::DecodesWrite(A)) return;
    const uint8 previous = latch;
    latch = V;
    // Preserve all eight bits in state; skip redundant PRG remaps only.
    if ((previous ^ latch) & 0x3F) SyncPRG();
}
static void TLReset(void) {
    latch = TL8125A::ResetLatch;
    Sync();
}
static void TLPower(void) {
    SetReadHandler(0x8000, 0xFFFF, CartBR);
    SetWriteHandler(0xC000, 0xFFFF, TLWrite);
    latch = TL8125A::ResetLatch;
    Sync();
}
static void TLRestore(int version) {
    (void)version;
    Sync();
}
// Optional debugger API; no logging overhead in the CPU write path.
unsigned TL8125A_GetLatch(void) { return latch; }
void TL8125A_GetPRGBanks(unsigned* low, unsigned* high) {
    const TL8125A::Mapping m = TL8125A::Decode(latch);
    if (low) *low = m.low;
    if (high) *high = m.high;
}
void TL8125A_Init(CartInfo* info) {
    info->Power = TLPower;
    info->Reset = TLReset;
    GameStateRestore = TLRestore;
    // Preserve the r1 state tag and size.
    AddExState(&latch, 1, 0, "LATC");
}
