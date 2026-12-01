/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2002 Xodnizel
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "types.h"
#include "x6502.h"
#include "fceu.h"
#include "debug.h"
#include "sound.h"
#include "cart.h"
#ifdef _S9XLUA_H
#include "fceulua.h"
#endif

#include "x6502abbrev.h"

#include <cstring>
#include <stdint.h>
X6502 X;
uint32 timestamp;
uint32 soundtimestamp;
uint8 encryptOpcodes = 0;
uint8 encryptOpcodesConfig = 0;
uint8 encryptOpcodesPending = 0;
uint8 encryptOpcodesPendingMode = 0;

// AccuracyCoin Page 10 / RP2A03 RDY quirk tracking.
// FCEUX currently services DMC DMA from the per-instruction sound hook rather
// than directly inside each CPU bus cycle.  Remember whether that hook stole
// cycles for a DMC fetch so the unstable SH* stores can reproduce the silicon
// behavior seen when RDY is asserted immediately before their dummy-read cycle.
static uint8 dmcDmaDuringCurrentInstruction = 0;

void X6502_NotifyDmcDma(void)
{
 dmcDmaDuringCurrentInstruction = 1;
}

static INLINE uint8 X6502_SHHadDmcDma(void)
{
 return dmcDmaDuringCurrentInstruction;
}

// R4.2.1 debugger safety guard. CPU execution continues to use the actual
// encryptOpcodes state below; this flag controls only debugger/disassembler
// presentation. It is enabled exclusively by OneBus/VTxx board power/reset.
static uint8 opcodeDebugDecryptionEnabled = 0;

// VT369 main-CPU clock domain. FCEUX historically uses 48 internal timing
// units per ordinary CPU cycle (16 units per NTSC PPU pixel). VT369 $411C.7
// triples only the main CPU, so a fast CPU cycle consumes 16 timing units
// while APU/sound time continues at the base clock.
static uint8 oneBusClockMultiplier = 1;
static uint8 oneBusSoundTimestampRemainder = 0;
static uint8 oneBusSoundHookRemainder = 0;
static uint32 ppuTimestamp48 = 0;

void X6502_SetOneBusClockMultiplier(uint8 multiplier)
{
 multiplier = (multiplier == 3) ? 3 : 1;
 if (oneBusClockMultiplier != multiplier)
 {
  oneBusClockMultiplier = multiplier;
  // A transition is line-flushed by the OneBus register write. Discarding at
  // most 2/3 of one base APU cycle is safer than carrying a remainder whose
  // denominator changed across the clock boundary.
  oneBusSoundTimestampRemainder = 0;
  oneBusSoundHookRemainder = 0;
 }
}

uint8 X6502_GetOneBusClockMultiplier(void)
{
 return oneBusClockMultiplier;
}

uint32 X6502_GetPPUTimestamp48(void)
{
 return ppuTimestamp48;
}

void X6502_SetOpcodeDebugDecryptionEnabled(uint8 enabled)
{
 opcodeDebugDecryptionEnabled = enabled ? 1 : 0;
}

uint8 X6502_IsOpcodeDebugDecryptionEnabled(void)
{
 return opcodeDebugDecryptionEnabled;
}

static INLINE uint8 X6502_DecodeOpcode(uint8 b1)
{
 // Fast-forward R1: ordinary NES software has no OneBus opcode transform.
 // This is the overwhelmingly hot path, so return after a single predictable
 // test instead of evaluating every VT/OneBus encryption mode per instruction.
 const uint8 mode = encryptOpcodes;
 if (!mode) return b1;

 switch (mode)
 {
  case 15: // VT32 XOR A1
   return (uint8)(b1 ^ 0xA1);
  case 16: // VT32 XOR 7E
   return (uint8)(b1 ^ 0x7E);
  case 10:
   return (uint8)(b1 & ~0x36 | b1 >> 1 & 0x12 | b1 << 1 & 0x24);
  case 11:
   if (encryptOpcodesConfig & 0x02)
    b1 = (uint8)(b1 & ~0x30 | b1 >> 1 & 0x10 | b1 << 1 & 0x20);
   if (encryptOpcodesConfig & 0x40)
    b1 = (uint8)(b1 & ~0xC6 | b1 >> 1 & 0x42 | b1 << 1 & 0x84);
   return b1;
  case 12:
   return (uint8)(b1 & ~0xC6 | b1 >> 1 & 0x42 | b1 << 1 & 0x84);
  case 14:
   return (uint8)(b1 & ~0xC0 | b1 >> 1 & 0x40 | b1 << 1 & 0x80);
  case 17: // Stage 1 $4169: Taikee D1<->D4
   return (uint8)((b1 & ~0x12) | ((b1 & 0x02) << 3) | ((b1 & 0x10) >> 3));
  case 18: // Stage 1 $4169: Jungletac D5<->D6
   return (uint8)((b1 & ~0x60) | ((b1 & 0x20) << 1) | ((b1 & 0x40) >> 1));
  default:
   return b1;
 }
}

