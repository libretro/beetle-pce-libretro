/* Mednafen - Multi-system Emulator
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
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/* The PSG is elsewhere. The registers of the timer and the interrupts, and the
 * extra cycle for the VDC and VCE, are up to whoever handles the I/O page. */

#include <string.h>

#include "../mednafen.h"
#include "huc6280.h"

#define N_FLAG 0x80
#define V_FLAG 0x40
#define T_FLAG 0x20
#define B_FLAG 0x10
#define D_FLAG 0x08
#define I_FLAG 0x04
#define Z_FLAG 0x02
#define C_FLAG 0x01

#define TIMER_PERIOD (1024 * 3)

/* In IRQlow while the CPU runs, for what is in IRQSample and IFlagSample */
#define NOTED_IRQS 0x200
#define NOTED_FLAG 0x400

/* As above, for when IRQLook has to be worked out again */
#define LOOK_AGAIN 0x800

#define IRQ_NOTES (NOTED_IRQS | NOTED_FLAG | LOOK_AGAIN)

enum
{
   IBM_TIA = 1,
   IBM_TAI,
   IBM_TDD,
   IBM_TII,
   IBM_TIN
};

HuC6280_t HuCPU;

static INLINE void set_mpr(HuC6280_t *cpu, unsigned i, uint8_t bank)
{
   uint8_t *r        = cpu->FastMap[bank];
   uint8_t *w        = cpu->FastMapW[bank];

   cpu->MPR[i]       = bank;
   cpu->FastPageR[i] = r ? (uintptr_t)r - i * 8192 : 0;
   cpu->FastPageW[i] = w ? (uintptr_t)w - i * 8192 : 0;
}

void HuC6280_FlushMPRCache(void)
{
   unsigned i;

   for (i = 0; i < 9; i++)
      set_mpr(&HuCPU, i, HuCPU.MPR[i & 0x7]);
}

/* With overclocking, the CPU counts in fractions of a clock while it runs. */
static INLINE void time_from_cpu(HuC6280_t *cpu)
{
   if (MDFN_LIKELY(cpu->overclock_rate == 1))
      cpu->timestamp      = cpu->fine_ts;
   else
   {
      cpu->timestamp      = cpu->fine_ts / cpu->overclock_rate;
      cpu->timestamp_frac = cpu->fine_ts % cpu->overclock_rate;
   }
}

static INLINE void time_to_cpu(HuC6280_t *cpu)
{
   cpu->fine_ts = cpu->timestamp * cpu->overclock_rate + cpu->timestamp_frac;
}

static void set_fine_event(HuC6280_t *cpu)
{
   cpu->fine_event_ts = cpu->next_event_ts * cpu->overclock_rate;
}

static void calc_next_event(HuC6280_t *cpu)
{
   /* The timer counts from when it was last looked at. */
   int32_t next_event      = cpu->timer_div
      - (int32_t)(cpu->timestamp - cpu->timer_lastts);
   const int32_t next_user = cpu->next_user_event_ts - cpu->timestamp;

   if (next_event > next_user)
      next_event = next_user;

   cpu->next_event_ts = cpu->timestamp + next_event;
   set_fine_event(cpu);
}

/* Leaves it to the caller to work out the next event */
static void timer_sync(HuC6280_t *cpu)
{
   cpu->timer_div -= (int32_t)(cpu->timestamp - cpu->timer_lastts);

   while (cpu->timer_div <= 0)
   {
      int32_t reload_div = TIMER_PERIOD;

      if (cpu->timer_inreload)
      {
         cpu->timer_value    = cpu->timer_load;
         cpu->timer_inreload = false;
         reload_div--;
      }
      else if (cpu->timer_status && --cpu->timer_value < 0)
      {
         cpu->timer_inreload = true;
         cpu->IRQlow        |= HUC6280_TIMER;
         reload_div          = 1;
      }

      cpu->timer_div += reload_div;
   }

   cpu->timer_lastts = cpu->timestamp;
}

static void run_events(HuC6280_t *cpu)
{
   timer_sync(cpu);

   if ((int32_t)(cpu->next_user_event_ts - cpu->timestamp) <= 0)
   {
      /* It may steal cycles: its answer counts from where it leaves off. */
      const int32_t next_user_event = cpu->EventHandler(cpu->timestamp);
      cpu->next_user_event_ts       = cpu->timestamp + next_user_event;
   }

   calc_next_event(cpu);
}

void HuC6280_SetEvent(int32_t cycles)
{
   HuCPU.next_user_event_ts = HuCPU.timestamp + cycles;
   calc_next_event(&HuCPU);
}

void HuC6280_SetOverclock(uint32_t rate)
{
   HuCPU.overclock_rate  = rate ? rate : 1;
   HuCPU.timestamp_frac %= HuCPU.overclock_rate;
   set_fine_event(&HuCPU);
}

void HuC6280_SyncAndResetTimestamp(uint32_t ts_base)
{
   const uint32_t moved      = ts_base - HuCPU.timestamp;

   timer_sync(&HuCPU);

   HuCPU.next_event_ts      += moved;
   HuCPU.next_user_event_ts += moved;
   HuCPU.timer_lastts        = ts_base;
   HuCPU.timestamp           = ts_base;
   set_fine_event(&HuCPU);
}

/* These four are called by the CPU, and everything that they call sees the
 * time in clocks. */
static NO_INLINE void events_slow(HuC6280_t *cpu)
{
   time_from_cpu(cpu);
   run_events(cpu);
   time_to_cpu(cpu);
}

static NO_INLINE uint8_t read_slow(HuC6280_t *cpu, uint32_t address)
{
   uint8_t ret;
   const unsigned bank = cpu->MPR[address >> 13];

   time_from_cpu(cpu);
   ret = cpu->ReadMap[bank]((bank << 13) | (address & 0x1FFF));
   time_to_cpu(cpu);
   return ret;
}

static NO_INLINE void write_slow(HuC6280_t *cpu, uint32_t address, uint8_t V)
{
   const unsigned bank = cpu->MPR[address >> 13];

   time_from_cpu(cpu);
   cpu->WriteMap[bank]((bank << 13) | (address & 0x1FFF), V);
   time_to_cpu(cpu);
}

/* The interrupts that count for an instruction are those before its last cycle.
 * Nothing but these functions changes them, so they are only noted here, by what
 * comes in that cycle or after it. */
static void note_irqs(HuC6280_t *cpu)
{
   if (!(cpu->IRQlow & NOTED_IRQS))
   {
      cpu->IRQSample = cpu->IRQlow & cpu->IRQMask;
      cpu->IRQlow   |= NOTED_IRQS;
   }
}

static NO_INLINE void last_events(HuC6280_t *cpu)
{
   note_irqs(cpu);
   events_slow(cpu);
}

/* Some cycles and the last one, for when an event is due in any of them */
static NO_INLINE void last_cycles(HuC6280_t *cpu, uint32_t cycles)
{
   cpu->fine_ts += cycles * cpu->cycle_cost;
   if ((int32_t)(cpu->fine_event_ts - cpu->fine_ts) <= 0)
      events_slow(cpu);

   cpu->fine_ts += cpu->cycle_cost;
   if ((int32_t)(cpu->fine_event_ts - cpu->fine_ts) <= 0)
      last_events(cpu);
}

