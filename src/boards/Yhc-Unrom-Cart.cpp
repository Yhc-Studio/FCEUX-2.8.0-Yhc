/* FCE Ultra - NES/Famicom Emulator
 *
 * Yhc MultiCart - unified NES 2.0 mapper 500, v2.0 (MMC3 Mapper 74 extension)
 *
 *   500.0: UNROM / UOROM, up to 32 MiB PRG
 *   500.1: AxROM, up to 16 MiB PRG (original banking retained)
 *   500.2: A/B/UxROM, up to 64 MiB PRG
 *   500.3: NROM/CNROM/GxROM/BNROM/Color Dreams, up to 32 MiB PRG + 16 MiB CHR
 *   500.4: MMC1-based multicart, up to 32 MiB PRG + 16 MiB CHR
 *   500.5: MMC3 TxROM, TxSROM (118), TQROM (119)
 *   500.5: MMC3 TxROM family, up to 64 MiB PRG + 64 MiB CHR
 *
 * Protocol additions (new, not in the older mapper files):
 *   500.0: reg[1] bit 2 = 0: UNROM 8x16 KiB per outer bank
 *                           1: UOROM 16x16 KiB per outer bank
 *   500.0: reg[1] bit 3 = extended 512 KiB UxROM game block
 *   500.1: reg[1] bit 1 = AxROM 512 KiB game block
 *   500.2: reg[1] bit 6 = PRG outer bank bit 8 (upper 32 MiB)
 *   500.1: reg[1] bit 2 selects screen source (0=latch bit4, 1=$6001 bit0)
 *
 * reg[0] and reg[1] are written at $6000..$6FFF using (address & 1).
 * reg[1] bit 7 still locks further register writes.
 * The latch remains controlled by the pre-existing Latch_Init behavior.
 *
 * Derived from the original Yhc Mapper500/501/502 implementations.
 * This program is free software under GPL-2.0-or-later.
 */

#include "mapinc.h"
#include "latch.h"
#include "asic_mmc1.h"
#include "asic_mmc3.h"
#include <string.h>

static uint8 reg[2];
static uint8 submapper;

static SFORMAT StateRegs[] = {
    { reg, 2, "REGS" },
    { 0 }
};

/*
 * Mapper 500.3: Yhc discrete mapper family (v1.4)
 *
 * $5000: PRG base, 16 KiB bank, bits 0..5
 * $5001: CHR base,  8 KiB bank, bits 0..6
 * $5002: [L. TT HPCC] -- TT: 0=NROM/CNROM, 1=GxROM,
 *                                    2=BNROM,      3=Color Dreams
 *          L: board registers lock; H: 1=H mirror; P: legacy 32K PRG
 *          CC: CHR group 8/16/32/64 KiB (1/2/4/8 banks)
 * $5003: PRG base bits 6..10
 * $5004: CHR base bits 7..10
 * $5005: PRG group code 0..4 = 32/64/128/256/512 KiB
 *        (used by modes 1..3, ignored in legacy mode 0)
 * $5006: bit0: use 8 KiB CHR-RAM in mode 0 (mode 2 always uses RAM)
 * $5007: [.... G CCP] - new extension; write 0 for v2.0 behavior.
 *         P (bit0): PRG base bit 11 (unit 16 KiB; upper 32 MiB)
 *         CC (bits2:1): CHR base bits 12:11 (unit 8 KiB; 16/32/48 MiB)
 *         G (bit3): 1=1024 KiB PRG group, overrides $5002 PP/S;
 *                  0=previous 32/64/128/256/512 KiB groups.
 *         bits7:4 reserved, ignored on writes.; writes have no effect
 * $8000-$FFFF: legacy CHR bank write, or mode-dependent PRG+CHR latch
 *
 * This is a multicart's own extended control protocol. It does not
 * claim bit-for-bit identity with a standalone Nintendo mapper board.
 *
 * PRG-ROM maximum 32 MiB; CHR-ROM maximum 16 MiB. Each game starts
 * at a power-of-two aligned PRG and CHR group allocated by the packer.
 * setchr8r(0x10, 0) maps the dedicated 8 KiB CHR-RAM for BNROM.
 */
enum {
    YHC_M3_LEGACY = 0,
    YHC_M3_GXROM = 1,
    YHC_M3_BNROM = 2,
    YHC_M3_COLORDREAMS = 3,
    YHC_M3_CHRRAM_CHIP = 0x10
};

static uint8 M5003Regs[7];
static uint8 M5003GameLatch;
static uint8 M5003CHRRAM[8192];

static SFORMAT M5003StateRegs[] = {
    { M5003Regs, 7, "M3RG" },
    { &M5003GameLatch, 1, "M3LT" },
    { M5003CHRRAM, 8192, "M3RM" },
    { 0 }
};

static uint32 Mapper5003_PRGBase16(void)
{
    return ((uint32)(M5003Regs[3] & 0x1F) << 6) |
        (uint32)(M5003Regs[0] & 0x3F);
}

static uint32 Mapper5003_CHRBase8(void)
{
    return ((uint32)(M5003Regs[4] & 0x0F) << 7) |
        (uint32)(M5003Regs[1] & 0x7F);
}