uint8 X6502_DecodeOpcodeForDebug(uint8 b1)
{
 if (!opcodeDebugDecryptionEnabled)
  return b1;
 return X6502_DecodeOpcode(b1);
}

void (*MapIRQHook)(int a);

#define ADDCYC(x) \
{                 \
 int __x=x;       \
 _tcount+=__x;    \
 timestamp+=__x;  \
 /* Fast-forward R1: multiplier==1 is the normal NES/VT03/VT32 path.  The old \
  * generic formula performed a runtime divide and modulo for EVERY CPU timing \
  * update even when dividing by one.  Keep that work exclusively in VT369 3x. */ \
 if(oneBusClockMultiplier==1) { \
  _count-=__x*48; \
  ppuTimestamp48+=(uint32)(__x*48); \
  if(!overclocking) soundtimestamp+=(uint32)__x; \
 } else { \
  _count-=__x*16; \
  ppuTimestamp48+=(uint32)(__x*16); \
  if(!overclocking) { \
   const int __st=(int)oneBusSoundTimestampRemainder+__x; \
   soundtimestamp+=(uint32)(__st/3); \
   oneBusSoundTimestampRemainder=(uint8)(__st%3); \
  } \
 } \
}

// FCEUX 2.7-style low-overhead hook lists.  These are intentionally null while
// Lua (or another client) has no CPU memory hook registered.
static X6502_MemHook* readMemHook = nullptr;
static X6502_MemHook* writeMemHook = nullptr;
static X6502_MemHook* execMemHook = nullptr;

static X6502_MemHook** X6502_GetMemHookList(enum X6502_MemHook::Type type)
{
    switch (type)
    {
    case X6502_MemHook::Read:  return &readMemHook;
    case X6502_MemHook::Write: return &writeMemHook;
    case X6502_MemHook::Exec:  return &execMemHook;
    default:                   return nullptr;
    }
}

void X6502_MemHook::Add(enum X6502_MemHook::Type type,
    void (*func)(unsigned int address, unsigned int value, void *userData),
    void *userData)
{
    X6502_MemHook **hookStart = X6502_GetMemHookList(type);
    if (hookStart == nullptr || func == nullptr)
        return;

    X6502_MemHook *tail = nullptr;
    for (X6502_MemHook *hook = *hookStart; hook != nullptr; hook = hook->next)
    {
        if (hook->func == func && hook->userData == userData)
        {
            ++hook->refCount;
            return;
        }
        tail = hook;
    }

    X6502_MemHook *newHook = new X6502_MemHook();
    newHook->type = type;
    newHook->func = func;
    newHook->userData = userData;
    newHook->refCount = 1;

    if (tail != nullptr)
        tail->next = newHook;
    else
        *hookStart = newHook;
}

void X6502_MemHook::Remove(enum X6502_MemHook::Type type,
    void (*func)(unsigned int address, unsigned int value, void *userData),
    void *userData)
{
    X6502_MemHook **hookStart = X6502_GetMemHookList(type);
    if (hookStart == nullptr || func == nullptr)
        return;

    X6502_MemHook *prev = nullptr;
    X6502_MemHook *hook = *hookStart;
    while (hook != nullptr)
    {
        if (hook->func == func && hook->userData == userData)
        {
            if (--hook->refCount <= 0)
            {
                if (prev != nullptr)
                    prev->next = hook->next;
                else
                    *hookStart = hook->next;
                delete hook;
            }
            return;
        }
        prev = hook;
        hook = hook->next;
    }
}

//normal memory read
static INLINE uint8 RdMem(unsigned int A)
{
 // Stage 3.6.6c v1.1: direct CartBR read fast path.
 // Preserve the handler table as authority. Only bypass the indirect call
 // when this exact address is currently mapped to side-effect-free CartBR.
 //
 // RP2A03 accuracy note: $4015 is read through the CPU/APU internal bus.
 // The CPU receives the APU status value, but that read does not replace the
 // value being driven/held on the external CPU data bus.
 readfunc stage366cReader = ARead[A];
 uint8 readValue;
 if (stage366cReader == CartBR)
 {
  uint8* stage366cBase = Page[A >> 11];
  readValue = stage366cBase ? *(uint8*)((uintptr_t)stage366cBase + (uintptr_t)A) : X.DB;
 }
 else
 {
  readValue = stage366cReader(A);
 }

 if (A != 0x4015)
  _DB = readValue;

 if (readMemHook)
 {
  readMemHook->call(A, readValue);
 }
 return(readValue);
}