static NO_INLINE uint8_t last_read(HuC6280_t *cpu, uint32_t address)
{
   note_irqs(cpu);
   return read_slow(cpu, address);
}

static NO_INLINE void last_write(HuC6280_t *cpu, uint32_t address, uint8_t V)
{
   note_irqs(cpu);
   write_slow(cpu, address, V);
}

/* The bank is always that of the I/O page. Bit 31 tells these from a write by
 * the program. */
static NO_INLINE void write_vdc(HuC6280_t *cpu, uint32_t port, uint8_t V)
{
   note_irqs(cpu);
   time_from_cpu(cpu);
   cpu->WriteMap[0xFF](0x80000000U | (0xFF << 13) | port, V);
   time_to_cpu(cpu);
}

/* These give the carry in bit 8. */
static NO_INLINE uint32_t adc_decimal(uint32_t a, uint32_t x, uint32_t carry)
{
   uint32_t t = (a & 0x0F) + (x & 0x0F) + carry;

   if (t >= 0x0A)
      t += 0x06;
   t += (a & 0xF0) + (x & 0xF0);
   if (t >= 0xA0)
      t += 0x60;

   return (t & 0xFF) | ((t & 0xFF00) ? 0x100 : 0);
}

static NO_INLINE uint32_t sbc_decimal(uint32_t a, uint32_t x, uint32_t carry)
{
   const uint8_t m = (a & 0xF) - (x & 0xF) - (carry ^ 1);
   const uint8_t n = (a >> 4) - (x >> 4) - ((m >> 4) & 1);
   uint8_t ret     = (n << 4) | (m & 0xF);

   if (m & 0x10)
      ret -= 0x06;
   if (n & 0x10)
      ret -= 0x60;

   return ret | ((n & 0x10) ? 0 : 0x100);
}

/* The N and Z flags as below, for when N is not that of what Z is about */
#define ZN_BIT(z, n) zn = (z) | (((n) & 0x80) << 8)

/* Bytes of the longest loop that skip_rounds() is asked about */
#define SHORT_LOOP 12

/* Games wait for an interrupt in a loop that looks at a byte of memory and goes
 * back, thousands of times in a frame. Until the next event, there is nothing
 * that could change this byte. If another round ends with everything as it is
 * right now, so do all of them until then.
 *
 * This is for when the CPU has just gone back to PC. regs has A, X, Y and P. It
 * returns the time after as many rounds as end before the event, and what is
 * left goes as always. */
static NO_INLINE uint32_t skip_rounds(HuC6280_t *cpu, uint32_t PC,
      uint32_t regs, uint32_t old_zn, uint32_t ts)
{
   enum { IMMEDIATE, ZERO_PAGE, ABSOLUTE };
   enum { LOAD, COMPARE, AND_A, BIT_A };

   uint8_t reg[3];
   uint32_t rounds;
   uint32_t zn          = old_zn;
   uint32_t cycles      = 0;
   uint8_t P            = (uint8_t)(regs >> 24);
   uint8_t *counter     = NULL; /* Goes up by one in each round */
   int seen             = 0;    /* If the flags are those of a test */
   const int32_t left   = (int32_t)(cpu->fine_event_ts - ts);
   const uintptr_t page = cpu->FastPageR[PC >> 13];
   const uint8_t *from  = (const uint8_t*)(page + PC);
   const uint8_t *op    = from;

   /* Not if an interrupt comes first, nor for programs that are not in one
    * piece of memory */
   if (     left <= 0 || (cpu->IRQlow & cpu->IRQLook) || !page
         || (PC ^ (PC + SHORT_LOOP + 2)) >> 13)
      return ts;

   reg[0] = (uint8_t)regs;
   reg[1] = (uint8_t)(regs >> 8);
   reg[2] = (uint8_t)(regs >> 16);

   for (;;)
   {
      unsigned kind, which, mode;
      uint32_t EA;
      uint8_t x;
      const uint8_t code = op[0];

      switch (code)
      {
#define OP(k, w, m) kind = k; which = w; mode = m; break
         case 0xA9: OP(LOAD, 0, IMMEDIATE);
         case 0xA5: OP(LOAD, 0, ZERO_PAGE);
         case 0xAD: OP(LOAD, 0, ABSOLUTE);
         case 0xA2: OP(LOAD, 1, IMMEDIATE);
         case 0xA6: OP(LOAD, 1, ZERO_PAGE);
         case 0xAE: OP(LOAD, 1, ABSOLUTE);
         case 0xA0: OP(LOAD, 2, IMMEDIATE);
         case 0xA4: OP(LOAD, 2, ZERO_PAGE);
         case 0xAC: OP(LOAD, 2, ABSOLUTE);
         case 0xC9: OP(COMPARE, 0, IMMEDIATE);
         case 0xC5: OP(COMPARE, 0, ZERO_PAGE);
         case 0xCD: OP(COMPARE, 0, ABSOLUTE);
         case 0xE0: OP(COMPARE, 1, IMMEDIATE);
         case 0xE4: OP(COMPARE, 1, ZERO_PAGE);
         case 0xEC: OP(COMPARE, 1, ABSOLUTE);
         case 0xC0: OP(COMPARE, 2, IMMEDIATE);
         case 0xC4: OP(COMPARE, 2, ZERO_PAGE);
         case 0xCC: OP(COMPARE, 2, ABSOLUTE);
         case 0x29: OP(AND_A, 0, IMMEDIATE);
         case 0x25: OP(AND_A, 0, ZERO_PAGE);
         case 0x2D: OP(AND_A, 0, ABSOLUTE);
         case 0x89: OP(BIT_A, 0, IMMEDIATE);
         case 0x24: OP(BIT_A, 0, ZERO_PAGE);
         case 0x2C: OP(BIT_A, 0, ABSOLUTE);
#undef OP

         case 0xEE: /* INC abs */
            EA      = op[1] | (op[2] << 8);
            if (     counter || !cpu->FastPageW[EA >> 13]
                  || cpu->FastPageW[EA >> 13] != cpu->FastPageR[EA >> 13])
               return ts;
            counter = (uint8_t*)(cpu->FastPageW[EA >> 13] + EA);
            if ((size_t)(counter - from) < SHORT_LOOP + 2)
               return ts;
            seen    = 0;
            cycles += 7;
            op     += 3;
            continue;

         case 0x4C: /* JMP */
            if ((uint32_t)(op[1] | (op[2] << 8)) != PC)
               return ts;
            cycles += 4;
            goto back;

         default:
            if ((code & 0x0F) == 0x0F) /* BBR, BBS */
            {
               const uint8_t *data;

               if (!cpu->FastPageR[1])
                  return ts;
               data    = (const uint8_t*)(cpu->FastPageR[1]
                     + (0x2000 | op[1]));
               if (     data == counter
                     || ((*data >> ((code >> 4) & 7)) & 1) != code >> 7)
                  return ts;
               cycles += 4;
               op     += 1;
            }
            else if ((code & 0x1F) == 0x10)
            {
               /* By the N, V, C or Z flag; bit 5 is what it has to be */
               const unsigned flag = code >> 6;
               const int set       = (flag == 0) ? (zn & 0x8080) != 0
                  : (flag == 1) ? (P & V_FLAG) != 0
                  : (flag == 2) ? (P & C_FLAG) != 0 : !(zn & 0xFF);

               if (set != ((code >> 5) & 1))
                  return ts;
            }
            else if (code != 0x80) /* BRA */
               return ts;

            if (op + 2 + (int8_t)op[1] != from)
               return ts;
            cycles += 4;
            goto back;
      }

      if (mode == IMMEDIATE)
      {
         x       = op[1];
         op     += 2;
         cycles += 2;
      }
      else
      {
         const uint8_t *data;

         if (mode == ZERO_PAGE)
         {
            EA      = 0x2000 | op[1];
            op     += 2;
            cycles += 4;
         }
         else
         {
            EA      = op[1] | (op[2] << 8);
            op     += 3;
            cycles += 5;
         }

         if (!cpu->FastPageR[EA >> 13])
            return ts;
         data = (const uint8_t*)(cpu->FastPageR[EA >> 13] + EA);
         if (data == counter)
            return ts;
         x    = *data;
      }

      seen = 1;

      switch (kind)
      {
         case LOAD:
            zn         = reg[which] = x;
            break;
         case COMPARE:
            zn         = (uint8_t)(reg[which] - x);
            P          = (P & ~C_FLAG) | (reg[which] >= x);
            break;
         case AND_A:
            zn         = reg[0] &= x;
            break;
         case BIT_A:
            P          = (P & ~V_FLAG) | (x & V_FLAG);
            ZN_BIT(x & reg[0], x);
            break;
      }
   }

back:
   if (     (counter && !seen) || zn != old_zn
         || (reg[0] | (reg[1] << 8) | (reg[2] << 16) | ((uint32_t)P << 24))
            != regs)
      return ts;

   cycles         *= cpu->cycle_cost;
   rounds          = (uint32_t)(left - 1) / cycles;
   if (counter)
      *counter    += (uint8_t)rounds;
   return ts + rounds * cycles;
}