static void Mapper5003_Sync(void)
{
    const uint32 prgBase16 = Mapper5003_PRGBase16();
    const uint32 chrBase8 = Mapper5003_CHRBase8();
    const uint32 chrGroupBanks = 1u << (M5003Regs[2] & 0x03);
    const uint32 chrGroupBase = chrBase8 & ~(chrGroupBanks - 1u);
    const uint8 mode = (M5003Regs[2] >> 4) & 3;
    uint32 chrInner = 0;

    if (mode == YHC_M3_LEGACY)
    {
        // Existing v1.3 16/32 KiB PRG mapping; do not reinterpret $5005.
        if (M5003Regs[2] & 0x04)
        {
            const uint32 evenBase16 = prgBase16 & ~1u;
            setprg16(0x8000, evenBase16);
            setprg16(0xC000, evenBase16 + 1u);
        }
        else
        {
            setprg16(0x8000, prgBase16);
            setprg16(0xC000, prgBase16);
        }
        chrInner = (uint32)M5003GameLatch;
    }
    else
    {
        // PRG base is in 16 KiB units, group size is in 32 KiB banks.
        // Align the group start, and mask the game's inner bank number.
        uint32 prgGroupBanks32 = 1u << (M5003Regs[5] & 7);
        if (prgGroupBanks32 > 16u)
            prgGroupBanks32 = 16u;
        const uint32 prgGroupBanks16 = prgGroupBanks32 << 1;
        const uint32 prgGroupBase16 = prgBase16 & ~(prgGroupBanks16 - 1u);
        uint32 prgInner = 0;

        if (mode == YHC_M3_GXROM)
        {
            // Mapper 66 compatible: D7..4 PRG, D3..0 CHR.
            // Group masks reduce these to the available game banks.
            prgInner = (M5003GameLatch >> 4) & 0x0F;
            chrInner = M5003GameLatch & 0x0F;
        }
        else if (mode == YHC_M3_BNROM)
        {
            // Mapper 34 BNROM: D3..0 PRG; dedicated 8 KiB CHR-RAM.
            prgInner = M5003GameLatch & 0x0F;
        }
        else  // YHC_M3_COLORDREAMS
        {
            // Mapper 11: D3..0 PRG, D7..4 CHR (opposite of GxROM).
            prgInner = M5003GameLatch & 0x0F;
            chrInner = (M5003GameLatch >> 4) & 0x0F;
        }

        setprg32(0x8000,
            (prgGroupBase16 >> 1) | (prgInner & (prgGroupBanks32 - 1u)));
    }

    if (mode == YHC_M3_BNROM ||
        (mode == YHC_M3_LEGACY && (M5003Regs[6] & 1)))
    {
        // CHR-RAM must remain writable with CHR-ROM present elsewhere.
        setchr8r(YHC_M3_CHRRAM_CHIP, 0);
    }
    else
    {
        setchr8(chrGroupBase | (chrInner & (chrGroupBanks - 1u)));
    }

    setmirror((M5003Regs[2] & 0x08) ? MI_H : MI_V);
}

static DECLFW(Mapper5003_WriteReg)
{
    // The lock applies only to the multicart's board-level configuration.
    if (M5003Regs[2] & 0x80)
        return;

    switch (A & 7)
    {
    case 0: M5003Regs[0] = V & 0x3F; break;
    case 1: M5003Regs[1] = V & 0x7F; break;
    case 2:
        M5003Regs[2] = V & 0xBF; // bit 6 reserved; mode in bits 5:4
        M5003GameLatch = 0;
        break;
    case 3: M5003Regs[3] = V & 0x1F; break;
    case 4: M5003Regs[4] = V & 0x0F; break;
    case 5:
        M5003Regs[5] = V & 7;
        if (M5003Regs[5] > 4)
            M5003Regs[5] = 4;
        break;
    case 6: M5003Regs[6] = V & 1; break;
    default: return;
    }
    Mapper5003_Sync();
}

static DECLFW(Mapper5003_WriteGame)
{
    (void)A;
    // Game writes still work after $5002 bit7 locks board configuration.
    M5003GameLatch = V;
    Mapper5003_Sync();
}

static void Mapper5003_Reset(void)
{
    for (int i = 0; i < 7; ++i)
        M5003Regs[i] = 0;
    M5003Regs[2] = 0x0C; // v1.3 default: NROM-256, H mirroring.
    M5003GameLatch = 0;

    SetReadHandler(0x8000, 0xFFFF, CartBR);
    SetWriteHandler(0x5000, 0x5FFF, Mapper5003_WriteReg);
    SetWriteHandler(0x8000, 0xFFFF, Mapper5003_WriteGame);
    Mapper5003_Sync();
}

static void Mapper5003_Power(void)
{
    // Real power-cycle resets volatile CHR-RAM; soft reset retains it.
    memset(M5003CHRRAM, 0, sizeof(M5003CHRRAM));
    Mapper5003_Reset();
}

static void Mapper5003_StateRestore(int version)
{
    (void)version;
    Mapper5003_Sync();
}

static void Mapper5003_Init(CartInfo* info)
{
    // Using a separate CHR chip index allows simultaneous CHR-ROM and RAM
    // in a multi-game image. Slot 0 stays mapped to the image's CHR-ROM.
    SetupCartCHRMapping(YHC_M3_CHRRAM_CHIP,
        M5003CHRRAM, sizeof(M5003CHRRAM), 1);

    info->Power = Mapper5003_Power;
    info->Reset = Mapper5003_Reset;
    GameStateRestore = Mapper5003_StateRestore;
    AddExState(M5003StateRegs, ~0, 0, NULL);
}


