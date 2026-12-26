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

/* As above, for the T flag, which only counts for a single instruction. It is
 * before that one, and then after it. */
#define T_NEXT 0x1000
#define T_DONE 0x2000

#define IRQ_NOTES (NOTED_IRQS | NOTED_FLAG | LOOK_AGAIN | T_NEXT | T_DONE)

/* As above, for when the program may be elsewhere in memory now */
#define REMAPPED 0x4000

enum
{
   IBM_TIA = 1,
   IBM_TAI,
   IBM_TDD,
   IBM_TII,
   IBM_TIN
};

HuC6280_t HuCPU;

/* Those of the round that skip_rounds() has kept, or 0 without one. It is for
 * the memory that was there then. */
static uint32_t kept_cycles;

static INLINE void set_mpr(HuC6280_t *cpu, unsigned i, uint8_t bank)
{
   uint8_t *r        = cpu->FastMap[bank];
   uint8_t *w        = cpu->FastMapW[bank];

   cpu->MPR[i]       = bank;
   cpu->FastPageR[i] = r ? (uintptr_t)r - i * 8192 : 0;
   cpu->FastPageW[i] = w ? (uintptr_t)w - i * 8192 : 0;
   kept_cycles       = 0;
}

void HuC6280_FlushMPRCache(void)
{
   unsigned i;

   for (i = 0; i < 9; i++)
      set_mpr(&HuCPU, i, HuCPU.MPR[i & 0x7]);
}