/* From here on, everything works on the locals of HuC6280_Run().
 *
 * The time is one of them, and has to be handed over around whatever may look
 * at it or pass it.
 *
 * zn has the N and Z flags: Z is set if the lower 8 bits are 0, and N if bit 7
 * or 15 is set. Those of P mean nothing while it runs.
 *
 * Before each instruction, IRQlow and IRQLook tell if there is anything to do.
 * What counts then is as it was before the last cycle of the one that went
 * before. If that is not how it is now, it was noted. */

#define HAND_OVER(call) do { \
   cpu->fine_ts = ts; \
   call; \
   ts = cpu->fine_ts; \
} while (0)

#define ADDCYC(n) do { \
   ts += (n) * cpu->cycle_cost; \
   if (MDFN_UNLIKELY((int32_t)(cpu->fine_event_ts - ts) <= 0)) \
      HAND_OVER(events_slow(cpu)); \
} while (0)

/* RD_LAST(), WR_LAST() and NOTE_P() are for what comes after these two. */
#define LASTCYC() do { \
   ts += cpu->cycle_cost; \
   if (MDFN_UNLIKELY((int32_t)(cpu->fine_event_ts - ts) <= 0)) \
      HAND_OVER(last_events(cpu)); \
} while (0)

/* ADDCYC(n) and LASTCYC() */
#define ENDCYC(n) do { \
   const uint32_t end_ = ts + ((n) + 1) * cpu->cycle_cost; \
   if (MDFN_LIKELY((int32_t)(cpu->fine_event_ts - end_) > 0)) \
      ts = end_; \
   else \
      HAND_OVER(last_cycles(cpu, n)); \
} while (0)

/* Goes before another last cycle */
#define NOT_LAST() cpu->IRQlow &= ~NOTED_IRQS

/* Before a change of the I flag */
#define NOTE_P() do { \
   cpu->IFlagSample = P; \
   cpu->IRQlow     |= NOTED_FLAG; \
} while (0)

#define RD_BY(target, address, slow) do { \
   const uint32_t ra_    = (address); \
   const uintptr_t page_ = cpu->FastPageR[ra_ >> 13]; \
   if (MDFN_LIKELY(page_)) \
      target = *(const uint8_t*)(page_ + ra_); \
   else \
      HAND_OVER(target = slow(cpu, ra_)); \
} while (0)
#define RD(target, address)      RD_BY(target, address, read_slow)
#define RD_LAST(target, address) RD_BY(target, address, last_read)

#define WR_BY(address, value, slow) do { \
   const uint32_t wa_    = (address); \
   const uintptr_t page_ = cpu->FastPageW[wa_ >> 13]; \
   if (MDFN_LIKELY(page_)) \
      *(uint8_t*)(page_ + wa_) = (uint8_t)(value); \
   else \
      HAND_OVER(slow(cpu, wa_, (uint8_t)(value))); \
} while (0)
#define WR(address, value)       WR_BY(address, value, write_slow)
#define WR_LAST(address, value)  WR_BY(address, value, last_write)

/* The address takes 16 bits, but may go over them by an index */
#define RD16(target, first, second) do { \
   uint8_t lo_, hi_; \
   RD(lo_, first); \
   RD(hi_, second); \
   target = lo_ | (hi_ << 8); \
} while (0)

#define PUSH(value) do { WR(0x2100 | S, value); S--; } while (0)
#define POP(target) do { S++; RD(target, 0x2100 | S); } while (0)
#define PUSH_LAST(value) do { WR_LAST(0x2100 | S, value); S--; } while (0)
#define POP_LAST(target) do { S++; RD_LAST(target, 0x2100 | S); } while (0)
#define FETCH(target) do { RD(target, PC); PC++; } while (0)

#define ZN(value) zn = (uint8_t)(value)
#define GET_N() (zn & 0x8080)
#define GET_Z() (!(zn & 0xFF))


#define PACK_P() ((P & ~(N_FLAG | Z_FLAG)) \
   | (GET_N() ? N_FLAG : 0) | (GET_Z() ? Z_FLAG : 0))
#define UNPACK_P() zn = ((P & N_FLAG) << 8) | ((P & Z_FLAG) ? 0 : 1)

#define JR(cond) { \
   if (cond) \
   { \
      int8_t disp; \
      FETCH(disp); \
      ENDCYC(3); \
      PC += disp; \
      if ((uint8_t)disp >= 0x100 - SHORT_LOOP) \
         goto went_back; \
   } \
   else \
   { \
      ENDCYC(1); \
      PC++; \
   } \
}

#define IMP(cycles, op) { ENDCYC(cycles); op; break; }
#define SWAP(a, b) { const uint8_t tmp = a; a = b; b = tmp; }

/* After SET, these are on the byte at $2000 + X instead of A. That is rare, so
 * all addressing modes go to the same place for it. */
#define T_CHECK(name) \
   if (MDFN_UNLIKELY(P & T_FLAG)) \
   { \
      operand = x; \
      goto set_##name; \
   }

#define T_MODE(name, op) \
set_##name: \
   { \
      const uint8_t x       = operand; \
      const uint8_t saved_A = A; \
      ADDCYC(1); \
      RD(A, 0x2000 + X); \
      op; \
      ADDCYC(1); \
      WR(0x2000 + X, A); \
      NOT_LAST(); \
      LASTCYC(); \
      A  = saved_A; \
      P &= ~T_FLAG; \
      continue; \
   }