/*
 * Mapper 500.4: MMC1 multicart extension, using the existing ASIC_MMC1.
 *
 * The MMC1 core owns: serial register writes at $8000-$FFFF, 2-cycle
 * write filter, PRG/CHR registers, WRAM gating, mirroring, savestates.
 * This board owns: game selection and aligned PRG/CHR segments.
 *
 * BOARD REGISTERS (only when bit 7 of $5002 is clear):
 * $5000: PRG segment base, low 6 bits, unit = 16 KiB
 * $5001: CHR segment base, low 7 bits, unit =  8 KiB
 * $5002: [L R PP SCCC]
 *        L: lock board registers (not MMC1 game writes)
 *        R: use 8 KiB CHR-RAM instead of CHR-ROM
 *        PP: PRG segment size selector (bits 5:4)
 *        S: small-PRG extension (bit 3, only PP=0 or PP=1)
 *           PP=0, S=0: 128 KiB; PP=1, S=0: 256 KiB
 *           PP=2: 512 KiB; PP=3: legacy 512 KiB fallback
 *           PP=0, S=1:  32 KiB; PP=1, S=1:  64 KiB
 *        CCC: CHR-ROM segment size 0=8KiB, 1=16KiB, 2=32KiB,
 *             3=64KiB, 4=128KiB; ignored when R=1
 * $5003: PRG segment base bits 6..10 (32 MiB / 16 KiB = 2048)
 * $5004: CHR segment base bits 7..10 (16 MiB /  8 KiB = 2048)
 * $5005: bit0 = reset MMC1 registers; bit1 = clear CHR-RAM;
 *        bit2 = clear WRAM (write-only commands, executed before reset)
 * $5006..$5007: reserved
 *
 * 512KiB PRG mode emulates SUROM-style A18 control through CHR
 * register 0 bit4. It is intended for MMC1/CHR-RAM games; normal
 * CHR-ROM MMC1 games should use <=256KiB PRG groups.
 *
 * v1.8 Small-PRG extension: S=1 with PP=0/1 selects 32/64 KiB.
 * PP=2/3 keeps the existing 512 KiB meaning and ignores S.
 * Older builders should write bit3=0, as it was previously reserved.
 * Low-capacity games may have larger CHR than PRG (e.g. 32+128 KiB).
 * PRG and CHR block alignment are independent.
 *
 * Packing convention: PRG base is aligned to group length in 16KiB
 * banks; CHR base is aligned to CHR group length in 4KiB banks.
 * The packer MUST fill alignment gaps. Software masks cannot repair
 * incorrectly packed ROM content.
 *
 * Physical layout: PRG bank 0..7  = 128 KiB menu PRG;
 *                  CHR bank 0..15 = 128 KiB menu CHR.
 * Game PRG and CHR start at or above offset 128 KiB of their own
 * separate ROM areas, aligned to each selected game's group size.
 * On reset default maps 128 KiB PRG + 128 KiB CHR menu (not 256 KiB).
 * $5005 can clear RAM and reset MMC1, before jumping into selected game.
 * The menu must configure the board from CPU RAM, since writes to
 * $5000..$5004 immediately re-map PRG and may unmap its own code.
 */
static uint8 M5004Regs[5];
static uint8 M5004WRAM[8192];
static uint8 M5004CHRRAM[8192];

enum {
    YHC_M4_RAM_CHIP = 0x10,
    YHC_M4_DEFAULT_CONTROL = 0x04 // 128 KiB PRG + 128 KiB CHR-ROM menu
};

static SFORMAT M5004StateRegs[] = {
    { M5004Regs,   5, "M4RG" },
    { M5004WRAM,8192, "M4WR" },
    { M5004CHRRAM,8192, "M4CR" },
    { 0 }
};

static uint32 Mapper5004_PRGBase16(void)
{
    return ((uint32)(M5004Regs[3] & 0x1F) << 6) |
        (uint32)(M5004Regs[0] & 0x3F);
}

static uint32 Mapper5004_CHRBase8(void)
{
    return ((uint32)(M5004Regs[4] & 0x0F) << 7) |
        (uint32)(M5004Regs[1] & 0x7F);
}