//normal memory write
static INLINE void WrMem(unsigned int A, uint8 V)
{
	// Every CPU write cycle drives the external data bus.
	_DB = V;
	BWrite[A](A,V);
  if (writeMemHook)
  {
      writeMemHook->call(A, V);
  }
}

static INLINE uint8 RdRAM(unsigned int A)
{
  _DB=ARead[A](A);
  if (readMemHook)
  {
      readMemHook->call(A, _DB);
  }
  //bbit edited: this was changed so cheat substituion would work
  // return(_DB=RAM[A]);
  return(_DB);
}

static INLINE void WrRAM(unsigned int A, uint8 V)
{
  // Internal RAM writes still drive the CPU data bus.
  _DB=V;
	RAM[A]=V;
  if (writeMemHook)
  {
      writeMemHook->call(A, V);
  }
}

uint8 X6502_DMR(uint32 A)
{
 ADDCYC(1);
 uint8 readValue=ARead[A](A);
 if (A != 0x4015)
  _DB=readValue;
  if (readMemHook)
  {
      readMemHook->call(A, readValue);
  }
 return(readValue);
}

void X6502_DMW(uint32 A, uint8 V)
{
 ADDCYC(1);
 _DB=V;
 BWrite[A](A,V);
  if (writeMemHook)
  {
      writeMemHook->call(A, V);
  }
}

#define PUSH(V) \
{       \
 uint8 VTMP=V;  \
 WrRAM(0x100+_S,VTMP);  \
 _S--;  \
}

#define POP() RdRAM(0x100+(++_S))

static uint8 ZNTable[256];
/* Some of these operations will only make sense if you know what the flag
   constants are. */

#define X_ZN(zort)      _P&=~(Z_FLAG|N_FLAG);_P|=ZNTable[zort]
#define X_ZNT(zort)  _P|=ZNTable[zort]

#define JR(cond);  \
{    \
 if(cond)  \
 {  \
  uint32 tmp;  \
  int32 disp;  \
  disp=(int8)RdMem(_PC);  \
  _PC++;  \
  ADDCYC(1);  \
  tmp=_PC;  \
  _PC+=disp;  \
  if((tmp^_PC)&0x100)  \
  ADDCYC(1);  \
 }  \
 else _PC++;  \
}


#define LDA     _A=x;X_ZN(_A)
#define LDX     _X=x;X_ZN(_X)
#define LDY  _Y=x;X_ZN(_Y)

/*  All of the freaky arithmetic operations. */
#define AND  _A&=x;X_ZN(_A)
#define BIT  _P&=~(Z_FLAG|V_FLAG|N_FLAG);_P|=ZNTable[x&_A]&Z_FLAG;_P|=x&(V_FLAG|N_FLAG)
#define EOR  _A^=x;X_ZN(_A)
#define ORA  _A|=x;X_ZN(_A)

#define ADC  {  \
        uint32 l=_A+x+(_P&1);  \
        _P&=~(Z_FLAG|C_FLAG|N_FLAG|V_FLAG);  \
        _P|=((((_A^x)&0x80)^0x80) & ((_A^l)&0x80))>>1;  \
        _P|=(l>>8)&C_FLAG;  \
        _A=l;  \
        X_ZNT(_A);  \
       }

#define SBC  {  \
        uint32 l=_A-x-((_P&1)^1);  \
        _P&=~(Z_FLAG|C_FLAG|N_FLAG|V_FLAG);  \
        _P|=((_A^l)&(_A^x)&0x80)>>1;  \
        _P|=((l>>8)&C_FLAG)^C_FLAG;  \
        _A=l;  \
        X_ZNT(_A);  \
       }

#define CMPL(a1,a2) {  \
         uint32 t=a1-a2;  \
         X_ZN(t&0xFF);  \
         _P&=~C_FLAG;  \
         _P|=((t>>8)&C_FLAG)^C_FLAG;  \
		    }

/* Special undocumented operation.  Very similar to CMP. */
#define AXS      {  \
                     uint32 t=(_A&_X)-x;    \
                     X_ZN(t&0xFF);      \
                     _P&=~C_FLAG;       \
         _P|=((t>>8)&C_FLAG)^C_FLAG;  \
         _X=t;  \
        }