#define AND_A A &= x; ZN(A)
#define EOR_A A ^= x; ZN(A)
#define ORA_A A |= x; ZN(A)

/* Decimal mode takes a cycle more. */
#define ADC_A { \
   uint32_t t; \
   if (MDFN_UNLIKELY(P & D_FLAG)) \
   { \
      t = adc_decimal(A, x, P & C_FLAG); \
      P = (P & ~C_FLAG) | (t >> 8); \
      NOT_LAST(); \
      LASTCYC(); \
   } \
   else \
   { \
      t = A + x + (P & C_FLAG); \
      P = (P & ~(C_FLAG | V_FLAG)) | (t >> 8) \
         | ((~(A ^ x) & (A ^ t) & 0x80) >> 1); \
   } \
   A = (uint8_t)t; \
   ZN(A); \
}

#define AND T_CHECK(and) AND_A
#define EOR T_CHECK(eor) EOR_A
#define ORA T_CHECK(ora) ORA_A
#define ADC T_CHECK(adc) ADC_A

#define SBC { \
   uint32_t t; \
   if (MDFN_UNLIKELY(P & D_FLAG)) \
   { \
      t = sbc_decimal(A, x, P & C_FLAG); \
      P = (P & ~C_FLAG) | (t >> 8); \
      NOT_LAST(); \
      LASTCYC(); \
   } \
   else \
   { \
      t = A - x - ((P & C_FLAG) ^ 1); \
      P = (P & ~(C_FLAG | V_FLAG)) | ((~t >> 8) & C_FLAG) \
         | (((A ^ t) & (A ^ x) & 0x80) >> 1); \
   } \
   A = (uint8_t)t; \
   ZN(A); \
}

#define COMPARE(reg) { \
   const uint32_t t = reg - x; \
   ZN(t); \
   P = (P & ~C_FLAG) | ((~t >> 8) & C_FLAG); \
}

#define CMP COMPARE(A)
#define CPX COMPARE(X)
#define CPY COMPARE(Y)

#define LDA A = x; ZN(x)
#define LDX X = x; ZN(x)
#define LDY Y = x; ZN(x)

#define TEST_BITS(mask) \
   P = (P & ~V_FLAG) | (x & V_FLAG); \
   ZN_BIT(x & (mask), x)
#define BIT TEST_BITS(A)

#define DEC x--; ZN(x)
#define INC x++; ZN(x)
#define ASL P = (P & ~C_FLAG) | (x >> 7); x <<= 1; ZN(x)
#define LSR P = (P & ~C_FLAG) | (x & 1);  x >>= 1; ZN(x)
#define ROL { \
   const uint8_t c = x >> 7; \
   x = (x << 1) | (P & C_FLAG); \
   P = (P & ~C_FLAG) | c; \
   ZN(x); \
}
#define ROR { \
   const uint8_t c = x & 1; \
   x = (x >> 1) | ((P & C_FLAG) << 7); \
   P = (P & ~C_FLAG) | c; \
   ZN(x); \
}
#define TRB TEST_BITS(~A); x &= ~A
#define TSB P = (P & ~V_FLAG) | (x & V_FLAG); ZN_BIT((x | A) ? 1 : 0, x); x |= A

/* Addressing modes. None of these have the lower half of EA wrap around but
 * those for the zero page. */
#define EA_AB(reg) { RD16(EA, PC, PC + 1); PC += 2; EA += reg; }
#define EA_ZP(reg) { uint8_t zp; FETCH(zp); zp += reg; EA = 0x2000 | zp; }
#define EA_IX(before, after) { \
   uint8_t zp, zp2; \
   FETCH(zp); \
   zp += before; \
   zp2 = zp + 1; \
   RD16(EA, 0x2000 | zp, 0x2000 | zp2); \
   EA += after; \
}

#define RMW_A(op) { uint8_t x = A; op; A = x; ENDCYC(1); break; }
#define RMW(mode, cycles, op) { \
   uint32_t EA; \
   uint8_t x; \
   mode; \
   ADDCYC(cycles); \
   RD(x, EA); \
   op; \
   LASTCYC(); \
   WR_LAST(EA, x); \
   break; \
}
#define RMW_AB(op)  RMW(EA_AB(0), 6, op)
#define RMW_ABX(op) RMW(EA_AB(X), 6, op)
#define RMW_ZP(op)  RMW(EA_ZP(0), 5, op)
#define RMW_ZPX(op) RMW(EA_ZP(X), 5, op)
#define RMW_ZP_B(op) RMW(EA_ZP(0), 5, ADDCYC(1); op)

#define LD_IM(op) { uint8_t x; FETCH(x); ENDCYC(1); op; break; }
#define LD(mode, cycles, op) { \
   uint32_t EA; \
   uint8_t x; \
   mode; \
   ENDCYC(cycles); \
   RD_LAST(x, EA); \
   op; \
   break; \
}
#define LD_ZP(op)  LD(EA_ZP(0), 3, op)
#define LD_ZPX(op) LD(EA_ZP(X), 3, op)
#define LD_ZPY(op) LD(EA_ZP(Y), 3, op)
#define LD_AB(op)  LD(EA_AB(0), 4, op)
#define LD_ABX(op) LD(EA_AB(X), 4, op)
#define LD_ABY(op) LD(EA_AB(Y), 4, op)
#define LD_IND(op) LD(EA_IX(0, 0), 6, op)
#define LD_IX(op)  LD(EA_IX(X, 0), 6, op)
#define LD_IY(op)  LD(EA_IX(0, Y), 6, op)

#define ST(mode, cycles, reg) { \
   uint32_t EA; \
   mode; \
   ENDCYC(cycles); \
   WR_LAST(EA, reg); \
   break; \
}
#define ST_ZP(reg)  ST(EA_ZP(0), 3, reg)
#define ST_ZPX(reg) ST(EA_ZP(X), 3, reg)
#define ST_ZPY(reg) ST(EA_ZP(Y), 3, reg)
#define ST_AB(reg)  ST(EA_AB(0), 4, reg)
#define ST_ABX(reg) ST(EA_AB(X), 4, reg)
#define ST_ABY(reg) ST(EA_AB(Y), 4, reg)
#define ST_IND(reg) ST(EA_IX(0, 0), 6, reg)
#define ST_IX(reg)  ST(EA_IX(X, 0), 6, reg)
#define ST_IY(reg)  ST(EA_IX(0, Y), 6, reg)

#define TST(load) { uint8_t mask; FETCH(mask); ADDCYC(3); load(TEST_BITS(mask)); }

/* 5 cycles, with the one that the handler takes */
#define ST_VDC(port) { \
   uint8_t x; \
   FETCH(x); \
   ENDCYC(3); \
   HAND_OVER(write_vdc(cpu, port, x)); \
   break; \
}