static void Mapper5004_Sync(void)
{
    // MMC1's $6000-$7FFF WRAM enable/disable is handled by the ASIC.
    MMC1_syncWRAM(0);
    MMC1_syncMirror();

    // Board PRG group size, in 16 KiB banks.  This affects OUTER
    // multicart isolation only; serial MMC1 game writes remain unchanged.
    // PP=0/1 + S=1 is a new opt-in 32/64 KiB grouping mode.
    // PP=2/3 continues to mean 512 KiB, even when S is set.
    const uint32 prgCode = (M5004Regs[2] >> 4) & 3u;
    const bool smallPRG = (M5004Regs[2] & 0x08) != 0;
    const uint32 prgGroup16 = (smallPRG && prgCode < 2u)
        ? (2u << prgCode)                         // 32 / 64 KiB
        : (8u << (prgCode > 2u ? 2u : prgCode)); // 128 / 256 / 512 KiB
    const uint32 prgBase16 = Mapper5004_PRGBase16() & ~(prgGroup16 - 1u);
    const bool chrRAM = (M5004Regs[2] & 0x40) != 0;

    uint32 prgHi16 = 0;
    if (prgGroup16 == 32 && chrRAM)
    {
        // SUROM-style 512 KiB: CHR bank 0 bit4 selects PRG A18.
        // Both 16 KiB PRG windows remain inside the selected half.
        prgHi16 = (uint32)(MMC1_getCHRBank(0) & 0x10);
    }

    for (uint32 bank = 0; bank < 2; ++bank)
    {
        uint32 inner16 = (uint32)MMC1_getPRGBank((uint8)bank);
        inner16 |= prgHi16;
        const uint32 address = bank ? 0xC000 : 0x8000;
        setprg16(address, prgBase16 | (inner16 & (prgGroup16 - 1u)));
    }

    if (chrRAM)
    {
        // Dedicated CHR RAM alongside the multicart's CHR-ROM.
        // The ASIC selects 4 KiB windows, so RAM can be 4K/8K switched.
        setchr4r(YHC_M4_RAM_CHIP, 0x0000, MMC1_getCHRBank(0) & 1);
        setchr4r(YHC_M4_RAM_CHIP, 0x1000, MMC1_getCHRBank(1) & 1);
    }
    else
    {
        uint32 chrCode = M5004Regs[2] & 7;
        if (chrCode > 4)
            chrCode = 4;
        const uint32 chrGroup4 = 2u << chrCode; // 8-128 KiB
        const uint32 chrBase4 = (Mapper5004_CHRBase8() << 1) & ~(chrGroup4 - 1u);
        setchr4(0x0000, chrBase4 | ((uint32)MMC1_getCHRBank(0) & (chrGroup4 - 1u)));
        setchr4(0x1000, chrBase4 | ((uint32)MMC1_getCHRBank(1) & (chrGroup4 - 1u)));
    }
}

static DECLFW(Mapper5004_WriteReg)
{
    // The board lock never blocks MMC1's writes at $8000-$FFFF.
    if (M5004Regs[2] & 0x80)
        return;

    switch (A & 7)
    {
    case 0: M5004Regs[0] = V & 0x3F; break;
    case 1: M5004Regs[1] = V & 0x7F; break;
    case 2:
        // Retain bit3 only for PP=0/1 (new 32/64 KiB group opt-in).
        // In PP=2/3 the old 512 KiB behavior is unchanged.
        M5004Regs[2] = (V & 0xF7) |
            (((V & 0x30) <= 0x10) ? (V & 0x08) : 0);
        break;
    case 3: M5004Regs[3] = V & 0x1F; break;
    case 4: M5004Regs[4] = V & 0x0F; break;
    case 5:
        // Selective reset/clear commands; no RAM is cleared merely
        // because CHR-ROM/CHR-RAM mode changes.
        if (V & 0x02)
            memset(M5004CHRRAM, 0, sizeof(M5004CHRRAM));
        if (V & 0x04)
            memset(M5004WRAM, 0, sizeof(M5004WRAM));
        if (V & 0x01)
            MMC1_clear(); // calls Mapper5004_Sync through the ASIC
        return;
    default: return;
    }
    Mapper5004_Sync();
}

static void Mapper5004_ResetBoard(void)
{
    memset(M5004Regs, 0, sizeof(M5004Regs));
    M5004Regs[2] = YHC_M4_DEFAULT_CONTROL;

    // Restores the MMC1 game handler, WRAM gating and CPU-cycle filter.
    MMC1_power();
    SetWriteHandler(0x5000, 0x5FFF, Mapper5004_WriteReg);
}

static void Mapper5004_Power(void)
{
    memset(M5004WRAM, 0, sizeof(M5004WRAM));
    memset(M5004CHRRAM, 0, sizeof(M5004CHRRAM));
    Mapper5004_ResetBoard();
}

static void Mapper5004_Restore(int version)
{
    // The ASIC's saved registers and our board state have been loaded.
    MMC1_restore(version);
}

static void Mapper5004_Init(CartInfo* info)
{
    SetupCartPRGMapping(YHC_M4_RAM_CHIP,
        M5004WRAM, sizeof(M5004WRAM), 1);
    SetupCartCHRMapping(YHC_M4_RAM_CHIP,
        M5004CHRRAM, sizeof(M5004CHRRAM), 1);

    // Delegate all MMC1 serial timing, write handlers and internal state
    // to the user's existing ASIC module. Only Sync is board-specific.
    MMC1_init(info, Mapper5004_Sync, MMC1_TYPE_MMC1B,
        NULL, NULL, NULL, NULL);

    info->Power = Mapper5004_Power;
    info->Reset = Mapper5004_ResetBoard;
    GameStateRestore = Mapper5004_Restore;
    AddExState(M5004StateRegs, ~0, 0, NULL);
}