#define CMP    CMPL(_A,x)
#define CPX    CMPL(_X,x)
#define CPY          CMPL(_Y,x)

/* The following operations modify the byte being worked on. */
#define DEC         x--;X_ZN(x)
#define INC    x++;X_ZN(x)

#define ASL  _P&=~C_FLAG;_P|=x>>7;x<<=1;X_ZN(x)
#define LSR  _P&=~(C_FLAG|N_FLAG|Z_FLAG);_P|=x&1;x>>=1;X_ZNT(x)

/* For undocumented instructions, maybe for other things later... */
#define LSRA  _P&=~(C_FLAG|N_FLAG|Z_FLAG);_P|=_A&1;_A>>=1;X_ZNT(_A)

#define ROL  {  \
     uint8 l=x>>7;  \
     x<<=1;  \
     x|=_P&C_FLAG;  \
     _P&=~(Z_FLAG|N_FLAG|C_FLAG);  \
     _P|=l;  \
     X_ZNT(x);  \
    }
#define ROR  {  \
     uint8 l=x&1;  \
     x>>=1;  \
     x|=(_P&C_FLAG)<<7;  \
     _P&=~(Z_FLAG|N_FLAG|C_FLAG);  \
     _P|=l;  \
     X_ZNT(x);  \
		}

/* Icky icky thing for some undocumented instructions.  Can easily be
   broken if names of local variables are changed.
*/

/* Absolute */
#define GetAB(target)   \
{  \
 target=RdMem(_PC);  \
 _PC++;  \
 target|=RdMem(_PC)<<8;  \
 _PC++;  \
}

/* Absolute Indexed(for reads) */
#define GetABIRD(target, i)  \
{  \
 unsigned int tmp;  \
 GetAB(tmp);  \
 target=tmp;  \
 target+=i;  \
 if((target^tmp)&0x100)  \
 {  \
  target&=0xFFFF;  \
  RdMem((target&0x00FF)|(tmp&0xFF00));  \
  ADDCYC(1);  \
 }  \
}

/* Absolute Indexed(for writes and rmws) */
#define GetABIWR(target, i)  \
{  \
 unsigned int rt;  \
 GetAB(rt);  \
 target=rt;  \
 target+=i;  \
 target&=0xFFFF;  \
 RdMem((target&0x00FF)|(rt&0xFF00));  \
}

/* Zero Page */
#define GetZP(target)  \
{  \
 target=RdMem(_PC);   \
 _PC++;  \
}

/* Zero Page Indexed */
#define GetZPI(target,i)  \
{  \
 target=i+RdMem(_PC);  \
 _PC++;  \
}

/* Indexed Indirect */
#define GetIX(target)  \
{  \
 uint8 tmp;  \
 tmp=RdMem(_PC);  \
 _PC++;  \
 tmp+=_X;  \
 target=RdRAM(tmp);  \
 tmp++;    \
 target|=RdRAM(tmp)<<8;  \
}

/* Indirect Indexed(for reads) */
#define GetIYRD(target)  \
{  \
 unsigned int rt;  \
 uint8 tmp;  \
 tmp=RdMem(_PC);  \
 _PC++;  \
 rt=RdRAM(tmp);  \
 tmp++;  \
 rt|=RdRAM(tmp)<<8;  \
 target=rt;  \
 target+=_Y;  \
 if((target^rt)&0x100)  \
 {  \
  target&=0xFFFF;  \
  RdMem((target&0x00FF)|(rt&0xFF00));  \
  ADDCYC(1);  \
 }  \
}

/* Indirect Indexed(for writes and rmws) */
#define GetIYWR(target)  \
{  \
 unsigned int rt;  \
 uint8 tmp;  \
 tmp=RdMem(_PC);  \
 _PC++;  \
 rt=RdRAM(tmp);  \
 tmp++;  \
 rt|=RdRAM(tmp)<<8;  \
 target=rt;  \
 target+=_Y;  \
 target&=0xFFFF; \
 RdMem((target&0x00FF)|(rt&0xFF00));  \
}

/* AccuracyCoin / RP2A03 unstable SH* stores.
 *
 * SHA/AHX, SHX, SHY and SHS/TAS use the unindexed base-address high
 * byte for the stored value, but a page crossing can also corrupt the
 * high byte of the final write address.  Keep the normal indexed-store
 * dummy read, then apply that address-bus corruption separately.
 *
 * If a DMC DMA asserts RDY immediately before the dummy-read cycle, the
 * NMOS quirk changes only the value path: the register value is written
 * without the usual AND against (base high + 1).  Page-cross address
 * corruption remains active.
 */