/* Block transfers go on where they were if one ends in between. */
#define BLOCK(kind, from, to, advance) { \
   PUSH(Y); \
   PUSH(A); \
   PUSH(X); \
   RD16(bmt_src, PC, PC + 1); \
   RD16(bmt_dest, PC + 2, PC + 3); \
   RD16(bmt_length, PC + 4, PC + 5); \
   PC += 6; \
   ADDCYC(14); \
   cpu->in_block_move = IBM_##kind; \
   bmt_alternate      = 0; \
   do \
   { \
      uint8_t x; \
      ADDCYC(6); \
      RD(x, from); \
      WR(to, x); \
      advance; \
      if (cpu->IRQlow & HUC6280_EXIT) \
      { \
         /* It samples them when it is done. */ \
         cpu->IRQSample   = 0; \
         cpu->IFlagSample = P & I_FLAG; \
         goto leave; \
      } \
      continue_the_##kind: \
      bmt_length--; \
   } while (bmt_length); \
   cpu->in_block_move = 0; \
   POP(X); \
   POP(A); \
   POP(Y); \
   ENDCYC(2); \
   break; \
}

void HuC6280_Run(void)
{
   HuC6280_t *const cpu   = &HuCPU;
   uint32_t ts;
   uint32_t PC            = cpu->PC;
   uint32_t zn;
   uint32_t bmt_alternate = cpu->bmt_alternate;
   uint16_t bmt_src       = cpu->bmt_src;
   uint16_t bmt_dest      = cpu->bmt_dest;
   uint16_t bmt_length    = cpu->bmt_length;
   uint8_t A              = cpu->A;
   uint8_t X              = cpu->X;
   uint8_t Y              = cpu->Y;
   uint8_t S              = cpu->S;
   uint8_t P              = cpu->P;

   time_to_cpu(cpu);
   ts                     = cpu->fine_ts;
   UNPACK_P();
   cpu->IRQlow            = (cpu->IRQlow & ~HUC6280_EXIT) | LOOK_AGAIN;
   cpu->IRQLook           = LOOK_AGAIN;

   switch (cpu->in_block_move)
   {
      case 0:
         cpu->IRQlow     |= NOTED_IRQS | NOTED_FLAG;
         break;
      case IBM_TAI: goto continue_the_TAI;
      case IBM_TDD: goto continue_the_TDD;
      case IBM_TII: goto continue_the_TII;
      case IBM_TIN: goto continue_the_TIN;
      default:      goto continue_the_TIA;
   }

   for (;;)
   {
      uint8_t opcode, operand;

      if (MDFN_UNLIKELY(cpu->IRQlow & cpu->IRQLook))
      {
         uint32_t vector         = 0;
         const uint32_t irqs     = (cpu->IRQlow & NOTED_IRQS)
            ? cpu->IRQSample : (cpu->IRQlow & cpu->IRQMask);
         const uint32_t p_sample = (cpu->IRQlow & NOTED_FLAG)
            ? cpu->IFlagSample : P;

         cpu->IRQlow &= ~IRQ_NOTES;

         /* One that is held back can be there for long. */
         cpu->IRQLook = HUC6280_EXIT | IRQ_NOTES
            | ((P & I_FLAG) ? 0 : cpu->IRQMask);

         if (cpu->IRQlow & HUC6280_EXIT)
         {
            cpu->IRQSample   = (p_sample & I_FLAG)
               ? (irqs & HUC6280_RESET) : irqs;
            cpu->IFlagSample = p_sample & I_FLAG;
            goto leave;
         }

         if (irqs & HUC6280_RESET)
         {
            cpu->speed       = 0;
            cpu->cycle_cost  = 12;
            cpu->IRQMask     = 7;
            cpu->IRQSample   = irqs & ~HUC6280_RESET;
            cpu->IFlagSample = p_sample;
            cpu->IRQlow      = (cpu->IRQlow & ~HUC6280_RESET)
               | IRQ_NOTES;
            set_mpr(cpu, 7, 0);
            RD16(PC, 0xFFFE, 0xFFFF);
            P                = I_FLAG;
            UNPACK_P();
            continue;
         }

         if (!(p_sample & I_FLAG))
         {
            /* The timer's is the one that counts as it is now. */
            if (cpu->IRQlow & cpu->IRQMask & HUC6280_TIMER)
               vector = 0xFFFA;
            else if (irqs & HUC6280_IRQ1)
               vector = 0xFFF8;
            else if (irqs & HUC6280_IRQ2)
               vector = 0xFFF6;
         }

         if (vector)
         {
            uint8_t lo, hi;

            /* It is behind 0 after some branches. */
            PC &= 0xFFFF;

            ADDCYC(1);
            RD(lo, PC);
            ADDCYC(1);
            RD(lo, PC + 1);
            ADDCYC(1);
            PUSH(PC >> 8);
            ADDCYC(1);
            PUSH(PC);
            ADDCYC(1);
            PUSH(PACK_P() & ~B_FLAG);
            P = (P | I_FLAG) & ~(T_FLAG | D_FLAG);
            cpu->IRQLook = HUC6280_EXIT | IRQ_NOTES;
            ADDCYC(1);
            RD(lo, vector);
            ADDCYC(1);
            RD(hi, vector + 1);
            PC = lo | (hi << 8);
            LASTCYC();
            continue;
         }
      }

      PC &= 0xFFFF;
      FETCH(opcode);

      switch (opcode)
      {
         case 0x00: /* BRK */
            PC++;
            P &= ~T_FLAG;
            PUSH(PC >> 8);
            PUSH(PC);
            PUSH(PACK_P() | B_FLAG);
            P  = (P | I_FLAG) & ~D_FLAG;
            cpu->IRQlow |= LOOK_AGAIN;
            RD16(PC, 0xFFF6, 0xFFF7);
            ENDCYC(7);
            break;

         case 0x40: /* RTI */
            {
               uint8_t lo, hi;
               POP(P);
               UNPACK_P();
               cpu->IRQlow |= LOOK_AGAIN;
               POP(lo);
               POP(hi);
               PC = lo | (hi << 8);
               ENDCYC(6);
            }
            continue; /* Keeps the T flag */

         case 0x60: /* RTS */
            {
               uint8_t lo, hi;
               POP(lo);
               POP(hi);
               PC = (lo | (hi << 8)) + 1;
               ENDCYC(6);
            }
            break;

         case 0x48: IMP(2, PUSH_LAST(A));
         case 0xDA: IMP(2, PUSH_LAST(X));
         case 0x5A: IMP(2, PUSH_LAST(Y));
         case 0x08: IMP(2, P &= ~T_FLAG; PUSH_LAST(PACK_P() | B_FLAG));
         case 0x68: IMP(3, POP_LAST(A); ZN(A));
         case 0xFA: IMP(3, POP_LAST(X); ZN(X));
         case 0x7A: IMP(3, POP_LAST(Y); ZN(Y));

         case 0x28: /* PLP */
            ENDCYC(3);
            NOTE_P();
            POP_LAST(P);
            UNPACK_P();
            continue; /* Keeps the T flag */

         case 0x4C: /* JMP */
            {
               const uint32_t at = PC;
               RD16(PC, at, (at + 1) & 0xFFFF);
               ENDCYC(3);
               if (at - PC <= SHORT_LOOP)
                  goto went_back;
            }
            break;

         case 0x6C: /* JMP (abs) */
            {
               uint32_t EA;
               EA_AB(0);
               RD16(PC, EA, EA + 1);
               ENDCYC(6);
            }
            break;

         case 0x7C: /* JMP (abs,X) */
            {
               uint32_t EA;
               EA_AB(X);
               RD16(PC, EA, EA + 1);
               ENDCYC(6);
            }
            break;

         case 0x20: /* JSR */
            {
               uint8_t lo, hi;
               FETCH(lo);
               PUSH(PC >> 8);
               PUSH(PC);
               RD(hi, PC);
               PC = lo | (hi << 8);
               ENDCYC(6);
            }
            break;

         case 0xAA: IMP(1, X = A; ZN(A));
         case 0x8A: IMP(1, A = X; ZN(A));
         case 0xA8: IMP(1, Y = A; ZN(A));
         case 0x98: IMP(1, A = Y; ZN(A));
         case 0xBA: IMP(1, X = S; ZN(X));
         case 0x9A: IMP(1, S = X);
         case 0xCA: IMP(1, X--; ZN(X));
         case 0x88: IMP(1, Y--; ZN(Y));
         case 0xE8: IMP(1, X++; ZN(X));
         case 0xC8: IMP(1, Y++; ZN(Y));

         case 0x62: IMP(1, A = 0);
         case 0x82: IMP(1, X = 0);
         case 0xC2: IMP(1, Y = 0);

         case 0x02: IMP(2, SWAP(X, Y));
         case 0x22: IMP(2, SWAP(A, X));
         case 0x42: IMP(2, SWAP(A, Y));

         case 0x18: IMP(1, P &= ~C_FLAG);
         case 0xD8: IMP(1, P &= ~D_FLAG);
         case 0x58: IMP(1, NOTE_P(); P &= ~I_FLAG);
         case 0xB8: IMP(1, P &= ~V_FLAG);
         case 0x38: IMP(1, P |= C_FLAG);
         case 0xF8: IMP(1, P |= D_FLAG);
         case 0x78: IMP(1, NOTE_P(); P |= I_FLAG);

         case 0xF4: /* SET */
            ENDCYC(1);
            P |= T_FLAG;
            continue;

         /* The new speed already counts for the last cycle. */
         case 0x54: /* CSL */
            ADDCYC(2);
            cpu->speed      = 0;
            cpu->cycle_cost = 12;
            LASTCYC();
            break;

         case 0xD4: /* CSH */
            ADDCYC(2);
            cpu->speed      = 1;
            cpu->cycle_cost = 3;
            LASTCYC();
            break;

         case 0x0A: RMW_A(ASL);
         case 0x06: RMW_ZP(ASL);
         case 0x16: RMW_ZPX(ASL);
         case 0x0E: RMW_AB(ASL);
         case 0x1E: RMW_ABX(ASL);

         case 0x3A: RMW_A(DEC);
         case 0xC6: RMW_ZP(DEC);
         case 0xD6: RMW_ZPX(DEC);
         case 0xCE: RMW_AB(DEC);
         case 0xDE: RMW_ABX(DEC);

         case 0x1A: RMW_A(INC);   /* 65C02 */
         case 0xE6: RMW_ZP(INC);
         case 0xF6: RMW_ZPX(INC);
         case 0xEE: RMW_AB(INC);
         case 0xFE: RMW_ABX(INC);

         case 0x4A: RMW_A(LSR);
         case 0x46: RMW_ZP(LSR);
         case 0x56: RMW_ZPX(LSR);
         case 0x4E: RMW_AB(LSR);
         case 0x5E: RMW_ABX(LSR);

         case 0x2A: RMW_A(ROL);
         case 0x26: RMW_ZP(ROL);
         case 0x36: RMW_ZPX(ROL);
         case 0x2E: RMW_AB(ROL);
         case 0x3E: RMW_ABX(ROL);

         case 0x6A: RMW_A(ROR);
         case 0x66: RMW_ZP(ROR);
         case 0x76: RMW_ZPX(ROR);
         case 0x6E: RMW_AB(ROR);
         case 0x7E: RMW_ABX(ROR);

         case 0x69: LD_IM(ADC);
         case 0x65: LD_ZP(ADC);
         case 0x75: LD_ZPX(ADC);
         case 0x6D: LD_AB(ADC);
         case 0x7D: LD_ABX(ADC);
         case 0x79: LD_ABY(ADC);
         case 0x72: LD_IND(ADC);
         case 0x61: LD_IX(ADC);
         case 0x71: LD_IY(ADC);

         case 0x29: LD_IM(AND);
         case 0x25: LD_ZP(AND);
         case 0x35: LD_ZPX(AND);
         case 0x2D: LD_AB(AND);
         case 0x3D: LD_ABX(AND);
         case 0x39: LD_ABY(AND);
         case 0x32: LD_IND(AND);
         case 0x21: LD_IX(AND);
         case 0x31: LD_IY(AND);

         case 0x89: LD_IM(BIT);
         case 0x24: LD_ZP(BIT);
         case 0x34: LD_ZPX(BIT);
         case 0x2C: LD_AB(BIT);
         case 0x3C: LD_ABX(BIT);

         case 0xC9: LD_IM(CMP);
         case 0xC5: LD_ZP(CMP);
         case 0xD5: LD_ZPX(CMP);
         case 0xCD: LD_AB(CMP);
         case 0xDD: LD_ABX(CMP);
         case 0xD9: LD_ABY(CMP);
         case 0xD2: LD_IND(CMP);
         case 0xC1: LD_IX(CMP);
         case 0xD1: LD_IY(CMP);

         case 0xE0: LD_IM(CPX);
         case 0xE4: LD_ZP(CPX);
         case 0xEC: LD_AB(CPX);

         case 0xC0: LD_IM(CPY);
         case 0xC4: LD_ZP(CPY);
         case 0xCC: LD_AB(CPY);

         case 0x49: LD_IM(EOR);
         case 0x45: LD_ZP(EOR);
         case 0x55: LD_ZPX(EOR);
         case 0x4D: LD_AB(EOR);
         case 0x5D: LD_ABX(EOR);
         case 0x59: LD_ABY(EOR);
         case 0x52: LD_IND(EOR);
         case 0x41: LD_IX(EOR);
         case 0x51: LD_IY(EOR);

         case 0xA9: LD_IM(LDA);
         case 0xA5: LD_ZP(LDA);
         case 0xB5: LD_ZPX(LDA);
         case 0xAD: LD_AB(LDA);
         case 0xBD: LD_ABX(LDA);
         case 0xB9: LD_ABY(LDA);
         case 0xB2: LD_IND(LDA);
         case 0xA1: LD_IX(LDA);
         case 0xB1: LD_IY(LDA);

         case 0xA2: LD_IM(LDX);
         case 0xA6: LD_ZP(LDX);
         case 0xB6: LD_ZPY(LDX);
         case 0xAE: LD_AB(LDX);
         case 0xBE: LD_ABY(LDX);

         case 0xA0: LD_IM(LDY);
         case 0xA4: LD_ZP(LDY);
         case 0xB4: LD_ZPX(LDY);
         case 0xAC: LD_AB(LDY);
         case 0xBC: LD_ABX(LDY);

         case 0x09: LD_IM(ORA);
         case 0x05: LD_ZP(ORA);
         case 0x15: LD_ZPX(ORA);
         case 0x0D: LD_AB(ORA);
         case 0x1D: LD_ABX(ORA);
         case 0x19: LD_ABY(ORA);
         case 0x12: LD_IND(ORA);
         case 0x01: LD_IX(ORA);
         case 0x11: LD_IY(ORA);

         case 0xE9: LD_IM(SBC);
         case 0xE5: LD_ZP(SBC);
         case 0xF5: LD_ZPX(SBC);
         case 0xED: LD_AB(SBC);
         case 0xFD: LD_ABX(SBC);
         case 0xF9: LD_ABY(SBC);
         case 0xF2: LD_IND(SBC);
         case 0xE1: LD_IX(SBC);
         case 0xF1: LD_IY(SBC);

         case 0x85: ST_ZP(A);
         case 0x95: ST_ZPX(A);
         case 0x8D: ST_AB(A);
         case 0x9D: ST_ABX(A);
         case 0x99: ST_ABY(A);
         case 0x92: ST_IND(A);
         case 0x81: ST_IX(A);
         case 0x91: ST_IY(A);

         case 0x86: ST_ZP(X);
         case 0x96: ST_ZPY(X);
         case 0x8E: ST_AB(X);

         case 0x84: ST_ZP(Y);
         case 0x94: ST_ZPX(Y);
         case 0x8C: ST_AB(Y);

         /* BBRi */
         case 0x0F: LD_ZP(NOT_LAST(); JR(!(x & 0x01)));
         case 0x1F: LD_ZP(NOT_LAST(); JR(!(x & 0x02)));
         case 0x2F: LD_ZP(NOT_LAST(); JR(!(x & 0x04)));
         case 0x3F: LD_ZP(NOT_LAST(); JR(!(x & 0x08)));
         case 0x4F: LD_ZP(NOT_LAST(); JR(!(x & 0x10)));
         case 0x5F: LD_ZP(NOT_LAST(); JR(!(x & 0x20)));
         case 0x6F: LD_ZP(NOT_LAST(); JR(!(x & 0x40)));
         case 0x7F: LD_ZP(NOT_LAST(); JR(!(x & 0x80)));

         /* BBSi */
         case 0x8F: LD_ZP(NOT_LAST(); JR((x & 0x01)));
         case 0x9F: LD_ZP(NOT_LAST(); JR((x & 0x02)));
         case 0xAF: LD_ZP(NOT_LAST(); JR((x & 0x04)));
         case 0xBF: LD_ZP(NOT_LAST(); JR((x & 0x08)));
         case 0xCF: LD_ZP(NOT_LAST(); JR((x & 0x10)));
         case 0xDF: LD_ZP(NOT_LAST(); JR((x & 0x20)));
         case 0xEF: LD_ZP(NOT_LAST(); JR((x & 0x40)));
         case 0xFF: LD_ZP(NOT_LAST(); JR((x & 0x80)));

         case 0x80: JR(1);              break; /* BRA */
         case 0x90: JR(!(P & C_FLAG));  break; /* BCC */
         case 0xB0: JR(P & C_FLAG);     break; /* BCS */
         case 0x50: JR(!(P & V_FLAG));  break; /* BVC */
         case 0x70: JR(P & V_FLAG);     break; /* BVS */
         case 0xD0: JR(!GET_Z());       break; /* BNE */
         case 0xF0: JR(GET_Z());        break; /* BEQ */
         case 0x10: JR(!GET_N());       break; /* BPL */
         case 0x30: JR(GET_N());        break; /* BMI */

         case 0x44: /* BSR */
            PUSH(PC >> 8);
            PUSH(PC);
            ADDCYC(4);
            JR(1);
            break;

         /* RMB, SMB */
         case 0x07: RMW_ZP_B(x &= ~0x01);
         case 0x17: RMW_ZP_B(x &= ~0x02);
         case 0x27: RMW_ZP_B(x &= ~0x04);
         case 0x37: RMW_ZP_B(x &= ~0x08);
         case 0x47: RMW_ZP_B(x &= ~0x10);
         case 0x57: RMW_ZP_B(x &= ~0x20);
         case 0x67: RMW_ZP_B(x &= ~0x40);
         case 0x77: RMW_ZP_B(x &= ~0x80);

         case 0x87: RMW_ZP_B(x |= 0x01);
         case 0x97: RMW_ZP_B(x |= 0x02);
         case 0xA7: RMW_ZP_B(x |= 0x04);
         case 0xB7: RMW_ZP_B(x |= 0x08);
         case 0xC7: RMW_ZP_B(x |= 0x10);
         case 0xD7: RMW_ZP_B(x |= 0x20);
         case 0xE7: RMW_ZP_B(x |= 0x40);
         case 0xF7: RMW_ZP_B(x |= 0x80);

         /* STZ */
         case 0x64: ST_ZP(0);
         case 0x74: ST_ZPX(0);
         case 0x9C: ST_AB(0);
         case 0x9E: ST_ABX(0);

         case 0x14: RMW_ZP(TRB);
         case 0x1C: RMW_AB(TRB);
         case 0x04: RMW_ZP(TSB);
         case 0x0C: RMW_AB(TSB);

         case 0x83: TST(LD_ZP);
         case 0xA3: TST(LD_ZPX);
         case 0x93: TST(LD_AB);
         case 0xB3: TST(LD_ABX);

         case 0x03: ST_VDC(0);
         case 0x13: ST_VDC(2);
         case 0x23: ST_VDC(3);

         case 0x73: BLOCK(TII, bmt_src, bmt_dest, bmt_src++; bmt_dest++);
         case 0xC3: BLOCK(TDD, bmt_src, bmt_dest, bmt_src--; bmt_dest--);
         case 0xD3: BLOCK(TIN, bmt_src, bmt_dest, bmt_src++);
         case 0xE3: BLOCK(TIA, bmt_src, bmt_dest + bmt_alternate,
                          bmt_src++; bmt_alternate ^= 1);
         case 0xF3: BLOCK(TAI, bmt_src + bmt_alternate, bmt_dest,
                          bmt_dest++; bmt_alternate ^= 1);

         case 0x43: /* TMA */
            {
               unsigned i;
               uint8_t x;
               FETCH(x);
               for (i = 0; i < 8; i++)
                  if (x & (1 << i))
                     A = cpu->MPR[i];
               ENDCYC(3);
            }
            break;

         case 0x53: /* TAM */
            {
               unsigned i;
               uint8_t x;
               FETCH(x);
               for (i = 0; i < 8; i++)
                  if (x & (1 << i))
                     set_mpr(cpu, i, A);
               set_mpr(cpu, 8, cpu->MPR[0]);
               ENDCYC(4);
            }
            break;

         case 0xEA:
         default:
            ENDCYC(1);
            break;
      }

      P &= ~T_FLAG;
      continue;

went_back:
      P  &= ~T_FLAG;
      PC &= 0xFFFF;
      ts  = skip_rounds(cpu, PC, A | (X << 8) | (Y << 16)
            | ((uint32_t)P << 24), zn, ts);
      continue;

      T_MODE(and, AND_A)
      T_MODE(eor, EOR_A)
      T_MODE(ora, ORA_A)
      T_MODE(adc, ADC_A)
   }

leave:
   cpu->fine_ts        = ts;
   time_from_cpu(cpu);
   if (cpu->in_block_move)
      timer_sync(cpu);

   cpu->PC             = PC;
   cpu->IRQlow        &= ~(HUC6280_EXIT | IRQ_NOTES);
   cpu->bmt_alternate  = bmt_alternate;
   cpu->bmt_src        = bmt_src;
   cpu->bmt_dest       = bmt_dest;
   cpu->bmt_length     = bmt_length;
   cpu->A              = A;
   cpu->X              = X;
   cpu->Y              = Y;
   cpu->S              = S;
   cpu->P              = PACK_P();
}