/*
 * Mapper 500.5: MMC3 TxROM / TxSROM (118) / TQROM (119) / Mapper 74 (v2.1)
 *
 * MMC3 ASIC is reused without changes. Modes 74, 118 and 119 are board-level
 * choices implemented by this file. MMC6, 191/192/194/195 and external
 * four-screen VRAM remain OUT OF SCOPE.
 *
 * Entire multicart capacities: 64 MiB PRG-ROM + 64 MiB CHR-ROM.
 * Separate PRG and CHR ROM areas begin with a 128 KiB menu each.
 * Each game's PRG and CHR blocks may have independent aligned sizes.
 *
 * $5000: PRG base low 6 bits, in 16 KiB units
 * $5001: CHR base low 7 bits, in  8 KiB units
 * $5002: [L R PP S CCC]
 *         L    board register lock (MMC3's internal writes stay live)
 *         R    1: dedicated 8 KiB CHR-RAM; 0: CHR-ROM
 *         PP   0=128, 1=256, 2=512, 3=64 KiB PRG group
 *         S    only when PP=3: 1=32 KiB PRG group, 0=64 KiB
 *              (reserved/ignored for PP=0,1,2; backward compatible)
 *         CCC  0=8, 1=16, 2=32, 3=64, 4=128, 5=256 KiB CHR group
 * $5003: PRG base high 5 bits
 * $5004: CHR base high 4 bits
 * $5005: write-only command: bit0 clear MMC3 registers/IRQ;
 *         bit1 clear CHR-RAM; bit2 clear WRAM
 * $5006: write board MMC3 variant: 0=TxROM (old default),
 *         1=TxSROM / Mapper 118, 2=TQROM / Mapper 119,
 *         3=Waixing MMC3 / Mapper 74 (CHR banks 8/9 => 2KiB CHR-RAM).
 *         Only 0..3 recognized. The board lock ($5002.7) also locks $5006.
 * $5007: [.... G CCP] - new extension; write 0 for v2.0 behavior.
 *         P (bit0): PRG base bit 11 (unit 16 KiB; upper 32 MiB)
 *         CC (bits2:1): CHR base bits 12:11 (unit 8 KiB; 16/32/48 MiB)
 *         G (bit3): 1=1024 KiB PRG group, overrides $5002 PP/S;
 *                  0=previous 32/64/128/256/512 KiB groups.
 *         bits7:4 reserved, ignored on writes.
 *
 * For TxSROM, CHR A17 is the CIRAM A10 input: the MMC3 CHR bank bit7
 * selects one-screen lower/upper per PPU CHR fetch. CHR bank numbers
 * use only bits 0..6 (up to 128 KiB per game). $A000 mirroring ignored.
 * For TQROM, CHR bank bit6 selects 8 KiB writable CHR-RAM (1KiB windows)
 * when set; if clear, CHR bits 0..5 select ROM (up to 64 KiB per game).
 * Mapper 74 replaces CHR-ROM banks #8 and #9 with two writable 1KiB
 * pages of dedicated CHR-RAM. Other bank indices still address CHR-ROM.
 * In these modes the whole-game $5002.6 RAM selector is ignored.
 * PRG games are mapped using four MMC3 8 KiB windows, while CHR
 * games use eight MMC3 1 KiB windows.  The selected game is confined
 * to its independently aligned PRG/CHR group even when MMC3 R6/R7,
 * CHR registers, PRG mode, or CHR inversion are changed.
 *
 * MENU: board reset maps PRG group 0 (128 KiB) and CHR group 0
 * (128 KiB CHR-ROM).  Writes to board configuration immediately
 * change the mapping, so the menu's game launch must use a routine
 * copied into CPU INTERNAL RAM (not $6000 WRAM or current PRG-ROM).
 * IMPORTANT: On CPU Reset, $FFFC-$FFFD must be the reset vector stored
 * in menu PRG bank 15 (PRG offset 0x1FFFC). The board switches back
 * to menu banks BEFORE the emulator fetches this CPU reset vector.
 * This ROM image requirement cannot be fixed by changing the CPU core.
 */
enum {
    YHC_M5_RAM_CHIP = 0x10,
    YHC_M5_MENU_CONTROL = 0x04, // 128KiB PRG + 128KiB CHR-ROM
    YHC_M5_TXROM = 0,
    YHC_M5_TXSROM = 1,
    YHC_M5_TQROM = 2,
    YHC_M5_MAPPER74 = 3
};

static uint8 M5005Regs[5];
static uint8 M5005Mode;
static uint8 M5005Extra; // $5007: high PRG/CHR base bits + 1024KiB group enable
static uint8 M5005TxSLastSlot;
static uint8 M5005WRAM[8192];
static uint8 M5005CHRRAM[8192];

static SFORMAT M5005StateRegs[] = {
    { M5005Regs,      5, "M5RG" },
    { &M5005Mode,      1, "M5MD" },
    { &M5005Extra,     1, "M5EX" },
    { &M5005TxSLastSlot, 1, "M5SL" },
    { M5005WRAM,   8192, "M5WR" },
    { M5005CHRRAM,8192, "M5CR" },
    { 0 }
};

static uint32 Mapper5005_PRGBase16(void)
{
    // 64 MiB PRG-ROM / 16 KiB = 4096 possible base banks (12 bits).
    return ((uint32)(M5005Extra & 0x01) << 11) |
        ((uint32)(M5005Regs[3] & 0x1F) << 6) |
        (uint32)(M5005Regs[0] & 0x3F);
}

static uint32 Mapper5005_CHRBase8(void)
{
    // 64 MiB CHR-ROM / 8 KiB = 8192 possible base banks (13 bits).
    return ((uint32)((M5005Extra >> 1) & 0x03) << 11) |
        ((uint32)(M5005Regs[4] & 0x0F) << 7) |
        (uint32)(M5005Regs[1] & 0x7F);
}