#define GetSH_ABI(target, base, index, valueReg, value) \
{ \
 GetAB(base); \
 target=(base+(index))&0xFFFF; \
 RdMem((target&0x00FF)|(base&0xFF00)); \
 value=X6502_SHHadDmcDma() ? (uint8)(valueReg) : (uint8)((valueReg)&(((base>>8)+1)&0xFF)); \
 if(((target^base)&0xFF00)!=0) \
  target=(target&0x00FF)|((((target>>8)&(valueReg))&0xFF)<<8); \
}

#define GetSH_IY(target, base, valueReg, value) \
{ \
 uint8 shzp; \
 shzp=RdMem(_PC); \
 _PC++; \
 base=RdRAM(shzp); \
 shzp++; \
 base|=RdRAM(shzp)<<8; \
 target=(base+_Y)&0xFFFF; \
 RdMem((target&0x00FF)|(base&0xFF00)); \
 value=X6502_SHHadDmcDma() ? (uint8)(valueReg) : (uint8)((valueReg)&(((base>>8)+1)&0xFF)); \
 if(((target^base)&0xFF00)!=0) \
  target=(target&0x00FF)|((((target>>8)&(valueReg))&0xFF)<<8); \
}

/* Now come the macros to wrap up all of the above stuff addressing mode functions
   and operation macros.  Note that operation macros will always operate(redundant
   redundant) on the variable "x".
*/

#define RMW_A(op) {uint8 x=_A; op; _A=x; break; } /* Meh... */
#define RMW_AB(op) {unsigned int A; uint8 x; GetAB(A); x=RdMem(A); WrMem(A,x); op; WrMem(A,x); break; }
#define RMW_ABI(reg,op) {unsigned int A; uint8 x; GetABIWR(A,reg); x=RdMem(A); WrMem(A,x); op; WrMem(A,x); break; }
#define RMW_ABX(op)  RMW_ABI(_X,op)
#define RMW_ABY(op)  RMW_ABI(_Y,op)
#define RMW_IX(op)  {unsigned int A; uint8 x; GetIX(A); x=RdMem(A); WrMem(A,x); op; WrMem(A,x); break; }
#define RMW_IY(op)  {unsigned int A; uint8 x; GetIYWR(A); x=RdMem(A); WrMem(A,x); op; WrMem(A,x); break; }
#define RMW_ZP(op)  {uint8 A; uint8 x; GetZP(A); x=RdRAM(A); op; WrRAM(A,x); break; }
#define RMW_ZPX(op) {uint8 A; uint8 x; GetZPI(A,_X); x=RdRAM(A); op; WrRAM(A,x); break;}

#define LD_IM(op)  {uint8 x; x=RdMem(_PC); _PC++; op; break;}
#define LD_ZP(op)  {uint8 A; uint8 x; GetZP(A); x=RdRAM(A); op; break;}
#define LD_ZPX(op)  {uint8 A; uint8 x; GetZPI(A,_X); x=RdRAM(A); op; break;}
#define LD_ZPY(op)  {uint8 A; uint8 x; GetZPI(A,_Y); x=RdRAM(A); op; break;}
#define LD_AB(op)  {unsigned int A; FCEU_MAYBE_UNUSED uint8 x; GetAB(A); x=RdMem(A); op; break; }
#define LD_ABI(reg,op)  {unsigned int A; FCEU_MAYBE_UNUSED uint8 x; GetABIRD(A,reg); x=RdMem(A); op; break;}
#define LD_ABX(op)  LD_ABI(_X,op)
#define LD_ABY(op)  LD_ABI(_Y,op)
#define LD_IX(op)  {unsigned int A; uint8 x; GetIX(A); x=RdMem(A); op; break;}
#define LD_IY(op)  {unsigned int A; uint8 x; GetIYRD(A); x=RdMem(A); op; break;}

#define ST_ZP(r)  {uint8 A; GetZP(A); WrRAM(A,r); break;}
#define ST_ZPX(r)  {uint8 A; GetZPI(A,_X); WrRAM(A,r); break;}
#define ST_ZPY(r)  {uint8 A; GetZPI(A,_Y); WrRAM(A,r); break;}
#define ST_AB(r)  {unsigned int A; GetAB(A); WrMem(A,r); break;}
#define ST_ABI(reg,r)  {unsigned int A; GetABIWR(A,reg); WrMem(A,r); break; }
#define ST_ABX(r)  ST_ABI(_X,r)
#define ST_ABY(r)  ST_ABI(_Y,r)
#define ST_IX(r)  {unsigned int A; GetIX(A); WrMem(A,r); break; }
#define ST_IY(r)  {unsigned int A; GetIYWR(A); WrMem(A,r); break; }