void HuC6280_Remapped(void)
{
   HuC6280_FlushMPRCache();
   HuCPU.IRQlow |= REMAPPED;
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

/* Everything that these call sees the time in clocks. */
static void events_slow(HuC6280_t *cpu)
{
   time_from_cpu(cpu);
   run_events(cpu);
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

/* Mostly there is no difference in the end. */
static void drop_note(HuC6280_t *cpu)
{
   if ((cpu->IRQlow & cpu->IRQMask) == (uint32_t)cpu->IRQSample)
      cpu->IRQlow &= ~NOTED_IRQS;
}

static void last_events(HuC6280_t *cpu)
{
   note_irqs(cpu);
   events_slow(cpu);
}

/* HuC6280_Run() has the time as what is left of it: the cycles until the next
 * event is due, which is when there are none. It hands that over to these, for
 * whatever may look at the time or pass it, and gets back what is left then. */
static INLINE void time_from_left(HuC6280_t *cpu, int32_t left)
{
   cpu->fine_ts = cpu->fine_end - (uint32_t)left * cpu->cycle_cost;
}

static INLINE int32_t count_left(HuC6280_t *cpu)
{
   const int32_t time = (int32_t)(cpu->fine_event_ts - cpu->fine_ts);
   /* Rounded up. It is one of the two, and these need no division. */
   const int32_t left = (cpu->cycle_cost == 3) ? (time + 2) / 3
      : (time + 11) / 12;

   cpu->fine_end      = cpu->fine_ts + (uint32_t)left * cpu->cycle_cost;
   return left;
}

static NO_INLINE int32_t due_events(HuC6280_t *cpu, int32_t left)
{
   time_from_left(cpu, left);
   events_slow(cpu);
   return count_left(cpu);
}

/* In the last cycle of an instruction */
static NO_INLINE int32_t due_last(HuC6280_t *cpu, int32_t left)
{
   time_from_left(cpu, left);
   last_events(cpu);
   return count_left(cpu);
}

/* Some cycles and the last one, for when an event is due in any of them. left
 * is from before these. */
static NO_INLINE int32_t due_cycles(HuC6280_t *cpu, int32_t left,
      uint32_t cycles)
{
   time_from_left(cpu, left);

   cpu->fine_ts += cycles * cpu->cycle_cost;
   if ((int32_t)(cpu->fine_event_ts - cpu->fine_ts) <= 0)
      events_slow(cpu);

   cpu->fine_ts += cpu->cycle_cost;
   if ((int32_t)(cpu->fine_event_ts - cpu->fine_ts) <= 0)
      last_events(cpu);

   return count_left(cpu);
}

/* What it read is in "latch" */
static NO_INLINE int32_t read_slow(HuC6280_t *cpu, int32_t left,
      uint32_t address)
{
   const unsigned bank = cpu->MPR[address >> 13];

   time_from_left(cpu, left);
   time_from_cpu(cpu);
   cpu->latch = cpu->ReadMap[bank]((bank << 13) | (address & 0x1FFF));
   time_to_cpu(cpu);
   return count_left(cpu);
}

static NO_INLINE int32_t write_slow(HuC6280_t *cpu, int32_t left,
      uint32_t address, uint8_t V)
{
   const unsigned bank = cpu->MPR[address >> 13];

   time_from_left(cpu, left);
   time_from_cpu(cpu);
   cpu->WriteMap[bank]((bank << 13) | (address & 0x1FFF), V);
   time_to_cpu(cpu);
   return count_left(cpu);
}

static NO_INLINE int32_t last_read(HuC6280_t *cpu, int32_t left,
      uint32_t address)
{
   note_irqs(cpu);
   left = read_slow(cpu, left, address);
   drop_note(cpu);
   return left;
}

static NO_INLINE int32_t last_write(HuC6280_t *cpu, int32_t left,
      uint32_t address, uint8_t V)
{
   note_irqs(cpu);
   left = write_slow(cpu, left, address, V);
   drop_note(cpu);
   return left;
}

/* The bank is always that of the I/O page. Bit 31 tells these from a write by
 * the program. */
static NO_INLINE int32_t write_vdc(HuC6280_t *cpu, int32_t left, uint32_t port,
      uint8_t V)
{
   note_irqs(cpu);
   time_from_left(cpu, left);
   time_from_cpu(cpu);
   cpu->WriteMap[0xFF](0x80000000U | (0xFF << 13) | port, V);
   time_to_cpu(cpu);
   drop_note(cpu);
   return count_left(cpu);
}

/* The new speed already counts for what comes next. */
static NO_INLINE int32_t set_speed(HuC6280_t *cpu, int32_t left, int high)
{
   time_from_left(cpu, left);
   cpu->speed      = high ? 1 : 0;
   cpu->cycle_cost = high ? 3 : 12;
   return count_left(cpu);
}

/* The first instruction from PC on, for when it is not all in one page of
 * memory */
static NO_INLINE int32_t fetch_slow(HuC6280_t *cpu, int32_t left, uint32_t PC)
{
   static const uint8_t lengths[256] =
   {
      1, 2, 1, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 3,
      3, 2, 1, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 1, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 3,
      1, 2, 1, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 2, 1, 2, 2, 2, 1, 3, 1, 1, 1, 3, 3, 3,
      1, 2, 1, 1, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 7, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 3,
      2, 2, 1, 3, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 4, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 3, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 4, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 3,
      2, 2, 1, 7, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 7, 1, 2, 2, 2, 1, 3, 1, 1, 1, 3, 3, 3,
      2, 2, 1, 7, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 3,
      2, 2, 2, 7, 1, 2, 2, 2, 1, 3, 1, 1, 1, 3, 3, 3
   };
   unsigned i;

   for (i = 0; !i || i < lengths[cpu->fetched[0]]; i++)
   {
      const uint32_t at    = (PC + i) & 0xFFFF;
      const uintptr_t page = cpu->FastPageR[at >> 13];

      if (page)
         cpu->fetched[i]   = *(const uint8_t*)(page + at);
      else
      {
         left              = read_slow(cpu, left, at);
         cpu->fetched[i]   = cpu->latch;
      }
   }

   return left;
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

/* Bytes that a loop goes back at most for skip_rounds() to be asked about it */
#define SHORT_LOOP 20

/* Instructions of the longest round */
#define ROUND_MAX 24

/* Of a round, one cell for each register and for each byte that it counts in */
#define CELL_MAX 6
#define CELL_NONE CELL_MAX

typedef struct
{
   const uint8_t *seen[ROUND_MAX * 4]; /* What it looked at or wrote, and its
                                        * program */
   uint8_t seen_len[ROUND_MAX * 4];
   uint8_t *at[CELL_MAX];              /* None for A, X and Y */
   uint8_t value[CELL_MAX];
   uint8_t moved[CELL_MAX];            /* What was added up to now */

   /* Branches that went by a cell which is counted in */
   uint8_t branch_cell[ROUND_MAX];
   uint8_t branch_value[ROUND_MAX];
   uint8_t branch_on_n[ROUND_MAX];
   unsigned branches;

   unsigned seen_count;
   unsigned cells;
   unsigned loaded;                    /* Registers with another value since */
   unsigned used;                      /* Those that were looked at before */
} round_t;

static INLINE void round_sees(round_t *r, const uint8_t *data, unsigned len)
{
   r->seen[r->seen_count]       = data;
   r->seen_len[r->seen_count++] = (uint8_t)len;
}

static INLINE uint8_t round_reg(round_t *r, unsigned reg)
{
   r->used |= (1 << reg) & ~r->loaded;
   return r->value[reg];
}

static INLINE void round_load(round_t *r, unsigned reg, uint8_t value)
{
   r->value[reg] = value;
   r->loaded    |= 1 << reg;
}

static const uint8_t *round_data(const HuC6280_t *cpu, round_t *r, uint32_t EA)
{
   unsigned i;
   const uint8_t *data;
   const uintptr_t page = cpu->FastPageR[EA >> 13];

   if (!page)
      return NULL;
   data = (const uint8_t*)(page + EA);
   for (i = 3; i < r->cells; i++)
      if (r->at[i] == data)
         return NULL;
   round_sees(r, data, 1);
   return data;
}

/* It may write only what is there already. */
static int round_writes(const HuC6280_t *cpu, round_t *r, uint32_t EA,
      uint8_t value)
{
   unsigned i;
   const uint8_t *data;
   const uintptr_t page = cpu->FastPageW[EA >> 13];

   if (!page)
      return 0;
   data = (const uint8_t*)(page + EA);
   for (i = 3; i < r->cells; i++)
      if (r->at[i] == data)
         return 0;
   round_sees(r, data, 1);
   return *data == value;
}

/* The cell for a byte that it counts in, which nothing else may look at */
static unsigned round_counter(const HuC6280_t *cpu, round_t *r, uint32_t EA)
{
   unsigned i;
   uint8_t *data;
   const uintptr_t page = cpu->FastPageW[EA >> 13];

   if (!page || page != cpu->FastPageR[EA >> 13])
      return CELL_NONE;
   data = (uint8_t*)(page + EA);
   for (i = 3; i < r->cells; i++)
      if (r->at[i] == data)
         return i;
   if (r->cells == CELL_MAX)
      return CELL_NONE;

   r->at[r->cells]    = data;
   r->value[r->cells] = *data;
   r->moved[r->cells] = 0;
   return r->cells++;
}

/* How many rounds go the same way at a branch, if value is what it went by in
 * the first, and step is added in each. on_n is for one by the N flag. */
static uint32_t rounds_alike(uint8_t value, uint8_t step, int on_n,
      uint32_t most)
{
   uint32_t i;
   const uint8_t was = on_n ? (value & 0x80) : !value;

   if (!step)
      return most;
   if (!on_n && step == 0xFF && value)
      return value;
   if (!on_n && step == 1 && value)
      return 0x100 - value;

   for (i = 1; i < most; i++)
   {
      value += step;
      if ((on_n ? (value & 0x80) : !value) != was)
         break;
   }
   return i;
}

/* For loops that do not end up in the same state, not to look at all of their
 * rounds */
static struct
{
   uint8_t pause[64]; /* Rounds to go until the next look */
   uint8_t last[64];
} loops;

/* The last round that left everything as it was. It does so again if all that
 * it saw is still the same. */
static struct
{
   round_t r;
   uint32_t was[ROUND_MAX * 4]; /* What it saw */
   uint32_t PC;
   uint32_t regs;
   uint32_t zn;
   uint8_t S;
} kept;

static INLINE uint32_t round_saw(const round_t *r, unsigned i)
{
   uint32_t ret;

   if (r->seen_len[i] == 1)
      return *r->seen[i];
   memcpy(&ret, r->seen[i], 4);
   return ret;
}

/* The registers after skip_rounds() */
static struct
{
   uint32_t zn;
   uint8_t reg[3];
} skipped;

/* Games wait for an interrupt in a loop that looks at memory and goes back,
 * thousands of times in a frame, or count down to pass the time. Until the next
 * event, there is nothing else that could change what is in memory. So have a
 * look at what the next round would do. If that leaves everything as it is, but
 * for what it counts in, do as many as go the same way and end before the event
 * in one step. The rest goes as always.
 *
 * This is for when the CPU has just gone back to PC. regs has A, X, Y and P. It
 * returns what is left then. If that is less than before, the registers are in
 * "skipped". P is as it was. */
static NO_INLINE int32_t skip_rounds(HuC6280_t *cpu, uint32_t PC,
      uint32_t regs, uint32_t old_zn, int32_t left, unsigned slot)
{
   enum { IMMEDIATE, ZERO_PAGE, ZERO_PAGE_X, ZERO_PAGE_Y, ABSOLUTE,
      ABSOLUTE_X, ABSOLUTE_Y, INDIRECT, INDIRECT_X, INDIRECT_Y };
   enum { LOAD, COMPARE, AND_BITS, OR_BITS, EOR_BITS, TEST, STORE, COUNT };
   enum { REG_A, REG_X, REG_Y, REG_0 };

   static const uint8_t mode_cycles[] = { 2, 4, 4, 4, 5, 5, 5, 7, 7, 7 };

   round_t *const r  = &kept.r;
   uint32_t rounds;
   unsigned i, step;
   uint32_t at       = PC;
   uint32_t zn       = old_zn;
   unsigned zn_cell  = CELL_NONE;
   int zn_set        = 0;
   int zn_used       = 0;    /* As it was before the round */
   uint32_t cycles   = 0;
   const uint8_t old = (uint8_t)(regs >> 24);
   uint8_t P         = old;
   uint8_t S         = cpu->S;

   /* Not if an interrupt comes first */
   if (left <= 0 || (cpu->IRQlow & cpu->IRQLook) || (P & T_FLAG))
      return left;

   if (     kept_cycles && kept.PC == PC && kept.regs == regs
         && kept.zn == old_zn && kept.S == S)
   {
      for (i = 0; i < r->seen_count; i++)
         if (round_saw(r, i) != kept.was[i])
            break;
      if (i == r->seen_count)
      {
         rounds         = (uint32_t)(left - 1) / kept_cycles;
         skipped.reg[0] = (uint8_t)regs;
         skipped.reg[1] = (uint8_t)(regs >> 8);
         skipped.reg[2] = (uint8_t)(regs >> 16);
         skipped.zn     = old_zn;
         return left - (int32_t)(rounds * kept_cycles);
      }
   }
   kept_cycles     = 0;

   r->value[REG_A] = (uint8_t)regs;
   r->value[REG_X] = (uint8_t)(regs >> 8);
   r->value[REG_Y] = (uint8_t)(regs >> 16);
   r->moved[REG_A] = r->moved[REG_X] = r->moved[REG_Y] = 0;
   r->branches     = 0;
   r->seen_count   = 0;
   r->cells        = 3;
   r->loaded       = 0;
   r->used         = 0;

   for (step = 0; ; step++)
   {
      unsigned kind, reg, mode, cell;
      uint32_t EA;
      uint8_t x, code;
      const uint8_t *op;
      const uint8_t *data;
      int taken;
      const uintptr_t page = cpu->FastPageR[at >> 13];

      if (step == ROUND_MAX || !page || (at & 0x1FFF) > 0x2000 - 7)
         goto give_up;
      op   = (const uint8_t*)(page + at);
      code = op[0];
      round_sees(r, op, 4);

      switch (code)
      {
#define OP(k, w, m) kind = k; reg = w; mode = m; break
#define OP_A(base, k) \
         case base + 0x09: OP(k, REG_A, IMMEDIATE); \
         case base + 0x05: OP(k, REG_A, ZERO_PAGE); \
         case base + 0x15: OP(k, REG_A, ZERO_PAGE_X); \
         case base + 0x0D: OP(k, REG_A, ABSOLUTE); \
         case base + 0x1D: OP(k, REG_A, ABSOLUTE_X); \
         case base + 0x19: OP(k, REG_A, ABSOLUTE_Y); \
         case base + 0x12: OP(k, REG_A, INDIRECT); \
         case base + 0x01: OP(k, REG_A, INDIRECT_X); \
         case base + 0x11: OP(k, REG_A, INDIRECT_Y)
         OP_A(0x00, OR_BITS);
         OP_A(0x20, AND_BITS);
         OP_A(0x40, EOR_BITS);
         OP_A(0xA0, LOAD);
         OP_A(0xC0, COMPARE);
         case 0xA2: OP(LOAD, REG_X, IMMEDIATE);
         case 0xA6: OP(LOAD, REG_X, ZERO_PAGE);
         case 0xB6: OP(LOAD, REG_X, ZERO_PAGE_Y);
         case 0xAE: OP(LOAD, REG_X, ABSOLUTE);
         case 0xBE: OP(LOAD, REG_X, ABSOLUTE_Y);
         case 0xA0: OP(LOAD, REG_Y, IMMEDIATE);
         case 0xA4: OP(LOAD, REG_Y, ZERO_PAGE);
         case 0xB4: OP(LOAD, REG_Y, ZERO_PAGE_X);
         case 0xAC: OP(LOAD, REG_Y, ABSOLUTE);
         case 0xBC: OP(LOAD, REG_Y, ABSOLUTE_X);
         case 0xE0: OP(COMPARE, REG_X, IMMEDIATE);
         case 0xE4: OP(COMPARE, REG_X, ZERO_PAGE);
         case 0xEC: OP(COMPARE, REG_X, ABSOLUTE);
         case 0xC0: OP(COMPARE, REG_Y, IMMEDIATE);
         case 0xC4: OP(COMPARE, REG_Y, ZERO_PAGE);
         case 0xCC: OP(COMPARE, REG_Y, ABSOLUTE);
         case 0x89: OP(TEST, REG_A, IMMEDIATE);
         case 0x24: OP(TEST, REG_A, ZERO_PAGE);
         case 0x34: OP(TEST, REG_A, ZERO_PAGE_X);
         case 0x2C: OP(TEST, REG_A, ABSOLUTE);
         case 0x3C: OP(TEST, REG_A, ABSOLUTE_X);
         /* TST, by what comes before the address */
         case 0x83: OP(TEST, REG_0, ZERO_PAGE);
         case 0xA3: OP(TEST, REG_0, ZERO_PAGE_X);
         case 0x93: OP(TEST, REG_0, ABSOLUTE);
         case 0xB3: OP(TEST, REG_0, ABSOLUTE_X);
         case 0x85: OP(STORE, REG_A, ZERO_PAGE);
         case 0x95: OP(STORE, REG_A, ZERO_PAGE_X);
         case 0x8D: OP(STORE, REG_A, ABSOLUTE);
         case 0x9D: OP(STORE, REG_A, ABSOLUTE_X);
         case 0x99: OP(STORE, REG_A, ABSOLUTE_Y);
         case 0x86: OP(STORE, REG_X, ZERO_PAGE);
         case 0x8E: OP(STORE, REG_X, ABSOLUTE);
         case 0x84: OP(STORE, REG_Y, ZERO_PAGE);
         case 0x8C: OP(STORE, REG_Y, ABSOLUTE);
         case 0x64: OP(STORE, REG_0, ZERO_PAGE);
         case 0x74: OP(STORE, REG_0, ZERO_PAGE_X);
         case 0x9C: OP(STORE, REG_0, ABSOLUTE);
         case 0x9E: OP(STORE, REG_0, ABSOLUTE_X);
         case 0xE6: case 0xC6: OP(COUNT, REG_0, ZERO_PAGE);
         case 0xEE: case 0xCE: OP(COUNT, REG_0, ABSOLUTE);
#undef OP_A
#undef OP

         case 0x1A: case 0x3A: cell = REG_A; goto count_reg;
         case 0xE8: case 0xCA: cell = REG_X; goto count_reg;
         case 0xC8: case 0x88: cell = REG_Y; goto count_reg;

         case 0x48: x = round_reg(r, REG_A); goto push;
         case 0xDA: x = round_reg(r, REG_X); goto push;
         case 0x5A: x = round_reg(r, REG_Y); goto push;
         case 0x68: reg = REG_A; goto pull;
         case 0xFA: reg = REG_X; goto pull;
         case 0x7A: reg = REG_Y; goto pull;

         case 0x8A: x = round_reg(r, REG_X); reg = REG_A; goto transfer;
         case 0x98: x = round_reg(r, REG_Y); reg = REG_A; goto transfer;
         case 0xAA: x = round_reg(r, REG_A); reg = REG_X; goto transfer;
         case 0xA8: x = round_reg(r, REG_A); reg = REG_Y; goto transfer;

         case 0x62: round_load(r, REG_A, 0); goto one_byte;
         case 0x82: round_load(r, REG_X, 0); goto one_byte;
         case 0xC2: round_load(r, REG_Y, 0); goto one_byte;
         case 0x18: P &= ~C_FLAG;             goto one_byte;
         case 0x38: P |= C_FLAG;              goto one_byte;
         case 0xB8: P &= ~V_FLAG;             goto one_byte;
         case 0x58: /* CLI and SEI, if they change nothing */
            if (P & I_FLAG)
               goto give_up;
            goto one_byte;
         case 0x78:
            if (!(P & I_FLAG))
               goto give_up;
            goto one_byte;
         case 0xEA: goto one_byte;

         case 0x4C: /* JMP */
            at      = op[1] | (op[2] << 8);
            cycles += 4;
            goto jumped;

         case 0x20: /* JSR */
            at += 2;
            if (     !round_writes(cpu, r, 0x2100 | S, (uint8_t)(at >> 8))
                  || !round_writes(cpu, r, 0x2100 | (uint8_t)(S - 1),
                     (uint8_t)at))
               goto give_up;
            S      -= 2;
            at      = op[1] | (op[2] << 8);
            cycles += 7;
            goto jumped;

         case 0x60: /* RTS */
            if (!(data = round_data(cpu, r, 0x2100 | (uint8_t)(S + 1))))
               goto give_up;
            at      = *data;
            if (!(data = round_data(cpu, r, 0x2100 | (uint8_t)(S + 2))))
               goto give_up;
            at      = ((at | (*data << 8)) + 1) & 0xFFFF;
            S      += 2;
            cycles += 7;
            goto jumped;

         case 0x80: /* BRA */
            taken = 1;
            goto branch;

         default:
            if ((code & 0x0F) == 0x0F) /* BBR, BBS */
            {
               if (!(data = round_data(cpu, r, 0x2000 | op[1])))
                  goto give_up;
               taken   = ((*data >> ((code >> 4) & 7)) & 1) == code >> 7;
               cycles += 4;
               op     += 1;
               at     += 1;
            }
            else if ((code & 0x1F) == 0x10)
            {
               /* By the N, V, C or Z flag; bit 5 is what it has to be */
               const unsigned flag = code >> 6;
               const int set       = (flag == 0) ? (zn & 0x8080) != 0
                  : (flag == 1) ? (P & V_FLAG) != 0
                  : (flag == 2) ? (P & C_FLAG) != 0 : !(zn & 0xFF);

               taken = set == ((code >> 5) & 1);
               if (flag == 0 || flag == 3)
               {
                  if (!zn_set)
                     zn_used = 1;
                  else if (zn_cell != CELL_NONE)
                  {
                     r->branch_cell[r->branches]    = (uint8_t)zn_cell;
                     r->branch_value[r->branches]   = (uint8_t)zn;
                     r->branch_on_n[r->branches++]  = flag == 0;
                  }
               }
            }
            else
               goto give_up;

         branch:
            cycles += taken ? 4 : 2;
            at      = (at + 2 + (taken ? (int8_t)op[1] : 0)) & 0xFFFF;
            goto jumped;

         push:
            if (!round_writes(cpu, r, 0x2100 | S, x))
               goto give_up;
            S--;
            cycles += 1;
            goto one_byte;

         pull:
            S++;
            if (!(data = round_data(cpu, r, 0x2100 | S)))
               goto give_up;
            x       = *data;
            cycles += 2;
         transfer:
            round_load(r, reg, x);
            zn      = x;
            zn_cell = CELL_NONE;
            zn_set  = 1;
            goto one_byte;

         count_reg:
            /* INC A, INX and INY; the others go down. */
            x              = (code == 0x1A || code == 0xE8 || code == 0xC8)
               ? 1 : 0xFF;
            r->value[cell] += x;
            if (!(r->loaded & (1 << cell)))
            {
               /* Most often an index */
               if (r->used & (1 << cell))
                  goto give_up;
               r->moved[cell] += x;
            }
            zn             = r->value[cell];
            zn_cell        = (r->loaded & (1 << cell)) ? CELL_NONE : cell;
            zn_set         = 1;
         one_byte:
            cycles += 2;
            at      = (at + 1) & 0xFFFF;
            goto jumped;
      }

      cycles += mode_cycles[mode];
      if (kind == TEST && reg == REG_0)
      {
         op++;
         at++;
         cycles += 3;
      }

      if (mode == IMMEDIATE)
      {
         x   = op[1];
         at += 2;
      }
      else
      {
         switch (mode)
         {
            case ZERO_PAGE:
               EA  = 0x2000 | op[1];
               break;
            case ZERO_PAGE_X:
               EA  = 0x2000 | (uint8_t)(op[1] + round_reg(r, REG_X));
               break;
            case ZERO_PAGE_Y:
               EA  = 0x2000 | (uint8_t)(op[1] + round_reg(r, REG_Y));
               break;
            case ABSOLUTE:
            case ABSOLUTE_X:
            case ABSOLUTE_Y:
               EA  = op[1] | (op[2] << 8);
               if (mode != ABSOLUTE)
                  EA += round_reg(r, (mode == ABSOLUTE_X) ? REG_X : REG_Y);
               at++;
               break;
            default:
               x = op[1];
               if (mode == INDIRECT_X)
                  x += round_reg(r, REG_X);
               if (!(data = round_data(cpu, r, 0x2000 | x)))
                  goto give_up;
               EA  = *data;
               x++;
               if (!(data = round_data(cpu, r, 0x2000 | x)))
                  goto give_up;
               EA |= *data << 8;
               if (mode == INDIRECT_Y)
                  EA += round_reg(r, REG_Y);
               break;
         }
         at += 2;

         if (kind == STORE)
         {
            if (!round_writes(cpu, r, EA,
                     (uint8_t)((reg == REG_0) ? 0 : round_reg(r, reg))))
               goto give_up;
            at &= 0xFFFF;
            goto jumped;
         }

         if (kind == COUNT)
         {
            if ((cell = round_counter(cpu, r, EA)) == CELL_NONE)
               goto give_up;
            x              = (code & 0x20) ? 1 : 0xFF;
            r->value[cell] += x;
            r->moved[cell] += x;
            zn             = r->value[cell];
            zn_cell        = cell;
            zn_set         = 1;
            cycles        += 2;
            at            &= 0xFFFF;
            goto jumped;
         }

         if (!(data = round_data(cpu, r, EA)))
            goto give_up;
         x = *data;
      }

      at     &= 0xFFFF;
      zn_cell = CELL_NONE;
      zn_set  = 1;

      switch (kind)
      {
         case LOAD:
            round_load(r, reg, x);
            zn = x;
            break;
         case COMPARE:
            {
               const uint8_t value = round_reg(r, reg);
               zn = (uint8_t)(value - x);
               P  = (P & ~C_FLAG) | (value >= x);
            }
            break;
         case TEST:
            P  = (P & ~V_FLAG) | (x & V_FLAG);
            ZN_BIT(x & ((reg == REG_0) ? op[0] : round_reg(r, REG_A)), x);
            break;
         default:
            zn = round_reg(r, REG_A);
            zn = (kind == AND_BITS) ? (zn & x)
               : (kind == OR_BITS)  ? (zn | x) : (zn ^ x);
            round_load(r, REG_A, (uint8_t)zn);
            break;
      }

jumped:
      if (at == PC)
         break;
   }

   /* The next one has to begin like this one. */
   if (S != cpu->S || P != old)
      goto give_up;
   for (i = 0; i < 3; i++)
   {
      if (r->loaded & (1 << i))
      {
         if (r->value[i] != (uint8_t)(regs >> (i * 8)))
            goto give_up;
         r->moved[i] = 0;
      }
      else if (r->moved[i] && (r->used & (1 << i)))
         goto give_up;
   }
   if (zn_cell != CELL_NONE && !r->moved[zn_cell])
      zn_cell = CELL_NONE;
   if (zn_used && (zn_cell != CELL_NONE
            || !(zn & 0xFF)       != !(old_zn & 0xFF)
            || !(zn & 0x8080)     != !(old_zn & 0x8080)))
      goto give_up;

   /* Nothing else may have looked at what it counts in. */
   for (i = 3; i < r->cells; i++)
   {
      unsigned j;
      for (j = 0; j < r->seen_count; j++)
         if ((size_t)(r->at[i] - r->seen[j]) < r->seen_len[j])
            goto give_up;
   }

   loops.last[slot] = 0;
   rounds           = (uint32_t)(left - 1) / cycles;
   for (i = 0; i < r->branches; i++)
   {
      const uint32_t most = rounds_alike(r->branch_value[i],
            r->moved[r->branch_cell[i]], r->branch_on_n[i], rounds);
      if (rounds > most)
         rounds = most;
   }
   if (!rounds)
      return left;

   for (i = 0; i < 3; i++)
      skipped.reg[i] = (uint8_t)((regs >> (i * 8)) + r->moved[i] * rounds);
   for (; i < r->cells; i++)
      *r->at[i]      += (uint8_t)(r->moved[i] * rounds);
   skipped.zn        = (zn_cell == CELL_NONE) ? zn
      : (uint8_t)(zn + r->moved[zn_cell] * (rounds - 1));

   if (     r->cells == 3 && zn == old_zn
         && !(r->moved[REG_A] | r->moved[REG_X] | r->moved[REG_Y]))
   {
      for (i = 0; i < r->seen_count; i++)
         kept.was[i] = round_saw(r, i);
      kept.PC        = PC;
      kept.regs      = regs;
      kept.zn        = zn;
      kept.S         = S;
      kept_cycles    = cycles;
   }

   return left - (int32_t)(rounds * cycles);

give_up:
   loops.last[slot]  = (uint8_t)((loops.last[slot] * 2 + 1) & 127);
   loops.pause[slot] = loops.last[slot];
   return left;
}

/* From here on, everything works on the locals of HuC6280_Run().
 *
 * The time is one of them: see time_from_left().
 *
 * The program is followed by "ip", which points to where it is in memory. It
 * is good from ip_start to ip_end, where all of an instruction is sure to be
 * there. What to take off it for PC is "base". As the MPRs only change in here,
 * and other changes are noted, that is until a jump, or the end of the page.
 * An instruction that is not in one piece is put in cpu->fetched, and then
 * ip_end is right behind its start.
 *
 * zn has the N and Z flags: Z is set if the lower 8 bits are 0, and N if bit 7
 * or 15 is set. Those of P mean nothing while it runs.
 *
 * Before each instruction, IRQlow and IRQLook tell if there is anything to do.
 * What counts then is as it was before the last cycle of the one that went
 * before. If that is not how it is now, it was noted. */

#define ADDCYC(n) do { \
   left -= (n); \
   if (MDFN_UNLIKELY(left <= 0)) \
      left = due_events(cpu, left); \
} while (0)

/* RD_LAST(), WR_LAST() and NOTE_P() are for what comes after these two. */
#define LASTCYC() do { \
   left -= 1; \
   if (MDFN_UNLIKELY(left <= 0)) \
      left = due_last(cpu, left); \
} while (0)

/* ADDCYC(n) and LASTCYC() */
#define ENDCYC(n) do { \
   left -= (n) + 1; \
   if (MDFN_UNLIKELY(left <= 0)) \
      left = due_cycles(cpu, left + (n) + 1, n); \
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
   { \
      left   = slow(cpu, left, ra_); \
      target = cpu->latch; \
   } \
} while (0)
#define RD(target, address)      RD_BY(target, address, read_slow)
#define RD_LAST(target, address) RD_BY(target, address, last_read)