// Mapper 118 / TxSROM: the CHR-bank A17 line is wired to CIRAM A10.
// This must follow PPU CHR/nametable accesses, not the global $A000 bit.
// FCEUX's original TxSROM implementation uses the same PPU_hook approach.
// $2000-$2FFF mirrors to $0000-$0FFF for the MMC3's CHR A17 logic.
static void Mapper5005_TxSROMPPUHook(uint32 A)
{
    const uint8 slot = (uint8)((A & 0x1FFFu) >> 10);
    M5005TxSLastSlot = slot;
    const uint8 nt = (uint8)((MMC3_getCHRBank(slot) >> 7) & 1);
    setmirror(nt ? MI_1 : MI_0);
}

static void Mapper5005_Sync(void)
{
    // PRG base is 16 KiB; MMC3's actual switching unit is 8 KiB.
    const uint32 prgCode = (M5005Regs[2] >> 4) & 3;
    // Backward-compatible v1.7 extension: PP=3 + bit3 -> 32 KiB.
    // PP=3 without bit3 stays at the v1.6 64 KiB group size.
    // Four 8 KiB MMC3 windows fit a 32 KiB PRG group exactly.
    const uint32 prgGroup8 = (M5005Extra & 0x08)
        ? 128u // 1024 KiB / 8 KiB; 1 MiB extended board group.
        : prgCode == 3
        ? ((M5005Regs[2] & 0x08) ? 4u : 8u)
        : (16u << prgCode);
    const uint32 prgBase8 = (Mapper5005_PRGBase16() << 1) &
        ~(prgGroup8 - 1u);

    // The normal MMC3 has two switchable 8 KiB windows and two fixed
    // 8 KiB windows, including the PRG-mode inversion from $8000.bit6.
    for (uint32 i = 0; i < 4; ++i)
    {
        const uint32 inner8 = (uint32)MMC3_getPRGBank((uint8)i);
        setprg8(0x8000u + (i << 13),
            prgBase8 | (inner8 & (prgGroup8 - 1u)));
    }

    // The old full-8KiB CHR-RAM mode is only meaningful for TxROM.
    // 118 uses CHR bit7 for nametable; 119 uses bit6 for ROM/RAM;
    // 74 uses only CHR bank numbers #8 and #9 for 2KiB RAM.
    if (M5005Mode == YHC_M5_TXROM && (M5005Regs[2] & 0x40))
    {
        for (uint32 i = 0; i < 8; ++i)
        {
            const uint32 inner1 = (uint32)MMC3_getCHRBank((uint8)i);
            setchr1r(YHC_M5_RAM_CHIP, i << 10, inner1 & 7u);
        }
    }
    else
    {
        uint32 chrCode = M5005Regs[2] & 7u;
        // TxSROM only has seven CHR bank bits, and TQROM uses bit6
        // for RAM selection. Their per-game ROM maxima are 128/64KiB.
        const uint32 maxCode = M5005Mode == YHC_M5_TXSROM ? 4u :
            M5005Mode == YHC_M5_TQROM ? 3u : 5u;
        if (chrCode > maxCode)
            chrCode = maxCode;
        const uint32 chrGroup1 = 8u << chrCode;
        const uint32 chrBase1 = (Mapper5005_CHRBase8() << 3) &
            ~(chrGroup1 - 1u);

        for (uint32 i = 0; i < 8; ++i)
        {
            const uint32 inner1 = (uint32)MMC3_getCHRBank((uint8)i);
            if (M5005Mode == YHC_M5_TQROM && (inner1 & 0x40u))
            {
                // Mapper 119: use bit6 to select the 8KiB CHR-RAM.
                setchr1r(YHC_M5_RAM_CHIP, i << 10, inner1 & 7u);
            }
            else if (M5005Mode == YHC_M5_MAPPER74 &&
                (inner1 == 8u || inner1 == 9u))
            {
                // Mapper 74 / Waixing: exactly CHR bank 8 and 9
                // are redirected to the first two 1KiB CHR-RAM pages.
                // Test the *raw* ASIC bank number, BEFORE ROM masking.
                // Unlike TQROM, bit6 is not a RAM enable signal.
                setchr1r(YHC_M5_RAM_CHIP, i << 10, inner1 - 8u);
            }
            else
            {
                // TxSROM strips bit7, TQROM strips bit6; Mapper 74
                // retains the full CHR-ROM bank number for all other pages.
                const uint32 effective = M5005Mode == YHC_M5_TXSROM
                    ? (inner1 & 0x7Fu)
                    : M5005Mode == YHC_M5_TQROM
                    ? (inner1 & 0x3Fu) : inner1;
                setchr1(i << 10, chrBase1 | (effective & (chrGroup1 - 1u)));
            }
        }
    }

    if (M5005Mode == YHC_M5_TXSROM)
    {
        // Do not call MMC3_syncMirror here: $A000 has no control over
        // nametable mapping on TxSROM. Update the hook on each Sync so
        // it also survives save-state restores and register writes.
        PPU_hook = Mapper5005_TxSROMPPUHook;
        const uint8 slot = M5005TxSLastSlot & 7u;
        const uint8 nt = (uint8)((MMC3_getCHRBank(slot) >> 7) & 1);
        setmirror(nt ? MI_1 : MI_0);
    }
    else
    {
        PPU_hook = NULL;
        MMC3_syncMirror();
    }
    MMC3_syncWRAM(0);
}