void HuC6280_StealCycles(int count)
{
   if (MDFN_LIKELY(HuCPU.overclock_rate == 1))
      HuCPU.timestamp      += count * HuCPU.cycle_cost;
   else
   {
      HuCPU.timestamp_frac += count * HuCPU.cycle_cost;
      HuCPU.timestamp      += HuCPU.timestamp_frac / HuCPU.overclock_rate;
      HuCPU.timestamp_frac %= HuCPU.overclock_rate;
   }

   if ((int32_t)(HuCPU.next_event_ts - HuCPU.timestamp) <= 0)
      run_events(&HuCPU);
}

void HuC6280_Init(void)
{
   memset(&HuCPU, 0, sizeof(HuCPU));
   HuCPU.overclock_rate = 1;
}

void HuC6280_Power(void)
{
   HuCPU.IODataBuffer   = 0xFF;

   HuCPU.speed          = 0;
   HuCPU.cycle_cost     = 12;

   HuCPU.bmt_src        = 0;
   HuCPU.bmt_dest       = 0;
   HuCPU.bmt_length     = 0;
   HuCPU.bmt_alternate  = 0;
   HuCPU.in_block_move  = 0;

   HuCPU.PC             = 0;
   HuCPU.A              = 0;
   HuCPU.X              = 0;
   HuCPU.Y              = 0;
   HuCPU.S              = 0;
   HuCPU.P              = 0;

   memset(HuCPU.MPR, 0, sizeof(HuCPU.MPR));
   memset(HuCPU.FastPageR, 0, sizeof(HuCPU.FastPageR));
   memset(HuCPU.FastPageW, 0, sizeof(HuCPU.FastPageW));

   HuCPU.timer_inreload = false;
   HuCPU.timer_div      = 1024;
   HuCPU.timer_load     = 0;
   HuCPU.timer_value    = 0;
   HuCPU.timer_status   = 0;

   HuCPU.IRQMask        = 0;
   HuCPU.IFlagSample    = 0;
   HuCPU.IRQSample      = HUC6280_RESET;
   HuCPU.IRQlow         = HUC6280_RESET;
}