#define WR_BY(address, value, slow) do { \
   const uint32_t wa_    = (address); \
   const uintptr_t page_ = cpu->FastPageW[wa_ >> 13]; \
   if (MDFN_LIKELY(page_)) \
      *(uint8_t*)(page_ + wa_) = (uint8_t)(value); \
   else \
      left = slow(cpu, left, wa_, (uint8_t)(value)); \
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
#define FETCH(target) target = *ip++
#define FETCH16(target) do { \
   target = ip[0] | (ip[1] << 8); \
   ip    += 2; \
} while (0)

#define PC_NOW() ((uint32_t)((uintptr_t)ip - base) & 0xFFFF)

/* For how it is after a jump, if that is to a page of memory. Otherwise, it is
 * found out at the start of the next instruction. */
#define FOLLOW_PC() do { \
   const uintptr_t page_ = cpu->FastPageR[PC >> 13]; \
   if (MDFN_LIKELY(page_ && (PC & 0x1FFF) <= 0x2000 - 7)) \
   { \
      base     = page_; \
      ip       = (const uint8_t*)(page_ + PC); \
      ip_start = (const uint8_t*)(page_ + (PC & 0xE000)); \
      ip_end   = ip_start + 0x2000 - 6; \
   } \
   else \
   { \
      base     = (uintptr_t)cpu->fetched - PC; \
      ip       = cpu->fetched; \
      ip_start = ip; \
      ip_end   = ip; \
   } \
} while (0)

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
      ip += disp; \
      if ((uint8_t)disp >= 0x100 - SHORT_LOOP) \
         goto went_back; \
      if (MDFN_UNLIKELY(ip < ip_start)) \
         goto left_page; \
   } \
   else \
   { \
      ENDCYC(1); \
      ip++; \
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
#define EA_AB(reg) { FETCH16(EA); EA += reg; }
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
   left = write_vdc(cpu, left, port, x); \
   break; \
}