static DECLFW(Mapper5005_WriteReg)
{
    // Lock protects the multicart's OUTER banks, never MMC3 game writes.
    if (M5005Regs[2] & 0x80)
        return;

    switch (A & 7)
    {
    case 0: M5005Regs[0] = V & 0x3F; break;
    case 1: M5005Regs[1] = V & 0x7F; break;
    case 2:
        // Bit 3 is newly assigned only if PP=3; keep it ignored
        // in all other modes to preserve the v1.6 register protocol.
        M5005Regs[2] = (V & 0xF7) |
            ((V & 0x38) == 0x38 ? 0x08 : 0);
        break;
    case 3: M5005Regs[3] = V & 0x1F; break;
    case 4: M5005Regs[4] = V & 0x0F; break;
    case 5:
        // These are explicit commands: changing CHR type itself never
        // destroys a previous game's RAM contents.
        if (V & 0x02)
            memset(M5005CHRRAM, 0, sizeof(M5005CHRRAM));
        if (V & 0x04)
            memset(M5005WRAM, 0, sizeof(M5005WRAM));
        if (V & 0x01)
        {
            // MMC3_clear alone does not deassert a pending CPU IRQ.
            X6502_IRQEnd(FCEU_IQEXT);
            MMC3_clear(); // Re-syncs mappings through our callback.
        }
        return;
    case 6:
        // Board-specific ASIC variant selected by the multicart menu.
        // Reset the last CHR bus slot to a deterministic value.
        if (V > YHC_M5_MAPPER74)
            return; // reject undefined variants, do not silently alias.
        M5005Mode = V;
        M5005TxSLastSlot = 0;
        break;
    case 7:
        // External PRG A25, CHR A24/A25 and extended 1MiB group.
        // Registers remain writable until $5002 bit7 locks selection.
        M5005Extra = V & 0x0F;
        break;
    default:
        return;
    }
    Mapper5005_Sync();
}

static void Mapper5005_ResetBoard(void)
{
    // FCEUX calls CartInfo::Reset before X6502_Reset, so the
    // hardware menu bank mapping MUST be restored BEFORE the CPU
    // reads its reset vector at $FFFC/$FFFD.
    memset(M5005Regs, 0, sizeof(M5005Regs));
    M5005Regs[2] = YHC_M5_MENU_CONTROL;
    M5005Mode = YHC_M5_TXROM;
    M5005Extra = 0; // clear large-ROM/high-bank extension on soft reset
    M5005TxSLastSlot = 0;
    PPU_hook = NULL; // disable any previous TxSROM callback on soft reset

    // Disable a pending IRQ and restore the MMC3 register defaults,
    // including R6=0, R7=1 and its fixed last bank at $E000.
    X6502_IRQEnd(FCEU_IQEXT);
    MMC3_power();
    SetWriteHandler(0x5000, 0x5FFF, Mapper5005_WriteReg);
    // Explicit final sync documents and reinforces the soft-reset
    // invariant: $8000=bank0, $A000=bank1, $C000=bank14,
    // $E000=bank15 (inside the first 128 KiB menu PRG group).
    Mapper5005_Sync();
    // Do NOT clear WRAM/CHR-RAM on soft reset. The menu init code
    // is responsible for its own RAM state after reading the vector.
}

static void Mapper5005_Power(void)
{
    memset(M5005WRAM, 0, sizeof(M5005WRAM));
    memset(M5005CHRRAM, 0, sizeof(M5005CHRRAM));
    Mapper5005_ResetBoard();
}

static void Mapper5005_Restore(int version)
{
    MMC3_restore(version);
}

static void Mapper5005_Init(CartInfo* info)
{
    SetupCartPRGMapping(YHC_M5_RAM_CHIP,
        M5005WRAM, sizeof(M5005WRAM), 1);
    SetupCartCHRMapping(YHC_M5_RAM_CHIP,
        M5005CHRRAM, sizeof(M5005CHRRAM), 1);

    // ASIC manages R0-R7, $8000/$8001/$A000/$A001,
    // IRQ counter, PRG-RAM gating, all MMC3 save state fields.
    MMC3_init(info, Mapper5005_Sync, MMC3_TYPE_SHARP,
        NULL, NULL, NULL, NULL);

    info->Power = Mapper5005_Power;
    info->Reset = Mapper5005_ResetBoard;
    GameStateRestore = Mapper5005_Restore;
    AddExState(M5005StateRegs, ~0, 0, NULL);
}

// One-screen nametable selection.  Always select MI_0 / MI_1 explicitly.
// Do not write (MI_0 + bit) & 1: that yields H/V rather than one-screen.
static void Mapper500_SetOneScreen(uint8 page)
{
    setmirror((page & 1) ? MI_1 : MI_0);
}