uint8_t HuC6280_TimerRead(void)
{
   timer_sync(&HuCPU);
   calc_next_event(&HuCPU);

   return HuCPU.timer_value | (HuCPU.IODataBuffer & 0x80);
}

void HuC6280_TimerWrite(uint32_t A, uint8_t V)
{
   timer_sync(&HuCPU);

   if (!(A & 1))
      HuCPU.timer_load = V & 0x7F;
   else
   {
      if ((V & 1) && !HuCPU.timer_status)
      {
         HuCPU.timer_div   = TIMER_PERIOD;
         HuCPU.timer_value = HuCPU.timer_load;
      }
      HuCPU.timer_status   = V & 1;
   }

   calc_next_event(&HuCPU);
}

uint8_t HuC6280_IRQStatusRead(uint32_t A)
{
   switch (A & 3)
   {
      case 2:
         HuCPU.IRQlow &= ~HUC6280_TIMER;
         return HuCPU.IRQMask ^ 0x7;

      case 3:
         return (HuCPU.IRQlow & 0x7) | (HuCPU.IODataBuffer & ~0x7);
   }

   return HuCPU.IODataBuffer;
}

void HuC6280_IRQStatusWrite(uint32_t A, uint8_t V)
{
   switch (A & 3)
   {
      case 2:
         HuCPU.IRQMask = (V & 0x7) ^ 0x7;
         HuCPU.IRQlow |= LOOK_AGAIN;
         break;

      case 3:
         HuCPU.IRQlow &= ~HUC6280_TIMER;
         break;
   }
}