static uint8 CycTable[256] =
{
/*0x00*/ 7,6,2,8,3,3,5,5,3,2,2,2,4,4,6,6,
/*0x10*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
/*0x20*/ 6,6,2,8,3,3,5,5,4,2,2,2,4,4,6,6,
/*0x30*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
/*0x40*/ 6,6,2,8,3,3,5,5,3,2,2,2,3,4,6,6,
/*0x50*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
/*0x60*/ 6,6,2,8,3,3,5,5,4,2,2,2,5,4,6,6,
/*0x70*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
/*0x80*/ 2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4,
/*0x90*/ 2,6,2,6,4,4,4,4,2,5,2,5,5,5,5,5,
/*0xA0*/ 2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4,
/*0xB0*/ 2,5,2,5,4,4,4,4,2,4,2,4,4,4,4,4,
/*0xC0*/ 2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6,
/*0xD0*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
/*0xE0*/ 2,6,3,8,3,3,5,5,2,2,2,2,4,4,6,6,
/*0xF0*/ 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
};

int X6502_GetOpcodeCycles( int op )
{
	return CycTable[op];
}

void X6502_AddCycles(int cycles)
{
 if(cycles > 0)
  ADDCYC(cycles);
}

void X6502_IRQBegin(int w)
{
 _IRQlow|=w;
}

void X6502_IRQEnd(int w)
{
 _IRQlow&=~w;
}

void TriggerNMI(void)
{
 _IRQlow|=FCEU_IQNMI;
}

void TriggerNMI2(void)
{
 _IRQlow|=FCEU_IQNMI2;
}

void X6502_Reset(void)
{
 _IRQlow=FCEU_IQRESET;
}
/**
* Initializes the 6502 CPU
**/
void X6502_Init(void)
{
	unsigned int i;

	// Initialize the CPU structure
	memset((void *)&X,0,sizeof(X));

	for(i = 0; i < sizeof(ZNTable); i++)
	{
		if(!i)
		{
			ZNTable[i] = Z_FLAG;
		}
		else if ( i & 0x80 )
		{
			ZNTable[i] = N_FLAG;
		}
		else
		{
			ZNTable[i] = 0;
		}
	}
}

extern int StackAddrBackup;
void X6502_Power(void)
{
 _count=_tcount=_IRQlow=_PC=_A=_X=_Y=_P=_PI=_DB=_jammed=0;
 _S=0xFD;
 timestamp=soundtimestamp=0;
 ppuTimestamp48=0;
 oneBusClockMultiplier=1;
 oneBusSoundTimestampRemainder=oneBusSoundHookRemainder=0;
 X6502_Reset();
 StackAddrBackup = -1;
}