/* Block transfers go on where they were if one ends in between. */
#define BLOCK(kind, from, to, advance) { \
   PUSH(Y); \
   PUSH(A); \
   PUSH(X); \
   FETCH16(bmt_src); \
   FETCH16(bmt_dest); \
   FETCH16(bmt_length); \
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
   int32_t left;
   const uint8_t *ip, *ip_start, *ip_end;
   uintptr_t base;
   uint32_t PC            = cpu->PC & 0xFFFF;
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
   left                   = count_left(cpu);
   UNPACK_P();
   cpu->IRQlow            = (cpu->IRQlow & ~HUC6280_EXIT) | LOOK_AGAIN;
   cpu->IRQLook           = LOOK_AGAIN;
   if (P & T_FLAG)
      cpu->IRQlow        |= cpu->in_block_move ? T_DONE : T_NEXT;
   FOLLOW_PC();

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

         if ((cpu->IRQlow & (T_NEXT | T_DONE)) == T_DONE)
            P        &= ~T_FLAG;
         cpu->IRQlow  = (cpu->IRQlow & ~IRQ_NOTES)
            | ((cpu->IRQlow & T_NEXT) ? T_DONE : 0);

         /* One that is held back can be there for long. */
         cpu->IRQLook = HUC6280_EXIT | IRQ_NOTES | REMAPPED
            | ((P & I_FLAG) ? 0 : cpu->IRQMask);

         if (cpu->IRQlow & (HUC6280_EXIT | REMAPPED))
         {
            if (cpu->IRQlow & HUC6280_EXIT)
            {
               cpu->IRQSample   = (p_sample & I_FLAG)
                  ? (irqs & HUC6280_RESET) : irqs;
               cpu->IFlagSample = p_sample & I_FLAG;
               goto leave;
            }

            /* As at the end of the page */
            cpu->IRQlow &= ~REMAPPED;
            ip_end       = ip;
         }

         if (irqs & HUC6280_RESET)
         {
            left             = set_speed(cpu, left, 0);
            cpu->IRQMask     = 7;
            cpu->IRQSample   = irqs & ~HUC6280_RESET;
            cpu->IFlagSample = p_sample;
            cpu->IRQlow      = (cpu->IRQlow & ~HUC6280_RESET)
               | NOTED_IRQS | NOTED_FLAG | LOOK_AGAIN;
            set_mpr(cpu, 7, 0);
            RD16(PC, 0xFFFE, 0xFFFF);
            P                = I_FLAG;
            UNPACK_P();
            goto jumped;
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

            PC = PC_NOW();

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
            cpu->IRQLook = HUC6280_EXIT | IRQ_NOTES | REMAPPED;
            ADDCYC(1);
            RD(lo, vector);
            ADDCYC(1);
            RD(hi, vector + 1);
            PC = lo | (hi << 8);
            LASTCYC();
            goto jumped;
         }
      }

      if (MDFN_UNLIKELY(ip >= ip_end))
      {
         PC = PC_NOW();
         FOLLOW_PC();
         if (ip == ip_end)
         {
            left   = fetch_slow(cpu, left, PC);
            ip_end = ++ip_start;
         }
      }

      FETCH(opcode);

      switch (opcode)
      {
         case 0x00: /* BRK */
            PC = PC_NOW() + 1;
            P &= ~T_FLAG;
            PUSH(PC >> 8);
            PUSH(PC);
            PUSH(PACK_P() | B_FLAG);
            P  = (P | I_FLAG) & ~D_FLAG;
            cpu->IRQlow |= LOOK_AGAIN;
            RD16(PC, 0xFFF6, 0xFFF7);
            ENDCYC(7);
            goto jumped;

         case 0x40: /* RTI */
            {
               uint8_t lo, hi;
               POP(P);
               UNPACK_P();
               cpu->IRQlow |= (P & T_FLAG) ? (LOOK_AGAIN | T_NEXT)
                  : LOOK_AGAIN;
               POP(lo);
               POP(hi);
               PC = lo | (hi << 8);
               ENDCYC(6);
            }
            goto jumped;

         case 0x60: /* RTS */
            {
               uint8_t lo, hi;
               POP(lo);
               POP(hi);
               PC = ((lo | (hi << 8)) + 1) & 0xFFFF;
               ENDCYC(6);
            }
            goto jumped;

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
            if (P & T_FLAG)
               cpu->IRQlow |= T_NEXT;
            break;

         case 0x4C: /* JMP */
            {
               const uint32_t at = PC_NOW();
               FETCH16(PC);
               ENDCYC(3);
               if (at - PC > SHORT_LOOP)
                  goto jumped;
               FOLLOW_PC();
            }
            goto went_back;

         case 0x6C: /* JMP (abs) */
            {
               uint32_t EA;
               EA_AB(0);
               RD16(PC, EA, EA + 1);
               ENDCYC(6);
            }
            goto jumped;

         case 0x7C: /* JMP (abs,X) */
            {
               uint32_t EA;
               EA_AB(X);
               RD16(PC, EA, EA + 1);
               ENDCYC(6);
            }
            goto jumped;

         case 0x20: /* JSR */
            {
               uint8_t lo, hi;
               FETCH(lo);
               PC = PC_NOW();
               PUSH(PC >> 8);
               PUSH(PC);
               FETCH(hi);
               PC = lo | (hi << 8);
               ENDCYC(6);
            }
            goto jumped;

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
            cpu->IRQlow |= T_NEXT;
            break;

         case 0x54: /* CSL */
            ADDCYC(2);
            left = set_speed(cpu, left, 0);
            LASTCYC();
            break;

         case 0xD4: /* CSH */
            ADDCYC(2);
            left = set_speed(cpu, left, 1);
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
            PC = PC_NOW();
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
               for (i = 0; x; i++, x >>= 1)
                  if (x & 1)
                     A = cpu->MPR[i];
               ENDCYC(3);
            }
            break;

         case 0x53: /* TAM */
            {
               unsigned i;
               uint8_t x;
               FETCH(x);
               if (x & 1)
                  set_mpr(cpu, 8, A);
               for (i = 0; x; i++, x >>= 1)
                  if (x & 1)
                     set_mpr(cpu, i, A);
               ENDCYC(4);
            }
            PC = PC_NOW();
            goto jumped;

         case 0xEA:
         default:
            ENDCYC(1);
            break;
      }

      continue;

went_back:
      {
         const unsigned slot = (uintptr_t)ip % sizeof(loops.pause);

         if (loops.pause[slot])
            loops.pause[slot]--;
         else
         {
            const int32_t before = left;

            cpu->S = S;
            left   = skip_rounds(cpu, PC_NOW(), A | (X << 8) | (Y << 16)
                  | ((uint32_t)P << 24), zn, left, slot);
            if (left != before)
            {
               A  = skipped.reg[0];
               X  = skipped.reg[1];
               Y  = skipped.reg[2];
               zn = skipped.zn;
            }
         }
      }
      if (MDFN_LIKELY(ip >= ip_start))
         continue;

left_page:
      PC = PC_NOW();

jumped:
      FOLLOW_PC();
      continue;

      T_MODE(and, AND_A)
      T_MODE(eor, EOR_A)
      T_MODE(ora, ORA_A)
      T_MODE(adc, ADC_A)
   }

leave:
   time_from_left(cpu, left);
   time_from_cpu(cpu);
   if (cpu->in_block_move)
      timer_sync(cpu);

   cpu->PC             = PC_NOW();
   cpu->IRQlow        &= ~(HUC6280_EXIT | IRQ_NOTES | REMAPPED);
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