int HuC6280_StateAction(StateMem *sm, int load, int data_only)
{
   static uint16_t PC;
   static uint8_t mask;
   static int32_t next_event, next_user_event;

   static SFORMAT StateRegs[] =
   {
      SFVARN(PC, "PC"),
      SFVARN(HuCPU.A, "A"),
      SFVARN(HuCPU.P, "P"),
      SFVARN(HuCPU.IFlagSample, "IFlagSample"),
      SFVARN(HuCPU.X, "X"),
      SFVARN(HuCPU.Y, "Y"),
      SFVARN(HuCPU.S, "S"),

      SFVARN(HuCPU.IRQSample, "IRQSample"),
      SFVARN(HuCPU.IRQlow, "IRQlow"),
      SFVARN(mask, "IRQMask"),
      SFARRAYN(HuCPU.MPR, 8, "MPR"),
      SFVARN(HuCPU.speed, "speed"),

      SFVARBN(HuCPU.timer_inreload, "timer_inreload"),
      SFVARN(HuCPU.timer_status, "timer_status"),
      SFVARN(HuCPU.timer_value, "timer_value"),
      SFVARN(HuCPU.timer_load, "timer_load"),
      SFVARN(HuCPU.timer_div, "timer_div"),

      SFVARN(HuCPU.in_block_move, "IBM"),
      SFVARN(HuCPU.bmt_src, "IBM_SRC"),
      SFVARN(HuCPU.bmt_dest, "IBM_DEST"),
      SFVARN(HuCPU.bmt_length, "IBM_LENGTH"),
      SFVARN(HuCPU.bmt_alternate, "IBM_ALTERNATE"),

      SFVARN(next_event, "next_event"),
      SFVARN(next_user_event, "next_user_event"),

      SFVARN(HuCPU.IODataBuffer, "IODataBuffer"),
      SFVARN(HuCPU.timestamp_frac, "timestamp_frac"),
      SFEND
   };

   int ret;

   HuCPU.IRQlow   &= ~HUC6280_EXIT;
   PC              = (uint16_t)HuCPU.PC;
   mask            = (uint8_t)HuCPU.IRQMask;
   next_event      = HuCPU.next_event_ts - HuCPU.timestamp;
   next_user_event = HuCPU.next_user_event_ts - HuCPU.timestamp;

   ret             = MDFNSS_StateAction(sm, load, data_only, StateRegs, "CPU",
         false);

   if (load)
   {
      HuCPU.PC                 = PC;
      HuCPU.IRQMask            = mask & 0x7;
      HuCPU.IRQlow            &= HUC6280_IRQ1 | HUC6280_IRQ2 | HUC6280_TIMER
         | HUC6280_RESET;
      HuCPU.bmt_alternate     &= 1;
      HuCPU.speed             &= 0x01;
      HuCPU.cycle_cost         = HuCPU.speed ? 3 : 12;
      HuCPU.timestamp_frac    %= HuCPU.overclock_rate;
      if (HuCPU.timer_div < 1)
         HuCPU.timer_div       = 1;

      HuCPU.next_event_ts      = HuCPU.timestamp + next_event;
      HuCPU.next_user_event_ts = HuCPU.timestamp + next_user_event;

      set_fine_event(&HuCPU);
      HuC6280_FlushMPRCache();
   }

   return ret;
}