static void Mapper500_Sync(void)
{
    // Preserve the original $7000-$7FFF mapping for all three modes.
    setprg4(0x7000, 0);

    switch (submapper)
    {
    case 1: // 500.1 - AxROM; bit 1 adds explicitly grouped 512 KiB games.
    {
        if (reg[1] & 0x02)
        {
            // 512 KiB = 16 x 32 KiB, 32 groups fit into 16 MiB.
            // Bit 1 is new and must be set by new multicart menus.
            const uint32 base32 = ((uint32)(reg[0] & 0x1F) << 4);
            setprg32(0x8000, base32 | (latch.data & 0x0F));
        }
        else
        {
            // Preserve the original address calculation exactly.
            setprg32(0x8000, ((uint32)reg[0] << 2) + (latch.data & 7));
        }
        setchr8(0);
        // $6001 bit2 = 0: use AxROM game latch bit4 (v1.5.2 protocol).
        // $6001 bit2 = 1: use $6001 bit0 (original Mapper501 board
        // registration behavior).  Choose explicitly in the multicart menu.
        // This extra mode does not change game banking or the write lock.
        const uint8 screen = (reg[1] & 0x04)
            ? (reg[1] & 0x01)
            : ((latch.data >> 4) & 0x01);
        Mapper500_SetOneScreen(screen);
        break;
    }

    case 2: // 500.2 - A/B/UxROM, new PRG A25 extension.
    {
        const uint32 mask = (8u << ((reg[1] >> 4) & 3)) - 1u;
        // Old outer range: 0..255 (32 MiB in 128 KiB groups).
        // New reg[1].6 adds outer bit 8, range 0..511 (64 MiB).
        // For old 16/32 MiB ROMs FCEUX PRGmask16/32 wraps bit 8 away.
        const uint32 outer = (uint32)reg[0] |
            ((uint32)(reg[1] & 0x40) << 2);

        if (reg[1] & 6)
        {
            setprg32(0x8000,
                (outer << 2) + (latch.data & (mask >> 1)));
        }
        else
        {
            setprg16(0x8000,
                (outer << 3) + (latch.data & mask));
            setprg16(0xC000,
                (outer << 3) + mask);
        }

        setchr8(0);
        if (reg[1] & 2)
        {
            // AxROM/BxROM one-screen mode: game latch bit4 selects CIRAM
            // page 0/1. Parentheses are essential; do not mask MI_0 itself.
            Mapper500_SetOneScreen((latch.data >> 4) & 1);
        }
        else
        {
            setmirror(reg[1] & 1);
        }
        break;
    }

    case 0: // 500.0 - UNROM / UOROM / extended UxROM 512 KiB
    default:
        if (reg[1] & 0x08)
        {
            // Extended UxROM: 512 KiB = 32 x 16 KiB.
            // This is nonstandard; stock UNROM/UOROM games do not
            // automatically gain a 5-bit inner bank register.
            const uint32 base16 = ((uint32)(reg[0] & 0x3F) << 5);
            setprg16(0x8000, base16 | (latch.data & 0x1F));
            setprg16(0xC000, base16 | 0x1F);
        }
        else if (reg[1] & 0x04)
        {
            // UOROM: 16 KiB bank select uses latch bits 0..3.
            // 128 groups * 256 KiB = 32 MiB; reg[0].7 is ignored.
            const uint32 outer = ((uint32)(reg[0] & 0x7F) << 4);
            setprg16(0x8000, outer | (latch.data & 0x0F));
            setprg16(0xC000, outer | 0x0F);
        }
        else
        {
            // UNROM: preserve all original behavior, including 8-bank fixed
            // region. 256 groups * 128 KiB = 32 MiB.
            const uint32 outer = (uint32)reg[0] << 3;
            setprg16(0x8000, outer | (latch.data & 0x07));
            setprg16(0xC000, outer | 0x07);
        }
        setchr8(0);
        setmirror(reg[1] & 1);
        break;
    }
}

static DECLFW(Mapper500_WriteReg)
{
    if (~reg[1] & 0x80)
    {
        reg[A & 1] = V;
        Mapper500_Sync();
    }
}

static void Mapper500_Power(void)
{
    reg[0] = 0;
    reg[1] = 0;
    LatchPower();
    SetReadHandler(0x7000, 0x7FFF, CartBR);
    SetWriteHandler(0x6000, 0x6FFF, Mapper500_WriteReg);
}

void Mapper500_Init(CartInfo* info)
{
    submapper = (uint8)(info->submapper & 0x0F);
    if (submapper == 3)
    {
        Mapper5003_Init(info);
        return;
    }
    if (submapper == 4)
    {
        // MMC1 serial writes belong to the existing ASIC_MMC1 module.
        Mapper5004_Init(info);
        return;
    }
    if (submapper == 5)
    {
        Mapper5005_Init(info);
        return;
    }
    // Unassigned submappers still use the old 500.0 fallback.
    Latch_Init(info, Mapper500_Sync, NULL, 0, 0);
    info->Power = Mapper500_Power;
    AddExState(StateRegs, ~0, 0, NULL);
}

// UNIF board names have no NES 2.0 submapper; keep explicit wrappers.
void Mapper500_UNIF0_Init(CartInfo* info)
{
    info->submapper = 0;
    Mapper500_Init(info);
}

void Mapper500_UNIF1_Init(CartInfo* info)
{
    info->submapper = 1;
    Mapper500_Init(info);
}

void Mapper500_UNIF2_Init(CartInfo* info)
{
    info->submapper = 2;
    Mapper500_Init(info);
}

// UNIF-specific wrapper; add its prototype to ines.h and board name to unif.cpp.
void Mapper500_UNIF3_Init(CartInfo* info)
{
    info->submapper = 3;
    Mapper500_Init(info);
}

// Mapper 500.4 UNIF variant (board name is not a NES 2.0 submapper).
void Mapper500_UNIF4_Init(CartInfo* info)
{
    info->submapper = 4;
    Mapper500_Init(info);
}

// MMC3 TxROM UNIF board alias. Declare in ines.h and register in unif.cpp.
void Mapper500_UNIF5_Init(CartInfo* info)
{
    info->submapper = 5;
    Mapper500_Init(info);
}