template <bool Stage366bDebugPath>
static void X6502_RunCore(int32 cycles)
{
  uint64 stage366bInstructionBatch = 0;
  if(PAL)
   cycles*=15;    // 15*4=60
  else
   cycles*=16;    // 16*4=64

  _count+=cycles;
extern int test; test++;
  while(_count>0)
  {
   int32 temp;
   uint8 b1;

   if(_IRQlow)
   {
    if(_IRQlow&FCEU_IQRESET)
    {
	 DEBUG( if(debug_loggingCD) LogCDVectors(0xFFFC); )
     _PC=RdMem(0xFFFC);
     _PC|=RdMem(0xFFFD)<<8;
     _jammed=0;
     _PI=_P=I_FLAG;
     _IRQlow&=~FCEU_IQRESET;
    }
    else if(_IRQlow&FCEU_IQNMI2)
     {
     _IRQlow&=~FCEU_IQNMI2;
     _IRQlow|=FCEU_IQNMI;
    }
    else if(_IRQlow&FCEU_IQNMI)
    {
     if(!_jammed)
     {
      ADDCYC(7);
      PUSH(_PC>>8);
      PUSH(_PC);
      PUSH((_P&~B_FLAG)|(U_FLAG));
      _P|=I_FLAG;
	  DEBUG( if(debug_loggingCD) LogCDVectors(0xFFFA) );
      _PC=RdMem(0xFFFA);
      _PC|=RdMem(0xFFFB)<<8;
      _IRQlow&=~FCEU_IQNMI;
     }
    }
    else
    {
     if(!(_PI&I_FLAG) && !_jammed)
     {
      ADDCYC(7);
      PUSH(_PC>>8);
      PUSH(_PC);
      PUSH((_P&~B_FLAG)|(U_FLAG));
      _P|=I_FLAG;
	  DEBUG( if(debug_loggingCD) LogCDVectors(0xFFFE) );
      _PC=RdMem(0xFFFE);
      _PC|=RdMem(0xFFFF)<<8;
     }
    }
    _IRQlow&=~(FCEU_IQTEMP);
    if(_count<=0)
    {
     _PI=_P;
     if (!Stage366bDebugPath)
     {
      if (stage366bInstructionBatch)
       IncrementInstructionsCountersBy(stage366bInstructionBatch);
      StackAddrBackup = X.S;
     }
     return;
     } //Should increase accuracy without a
              //major speed hit.
   }


	// Stage 3.6.6b: ordinary gameplay skips the expensive debugger decoder.
   if (Stage366bDebugPath)
   {
    DEBUG( DebugCycle() );
    IncrementInstructionsCounters();
   }
   else
   {
    ++stage366bInstructionBatch;
   }

   _PI=_P;
   b1=X6502_DecodeOpcode(RdMem(_PC));

   /* Decode every OneBus protection mode before cycle lookup.  Older code
    * decoded the bit-permutation modes after CycTable[], producing timing for
    * the encrypted byte instead of the instruction that actually executes. */
   ADDCYC(CycTable[b1]);

   temp=_tcount;
   _tcount=0;
   if(MapIRQHook) MapIRQHook(temp);
   
   // The sound hook below may perform a DMC DMA.  Reset the per-opcode
   // marker immediately before servicing it; SH*/TAS consumes the result later
   // in this same instruction.
   dmcDmaDuringCurrentInstruction = 0;
   if (!overclocking)
   {
    int32 soundtemp = temp;
    if (oneBusClockMultiplier == 3)
    {
     const int32 total = (int32)oneBusSoundHookRemainder + temp;
     soundtemp = total / 3;
     oneBusSoundHookRemainder = (uint8)(total % 3);
    }
    if (soundtemp > 0) FCEU_SoundCPUHook(soundtemp);
   }
   if (execMemHook)
   {
       execMemHook->call(_PC, 0);
   }
   _PC++;

   const uint8 executedOpcode = b1;
   switch(b1)
   {
    #include "ops.inc"
   }
   /* VT3x $411E changes opcode scrambling only after the next JMP has
    * completed, so the JMP itself is decoded using the previous mode. */
   if (encryptOpcodesPending && (executedOpcode == 0x4C || executedOpcode == 0x6C))
   {
    encryptOpcodes = encryptOpcodesPendingMode;
    encryptOpcodesPending = 0;
   }
  }
  if (!Stage366bDebugPath)
  {
   if (stage366bInstructionBatch)
    IncrementInstructionsCountersBy(stage366bInstructionBatch);
   // Keep stack tracking synchronized before a future switch to Debug path.
   StackAddrBackup = X.S;
  }
}

void X6502_RunNormal(int32 cycles)
{
 X6502_RunCore<false>(cycles);
}

void X6502_RunDebug(int32 cycles)
{
 X6502_RunCore<true>(cycles);
}

void X6502_RunAuto(int32 cycles)
{
 // Stage 3.5 Lua memory hooks may invoke debugger APIs from inside CPU callbacks.
 // Keep their instruction/debug timing identical to the original path.
 if (readMemHook || writeMemHook || execMemHook || FCEUI_DebugCycleNeeded())
  X6502_RunDebug(cycles);
 else
  X6502_RunNormal(cycles);
}


//--------------------------
//---Called from debuggers
void FCEUI_NMI(void)
{
 _IRQlow|=FCEU_IQNMI;
}

void FCEUI_IRQ(void)
{
 _IRQlow|=FCEU_IQTEMP;
}

void FCEUI_GetIVectors(uint16 *reset, uint16 *irq, uint16 *nmi)
{
 fceuindbg=1;

 *reset=RdMem(0xFFFC);
 *reset|=RdMem(0xFFFD)<<8;
 *nmi=RdMem(0xFFFA);
 *nmi|=RdMem(0xFFFB)<<8;
 *irq=RdMem(0xFFFE);
 *irq|=RdMem(0xFFFF)<<8;
 fceuindbg=0;
}

//the opsize table is used to quickly grab the instruction sizes (in bytes)
const uint8 opsize[256] = {
#ifdef BRK_3BYTE_HACK
/*0x00*/	3, //BRK
#else
/*0x00*/	1, //BRK
#endif
/*0x01*/      2,0,0,0,2,2,0,1,2,1,0,0,3,3,0,
/*0x10*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
/*0x20*/	3,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0,
/*0x30*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
/*0x40*/	1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0,
/*0x50*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
/*0x60*/	1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0,
/*0x70*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
/*0x80*/	0,2,0,0,2,2,2,0,1,0,1,0,3,3,3,0,
/*0x90*/	2,2,0,0,2,2,2,0,1,3,1,0,0,3,0,0,
/*0xA0*/	2,2,2,0,2,2,2,0,1,2,1,0,3,3,3,0,
/*0xB0*/	2,2,0,0,2,2,2,0,1,3,1,0,3,3,3,0,
/*0xC0*/	2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0,
/*0xD0*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
/*0xE0*/	2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0,
/*0xF0*/	2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0
};


//the optype table is a quick way to grab the addressing mode for any 6502 opcode
//
//  0 = Implied\Accumulator\Immediate\Branch\NULL
//  1 = (Indirect,X)
//  2 = Zero Page
//  3 = Absolute
//  4 = (Indirect),Y
//  5 = Zero Page,X
//  6 = Absolute,Y
//  7 = Absolute,X
//  8 = Zero Page,Y
//
const uint8 optype[256] = {
/*0x00*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0x10*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
/*0x20*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0x30*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
/*0x40*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0x50*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
/*0x60*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0x70*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
/*0x80*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0x90*/	0,4,0,3,5,5,8,8,0,6,0,6,7,7,6,6,
/*0xA0*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0xB0*/	0,4,0,3,5,5,8,8,0,6,0,6,7,7,6,6,
/*0xC0*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0xD0*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
/*0xE0*/	0,1,0,1,2,2,2,2,0,0,0,0,3,3,3,3,
/*0xF0*/	0,4,0,3,5,5,5,5,0,6,0,6,7,7,7,7,
};

// the opwrite table aids in predicting the value written for any 6502 opcode
//
//  0 = No value written
//  1 = Write from A
//  2 = Write from X
//  3 = Write from Y
//  4 = Write from P
//  5 = ASL (SLO)
//  6 = LSR (SRE)
//  7 = ROL (RLA)
//  8 = ROR (RRA)
//  9 = INC (ISC)
// 10 = DEC (DCP)
// 11 = (SAX)
// 12 = (AHX)
// 13 = (SHY)
// 14 = (SHX)
// 15 = (TAS)

const uint8 opwrite[256] = {
/*0x00*/	 0, 0, 0, 5, 0, 0, 5, 5, 4, 0, 0, 0, 0, 0, 5, 5,
/*0x10*/	 0, 0, 0, 5, 0, 0, 5, 5, 0, 0, 0, 5, 0, 0, 5, 5,
/*0x20*/	 0, 0, 0, 7, 0, 0, 7, 7, 0, 0, 7, 0, 0, 0, 7, 7,
/*0x30*/	 0, 0, 0, 7, 0, 0, 7, 7, 0, 0, 0, 7, 0, 0, 7, 7,
/*0x40*/	 0, 0, 0, 6, 0, 0, 6, 6, 1, 0, 6, 0, 0, 0, 6, 6,
/*0x50*/	 0, 0, 0, 6, 0, 0, 6, 6, 0, 0, 0, 6, 0, 0, 6, 6,
/*0x60*/	 0, 0, 0, 8, 0, 0, 8, 8, 0, 0, 8, 0, 0, 0, 8, 8,
/*0x70*/	 0, 0, 0, 8, 0, 0, 8, 8, 0, 0, 0, 8, 0, 0, 8, 8,
/*0x80*/	 0, 1, 0,11, 3, 1, 2,11, 0, 0, 0, 0, 3, 1, 2,11,
/*0x90*/	 0, 1, 0,12, 3, 1, 2,11, 0, 1, 0,15,13, 1,14,12,
/*0xA0*/	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
/*0xB0*/	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
/*0xC0*/	 0, 0, 0,10, 0, 0,10,10, 0, 0, 0, 0, 0, 0,10,10,
/*0xD0*/	 0, 0, 0,10, 0, 0,10,10, 0, 0, 0,10, 0, 0,10,10,
/*0xE0*/	 0, 0, 0, 9, 0, 0, 9, 9, 0, 0, 0, 0, 0, 0, 9, 9,
/*0xF0*/	 0, 0, 0, 9, 0, 0, 9, 9, 0, 0, 0, 9, 0, 0, 9, 9,
};
