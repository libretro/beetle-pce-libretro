/* This program is free software; you can redistribute it and/or modify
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

/* What the BIOS of a System Card 3 does, without its program. This was written
 * from public documentation of its functions, and from what they were seen to
 * read, write and return.
 *
 * The ROM has the table of its functions at $E000, as games expect. In there is
 * an instruction that a HuC6280 does not have ($FC), with a number, and the CPU
 * calls trap() for it. What goes on for longer is done in steps, each of which
 * is another call, so that interrupts get through as they do on a console.
 *
 * All that is on the CD comes by way of the registers of the drive, and takes
 * as long as it would. */

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "pce.h"
#include "huc6280.h"
#include "../cdrom/CDUtility.h"
#include "../cdrom/scsicd.h"
#include "syscard.h"
#include "syscard_font.h"
#include "syscard_gfx.h"
#include "syscard_psg.h"

#define N_FLAG 0x80
#define I_FLAG 0x04
#define Z_FLAG 0x02
#define C_FLAG 0x01

/* What is behind the functions in the ROM. Each has one more number. */
#define FN_COUNT    82
#define FN_WAIT     0x80
#define FN_IRQ2     0x82
#define FN_IRQ1     0x83
#define FN_IRQ1_END 0x84
#define FN_TIMER    0x85
#define FN_BOOT     0x86

#define ROM_WAIT    0xE100
#define ROM_IRQ2    0xE120
#define ROM_IRQ1    0xE140
#define ROM_TIMER   0xE160
#define ROM_BOOT    0xE180
#define ROM_RTS     0xE1A0
#define ROM_RTI     0xE1A1

/* Its variables */
#define AL          0x20F8
#define AH          0x20F9
#define BL          0x20FA
#define BH          0x20FB
#define CL          0x20FC
#define CH          0x20FD
#define DL          0x20FE
#define DH          0x20FF
#define TIME_SYNC   0x20E6
#define MAIN_SYNC   0x20E7
#define CR_LOW      0x20F3
#define CR_HIGH     0x20F4
#define IRQ_USER    0x20F5
#define VDC_STATUS  0x20F6
#define VDC_REG     0x20F7
#define HOOK_VSYNC  0x2208
#define HOOK_HSYNC  0x220A
#define SCROLL_X1   0x220C
#define SCROLL_X2   0x220E
#define SCROLL_Y1   0x2210
#define SCROLL_Y2   0x2212
#define SATB        0x2214
#define SPRITE      0x2216
#define COLOR_CMD   0x221F
#define JOY_RESET   0x2227
#define JOY         0x2228
#define JOY_TRG     0x222D
#define JOY_OLD     0x2232
#define IRQ_COUNT   0x2241
#define VDC_MWR     0x2242
#define VDC_DCR     0x2243
#define SCR_MODE    0x2244
#define RANDOM      0x2249
#define CD_BUFFER   0x2256
#define REC_BASE    0x2274
#define SOFT_RESET  0x2284
#define LOAD_FROM   0x224D      /* The record, high byte first */
#define LOAD_COUNT  0x2250
#define LOAD_BUS    0x227A
#define LOAD_POS    0x22C1
#define LOAD_STEP   0x22C2
#define LOAD_TO     0x22C3
#define PLAY_AGAIN  0x22A5
#define PLAY_LENGTH 0x22A6
#define PLAY_START  0x22A8
#define PLAY_RATE   0x22AA

/* $1800 */
#define BUS_BSY     0x80
#define BUS_REQ     0x40
#define BUS_MSG     0x20
#define BUS_CD      0x10
#define BUS_IO      0x08
#define BUS_PHASE   (BUS_BSY | BUS_MSG | BUS_CD | BUS_IO)
#define PHASE_CMD   (BUS_BSY | BUS_CD)
#define PHASE_DATA  (BUS_BSY | BUS_IO)
#define PHASE_STAT  (BUS_BSY | BUS_CD | BUS_IO)

/* $1802 and $1803 */
#define CD_IRQ_HALF 0x04
#define CD_IRQ_END  0x08
#define CD_IRQ_DONE 0x20
#define CD_IRQ_DATA 0x40
#define CD_ACK      0x80

#define SECTOR      2048

/* Bytes that go in one step */
#define STEP_BYTES  4

/* How often it tries before it gives up */
#define TRIES       6

enum
{
   JOB_DELAY,           /* It is done, but takes time */
   JOB_VSYNC,
   JOB_ADPCM_READ,
   JOB_ADPCM_WRITE,
   JOB_CD_FIRST,        /* From here on, it uses the drive */
   JOB_STATUS = JOB_CD_FIRST,
   JOB_RESET,
   JOB_BASE,
   JOB_SEEK,
   JOB_READ,
   JOB_EXEC,
   JOB_ADPCM_LOAD,
   JOB_CPLAY,
   JOB_PLAY,
   JOB_SEARCH,
   JOB_PAUSE,
   JOB_SUBQ,
   JOB_DINFO,
   JOB_CONTENTS,
   JOB_BOOT,
   JOB_CLEAR            /* The area to draw on. It does not use the drive. */
};

/* Where a command to the drive is */
enum
{
   CD_IDLE,
   CD_SELECT,
   CD_COMMAND,
   CD_DATA,
   CD_STATUS,
   CD_MESSAGE,
   CD_RELEASE
};

/* Where data goes to */
enum
{
   TO_BUFFER,
   TO_MEMORY,
   TO_BANKS,
   TO_VRAM,
   TO_ADPCM,
   TO_NOWHERE
};

enum { JOB_MAX = 4 };

/* All bytes and uint32_t for the state */
typedef struct
{
   uint8_t kind;
   uint8_t step;
   uint8_t S;           /* Of whoever called it */
   uint8_t A, X, Y;     /* To return */
   uint8_t carry;
   uint8_t tries;
   uint8_t base;        /* Which copy of the data on the disc */
   uint8_t to;
   uint8_t bank;
   uint8_t phase;
   uint8_t command[10];
   uint8_t length;
   uint8_t pos;
   uint8_t status;
   uint8_t kept[4];
   uint8_t buffer[18];
   uint8_t pad[3];
   uint32_t address;
   uint32_t left;
   uint32_t record;
   uint32_t jump;
   uint32_t cycles;
} job_t;

static uint8_t rom[8192];
static job_t jobs[JOB_MAX];
static uint8_t job_count;

/* What ADPCM is played from the disc while it is read */
static struct
{
   uint32_t record;
   int32_t left;        /* It may read some more than there is. */
   uint8_t active;
   uint8_t reading;
} cplay;

/* Memory as the program sees it, and the registers wherever it has them. Each
 * access to these happens at the time that the CPU has. */

static uint8_t rd(uint32_t address)
{
   const unsigned bank = HuCPU.MPR[(address >> 13) & 7];
   const uint8_t *data = HuCPU.FastMap[bank];

   if (data)
      return data[address & 0x1FFF];
   return HuCPU.ReadMap[bank]((bank << 13) | (address & 0x1FFF));
}

static void wr_bank(unsigned bank, uint32_t address, uint8_t value)
{
   uint8_t *data = HuCPU.FastMapW[bank];

   if (data)
      data[address & 0x1FFF] = value;
   else
      HuCPU.WriteMap[bank]((bank << 13) | (address & 0x1FFF), value);
}

static void wr(uint32_t address, uint8_t value)
{
   wr_bank(HuCPU.MPR[(address >> 13) & 7], address, value);
}

static uint32_t rd16(uint32_t address)
{
   return rd(address) | (rd(address + 1) << 8);
}

static void wr16(uint32_t address, uint32_t value)
{
   wr(address, (uint8_t)value);
   wr(address + 1, (uint8_t)(value >> 8));
}

static uint8_t in(uint32_t port)
{
   return HuCPU.ReadMap[0xFF]((0xFFU << 13) | port);
}

static void out(uint32_t port, uint8_t value)
{
   HuCPU.WriteMap[0xFF]((0xFFU << 13) | port, value);
}

uint8_t SysCard_Read(uint32_t address)
{
   return rd(address);
}

uint8_t SysCard_ReadBank(unsigned bank, uint32_t address)
{
   const uint8_t *data = HuCPU.FastMap[bank & 0xFF];

   if (data)
      return data[address & 0x1FFF];
   return HuCPU.ReadMap[bank & 0xFF](((bank & 0xFF) << 13)
         | (address & 0x1FFF));
}

void SysCard_Write(uint32_t address, uint8_t value)
{
   wr(address, value);
}

uint8_t SysCard_In(uint32_t port)
{
   return in(port);
}

void SysCard_Out(uint32_t port, uint8_t value)
{
   out(port, value);
}

static void pass(int cycles)
{
   HuC6280_StealCycles(cycles);
}

/* The cycles until something can be different, for a step that waits. Nothing
 * changes before the next event. */
static int until_event(int least)
{
   const int32_t clocks = (int32_t)(HuCPU.next_event_ts - HuCPU.timestamp);
   const int32_t cycles = clocks * (int32_t)HuCPU.overclock_rate
      / (int32_t)HuCPU.cycle_cost;

   /* Always as many as some waits of "least" have, so that events that change
    * nothing do not change when it sees one that does. There are more of them
    * after a state was loaded. */
   if (cycles < least)
      return least;
   if (cycles >= 480)
      return 480 / least * least;
   return ((int)cycles / least + 1) * least;
}

static void vdc(uint8_t reg, uint32_t value)
{
   out(0x0000, reg);
   out(0x0002, (uint8_t)value);
   out(0x0003, (uint8_t)(value >> 8));
}

/* The one that interrupts go back to */
static void vdc_select(uint8_t reg)
{
   wr(VDC_REG, reg);
   out(0x0000, reg);
}

static void set_zn(uint8_t value)
{
   HuCPU.P = (HuCPU.P & ~(N_FLAG | Z_FLAG)) | (value & N_FLAG)
      | (value ? 0 : Z_FLAG);
}

static void set_carry(int carry)
{
   HuCPU.P = (HuCPU.P & ~C_FLAG) | (carry ? C_FLAG : 0);
}

static void ret_a(uint8_t value)
{
   HuCPU.A = value;
   set_zn(value);
}

/* Without an error if it is 0 */
static void ret_error(uint8_t error)
{
   ret_a(error);
   set_carry(error != 0);
}

static void push_address(uint32_t address)
{
   wr(0x2100 | HuCPU.S--, (uint8_t)(address >> 8));
   wr(0x2100 | HuCPU.S--, (uint8_t)address);
}

static uint8_t to_bcd(unsigned value)
{
   return (uint8_t)(((value / 10) << 4) | (value % 10));
}

static unsigned from_bcd(uint8_t value)
{
   return (value >> 4) * 10 + (value & 0xF);
}

/* Jobs. One that is started while there is another comes from an interrupt, and
 * is over first. */

static job_t *top_job(void)
{
   return job_count ? &jobs[job_count - 1] : NULL;
}

static job_t *start_job(uint8_t kind)
{
   job_t *job;

   /* The program has left those behind that it should have returned to. */
   while (job_count && jobs[job_count - 1].S <= HuCPU.S)
      job_count--;
   if (job_count == JOB_MAX)
   {
      memmove(jobs, jobs + 1, sizeof(jobs) - sizeof(jobs[0]));
      job_count--;
   }

   job        = &jobs[job_count++];
   memset(job, 0, sizeof(*job));
   job->kind  = kind;
   job->S     = HuCPU.S;
   job->X     = HuCPU.X;
   job->Y     = HuCPU.Y;
   HuCPU.PC   = ROM_WAIT;
   return job;
}

/* Interrupts get in all along. */
static void take_time(uint32_t cycles)
{
   job_t *job  = start_job(JOB_DELAY);

   job->A      = HuCPU.A;
   job->carry  = HuCPU.P;
   job->cycles = cycles;
}

static int finish_job(job_t *job, uint8_t error)
{
   HuCPU.X   = job->X;
   HuCPU.Y   = job->Y;
   ret_error(error);
   HuCPU.PC += 2;       /* To the RTS */
   job_count--;
   return 20;
}

/* The drive. Every byte is handed over by both sides: REQ, ACK, no REQ, and no
 * ACK. */

static void ack_byte(void)
{
   const uint8_t irqs = in(0x1802) & ~CD_ACK;

   out(0x1802, irqs | CD_ACK);
   pass(12);
   out(0x1802, irqs);
   pass(12);
}

static void select_drive(void)
{
   out(0x1801, 0x81);
   out(0x1800, 0x81);
   pass(20);
}

/* A command from before may still have something to say. Returns 0 once it is
 * all over. */
static int clear_bus(void)
{
   const uint8_t bus = in(0x1800);

   if (!(bus & BUS_BSY))
      return 0;

   if (bus & BUS_REQ)
   {
      if (!(bus & BUS_IO))
         out(0x1801, 0xFF);
      ack_byte();
   }
   return 1;
}

static void command(job_t *job, uint8_t code, uint8_t length)
{
   memset(job->command, 0, sizeof(job->command));
   job->command[0] = code;
   job->length     = length;
   job->pos        = 0;
   job->phase      = CD_SELECT;
   job->to         = TO_BUFFER;
}

static void command_read(job_t *job, uint32_t record, uint8_t count)
{
   command(job, 0x08, 6);
   job->command[1] = (uint8_t)(record >> 16);
   job->command[2] = (uint8_t)(record >> 8);
   job->command[3] = (uint8_t)record;
   job->command[4] = count;
}

static void command_dinfo(job_t *job, uint8_t kind, uint8_t track)
{
   command(job, 0xDE, 10);
   job->command[1] = kind;
   job->command[2] = track;
}

/* One that goes nowhere but to a register is read faster. */
static void take_byte(job_t *job, uint8_t value)
{
   switch (job->to)
   {
      case TO_BUFFER:
         if (job->pos < sizeof(job->buffer))
            job->buffer[job->pos++] = value;
         return;

      case TO_NOWHERE:
         return;
   }

   if (!job->left)
      return;
   job->left--;

   switch (job->to)
   {
      case TO_MEMORY:
         wr(job->address & 0xFFFF, value);
         break;

      case TO_BANKS:
         wr_bank(job->bank, job->address, value);
         if (!((job->address + 1) & 0x1FFF))
            job->bank++;
         break;

      case TO_VRAM:
         out(0x0002 | (job->address & 1), value);
         break;
   }
   job->address++;
}

static uint8_t give_byte(job_t *job)
{
   uint8_t value = 0;

   switch (job->to)
   {
      case TO_MEMORY:
         value = rd(job->address & 0xFFFF);
         break;

      case TO_BANKS:
         {
            const uint8_t *data = HuCPU.FastMap[job->bank];
            const uint32_t at   = job->address & 0x1FFF;

            value = data ? data[at]
               : HuCPU.ReadMap[job->bank]((job->bank << 13) | at);
            if (at == 0x1FFF)
               job->bank++;
         }
         break;

      case TO_VRAM:
         value = in(0x0002 | (job->address & 1));
         break;
   }

   job->address++;
   job->left--;
   return value;
}

/* The next bit of a command. Returns 0 when it is done, and the cycles for the
 * step otherwise. */
static int run_command(job_t *job)
{
   uint8_t bus;
   int n;

   if (job->phase == CD_IDLE)
      return 0;

   if (job->phase == CD_SELECT)
   {
      if (clear_bus())
         return 30;
      select_drive();
      job->phase = CD_COMMAND;
      return 30;
   }

   bus = in(0x1800);

   if (!(bus & BUS_BSY))
   {
      /* The drive was reset, or it is as it should be */
      if (job->phase != CD_RELEASE)
         job->status = 0xFF;
      job->phase = CD_IDLE;
      return 0;
   }
   /* The CPU does not stop for the next byte, when one was just taken. */
   if (!(bus & BUS_REQ))
      return SCSICD_DataLeft() ? 40 : until_event(40);

   switch (bus & BUS_PHASE)
   {
      case PHASE_CMD:
         out(0x1801, (job->pos < job->length) ? job->command[job->pos++] : 0);
         ack_byte();
         if (job->pos == job->length)
         {
            job->pos   = 0;
            job->phase = CD_DATA;
         }
         return 20;

      case PHASE_DATA:
         if (job->to == TO_ADPCM)
         {
            /* It takes them by itself, and stops after the last. */
            if (!(in(0x180B) & 3))
               out(0x180B, 2);
            return until_event(40);
         }
         if (job->to == TO_BUFFER)
         {
            take_byte(job, in(0x1801));
            ack_byte();
            return 40;
         }
         for (n = 0; n < STEP_BYTES; n++)
         {
            if ((in(0x1800) & (BUS_PHASE | BUS_REQ)) != (PHASE_DATA | BUS_REQ))
               break;
            take_byte(job, in(0x1808));
            pass(18);
         }
         return 10;

      case PHASE_STAT:
         if (job->to == TO_ADPCM)
            out(0x180B, 0);
         job->status = in(0x1801);
         ack_byte();
         job->phase  = CD_MESSAGE;
         return 40;
   }

   /* The message */
   in(0x1801);
   ack_byte();
   job->phase = CD_RELEASE;
   return 40;
}

/* The same for a command that interrupts may have to send. The drive is always
 * fast enough for it. */
static void command_now(const uint8_t *bytes, unsigned count)
{
   unsigned i, wait;

   for (wait = 0; wait < 64 && clear_bus(); wait++)
      pass(20);

   select_drive();

   for (i = 0; i < count; i++)
   {
      for (wait = 0; wait < 64; wait++)
      {
         if ((in(0x1800) & (BUS_PHASE | BUS_REQ)) == (PHASE_CMD | BUS_REQ))
            break;
         pass(20);
      }
      out(0x1801, bytes[i]);
      ack_byte();
   }
}

static void finish_now(void)
{
   unsigned wait;

   for (wait = 0; wait < 64 && clear_bus(); wait++)
      pass(20);
}

/* ADPCM */

static void adpcm_address(uint32_t address)
{
   out(0x1808, (uint8_t)address);
   out(0x1809, (uint8_t)(address >> 8));
}

static void adpcm_set_write(uint32_t address)
{
   adpcm_address(address);
   out(0x180D, 0x03);
   out(0x180D, 0x02);
   out(0x180D, 0x00);
}

static void adpcm_set_read(uint32_t address)
{
   adpcm_address(address);
   out(0x180D, 0x08);
   out(0x180D, 0x00);
}

static void adpcm_length(uint32_t length)
{
   adpcm_address(length);
   out(0x180D, 0x10);
   out(0x180D, 0x00);
}

static void adpcm_play(void)
{
   adpcm_set_read(rd16(PLAY_START));
   adpcm_length(rd16(PLAY_LENGTH));
   out(0x180E, rd(PLAY_RATE));
}

static void adpcm_stop(void)
{
   out(0x1802, in(0x1802) & ~(CD_IRQ_HALF | CD_IRQ_END | CD_ACK));
   out(0x180D, 0x00);
}

static void adpcm_reset(void)
{
   out(0x180D, 0x80);
   out(0x180D, 0x00);
   out(0x180B, 0x00);
   out(0x1802, 0x00);
   out(0x180E, 0x00);
   cplay.active = 0;
}

/* The next part for what is played from the disc */
static void cplay_read(void)
{
   uint8_t bytes[6];

   bytes[0]       = 0x08;
   bytes[1]       = (uint8_t)(cplay.record >> 16);
   bytes[2]       = (uint8_t)(cplay.record >> 8);
   bytes[3]       = (uint8_t)cplay.record;
   bytes[4]       = 16;
   bytes[5]       = 0;

   cplay.record  += 16;
   cplay.left    -= 16;
   cplay.reading  = 1;

   out(0x1802, CD_IRQ_END);
   command_now(bytes, 6);
   out(0x1802, CD_IRQ_END | CD_IRQ_DONE | CD_IRQ_DATA);
}

/* Interrupts */

static void run_colors(void)
{
   static const struct
   {
      uint16_t from, count, color;
   } parts[2] =
   {
      { 0x2220, 0x2222, 0x000 },
      { 0x2223, 0x2225, 0x100 }
   };

   unsigned i, part;
   const uint8_t cmd = rd(COLOR_CMD);

   if (!cmd)
      return;

   for (part = 0; part < 2; part++)
   {
      const uint32_t from  = rd16(parts[part].from);
      const unsigned bytes = (rd(parts[part].count) & 0x1F) * 32;

      out(0x0402, 0x00);
      out(0x0403, (uint8_t)(parts[part].color >> 8));

      for (i = 0; i < bytes; i++)
      {
         if (cmd & 1)
            wr((from + i) & 0xFFFF, in(0x0404 | (i & 1)));
         else
            out(0x0404 | (i & 1), rd((from + i) & 0xFFFF));
         pass(5);
      }
   }

   wr(COLOR_CMD, 0);
}

/* Returns 1 for RUN and SELECT, if that is to start over */
static int read_pads(void)
{
   unsigned i;
   int reset = 0;

   out(0x1000, 1);
   out(0x1000, 3);

   for (i = 0; i < 5; i++)
   {
      uint8_t now, before, changed;

      out(0x1000, 1);
      pass(20);
      now     = (uint8_t)(in(0x1000) << 4);
      out(0x1000, 0);
      pass(20);
      now    |= in(0x1000) & 0xF;
      now     = ~now;

      before  = rd(JOY + i);
      changed = now & ~before;
      wr(JOY_OLD + i, before);
      wr(JOY_TRG + i, changed);
      wr(JOY + i, now);
      pass(60);

      /* SELECT is the one that has to come last */
      if (now == 0x0C && changed == 0x04 && ((rd(JOY_RESET) >> i) & 1))
         reset = 1;
   }

   return reset;
}

/* What is no longer needed on the stack is left there. */
static void soft_reset(void)
{
   HuCPU.PC = rd16(SOFT_RESET);
}

static int irq1(void)
{
   const uint8_t user   = rd(IRQ_USER);
   const uint8_t status = in(0x0000);
   uint32_t hooks[2];
   unsigned count       = 0;
   int cycles           = 90;

   wr(VDC_STATUS, status);

   if (status & 0x20)
   {
      wr(IRQ_COUNT, rd(IRQ_COUNT) + 1);
      vdc(0x05, rd16(CR_LOW));

      if (!(user & 0x20))
      {
         vdc(0x07, rd16(SCROLL_X1));
         vdc(0x08, rd16(SCROLL_Y1));
         wr(RANDOM, rd(RANDOM) + 1);
         run_colors();
         if (rd(MAIN_SYNC) & 1)
            cycles += SysCardPSG_Run();
         if (read_pads())
         {
            soft_reset();
            return 40;
         }
      }

      if (user & 0x10)
         hooks[count++] = rd16(HOOK_VSYNC);
   }

   if (status & 0x04)
   {
      if (!(user & 0x80))
      {
         vdc(0x07, rd16(SCROLL_X2));
         vdc(0x08, rd16(SCROLL_Y2));
      }
      if (user & 0x40)
         hooks[count++] = rd16(HOOK_HSYNC);
   }

   /* They end with an RTS, which goes on with the next or with irq1_end(). */
   if (count)
   {
      push_address(HuCPU.PC - 1);
      if (count > 1)
         push_address(hooks[1] - 1);
      HuCPU.PC = hooks[0];
      HuCPU.A  = (hooks[0] == rd16(HOOK_HSYNC)) ? status & 0x04 : 0;
   }
   return cycles;
}

static int irq1_end(void)
{
   out(0x0000, rd(VDC_REG));
   return 12;
}

static int irq2(void)
{
   const uint8_t enabled = in(0x1802);
   const uint8_t irqs    = enabled & in(0x1803);

   if (irqs & CD_IRQ_END)
   {
      adpcm_stop();
      cplay.active = 0;
      if (rd(PLAY_AGAIN) & 0x80)
      {
         adpcm_play();
         out(0x1802, in(0x1802) | CD_IRQ_END);
         out(0x180D, 0x60);
      }
   }

   if (cplay.active)
   {
      if (cplay.reading && (irqs & CD_IRQ_DONE))
      {
         out(0x1802, CD_IRQ_END);
         out(0x180B, 0x00);
         finish_now();
         cplay.reading = 0;
         out(0x1802, CD_IRQ_END | ((cplay.left > 0) ? CD_IRQ_HALF : 0));
      }
      else if (cplay.reading && (irqs & CD_IRQ_DATA))
      {
         out(0x1802, CD_IRQ_END | CD_IRQ_DONE);
         out(0x180B, 0x02);
      }
      else if (!cplay.reading && (irqs & CD_IRQ_HALF))
         cplay_read();
   }
   else if (irqs & CD_IRQ_DONE)
   {
      /* What was played is over */
      out(0x1802, enabled & ~(CD_IRQ_DONE | CD_ACK));
      finish_now();
   }

   return 60;
}

static int irq_timer(void)
{
   out(0x1403, 0x01);

   /* Unless the driver goes by the other interrupt, or not at all */
   if (!rd(TIME_SYNC) && !(rd(MAIN_SYNC) & 1))
      return SysCardPSG_Run();
   return 20;
}

/* The CD. The record bases are those of the first data track, until the game
 * has others. */

static uint32_t base_record(unsigned base)
{
   const uint32_t at = REC_BASE + base * 3;

   return (rd(at) << 16) | (rd(at + 1) << 8) | rd(at + 2);
}

static void set_base(unsigned base, uint32_t record)
{
   const uint32_t at = REC_BASE + base * 3;

   wr(at, (uint8_t)(record >> 16));
   wr(at + 1, (uint8_t)(record >> 8));
   wr(at + 2, (uint8_t)record);
}

/* As told by _BH. It also gives back what it was as a record. */
static void set_bases(uint8_t kind, uint32_t record)
{
   if ((kind & 3) != 2)
      set_base(0, record);
   if ((kind & 3) != 1)
      set_base(1, record);
   wr(AL, (uint8_t)(record >> 16));
   wr(AH, (uint8_t)(record >> 8));
   wr(BL, (uint8_t)record);
}

static uint32_t msf_record(const uint8_t *msf)
{
   return (from_bcd(msf[0]) * 60 + from_bcd(msf[1])) * 75 + from_bcd(msf[2])
      - 150;
}

/* Where the data of a transfer goes, by _DH. Returns 0 if there is no such. */
static int destination(job_t *job, uint8_t mode)
{
   job->address  = rd16(BL);

   if (mode <= 1)
      job->to    = TO_MEMORY;
   else if (mode <= 6)
   {
      job->to      = TO_BANKS;
      job->bank    = rd(BL);
      job->address = 0;
   }
   else if (mode >= 0xFE)
   {
      job->to      = TO_VRAM;
      job->address = 0;
   }
   else
      return 0;

   return 1;
}

static void select_vram(const job_t *job, uint8_t reg)
{
   if (job->to == TO_VRAM)
   {
      vdc(reg, rd16(BL));
      vdc_select(0x02);
   }
}

static void send_read(job_t *job)
{
   const uint8_t to = job->to;

   command_read(job, base_record(job->base) + job->record, job->kept[0]);
   job->to          = to;
}

static int start_read(uint8_t kind)
{
   job_t *job;
   uint32_t bytes;
   const uint8_t mode = rd(DH);

   if (mode == 0 || mode == 0xFE)
      bytes           = rd16(AL);
   else
      bytes           = rd(AL) * SECTOR;

   job                = start_job(kind);
   if (!bytes || !destination(job, mode))
      return finish_job(job, 0x22) + 30;

   job->left          = bytes;
   job->kept[0]       = (uint8_t)((bytes + SECTOR - 1) / SECTOR);
   job->kept[1]       = rd(AL);
   job->kept[2]       = rd(AH);
   job->kept[3]       = mode;
   job->record        = (rd(CL) << 16) | (rd(CH) << 8) | rd(DL);
   job->jump          = rd16(BL);
   select_vram(job, 0x00);
   send_read(job);
   return 60;
}

/* After one that did not work, from the start. The other copy has a turn if
 * there is one. */
static int again_read(job_t *job)
{
   const uint8_t kind = job->kind;

   job->base         ^= 1;
   if (kind == JOB_READ || kind == JOB_EXEC)
   {
      destination(job, job->kept[3]);
      job->left       = (job->kept[3] == 0 || job->kept[3] == 0xFE)
         ? (uint32_t)(job->kept[1] | (job->kept[2] << 8))
         : (uint32_t)(job->kept[1] * SECTOR);
      select_vram(job, 0x00);
   }
   else
   {
      job->to         = TO_ADPCM;
      out(0x180B, 0x00);
      if (kind == JOB_CPLAY || !job->kept[3])
         adpcm_set_write(job->address);
   }

   send_read(job);
   job->step          = 0;
   return 60;
}

static void read_done(job_t *job)
{
   const uint32_t record = base_record(job->base) + job->record;

   wr(CL, (uint8_t)(record >> 16));
   wr(CH, (uint8_t)(record >> 8));
   wr(DL, (uint8_t)record);
   wr16(AL, 0);
   if (job->to == TO_MEMORY)
      wr(BH, (uint8_t)((job->address - 1) >> 8));
   job->X                = 1;
   job->Y                = 0xFF;
}

/* $D8 and $D9 take a position in the same way. */
static void command_position(job_t *job, uint8_t code, uint8_t mode,
      uint32_t from, uint8_t kind)
{
   command(job, code, 10);
   job->command[1]    = mode;
   job->command[9]    = kind & 0xC0;

   if (kind & 0xC0)
   {
      job->command[2] = rd(from);
      job->command[3] = rd(from + 1);
      job->command[4] = rd(from + 2);
   }
   else
   {
      job->command[3] = rd(from);
      job->command[4] = rd(from + 1);
      job->command[5] = rd(from + 2);
   }
}

static void command_end(job_t *job)
{
   const uint8_t kind = rd(DH);

   command_position(job, 0xD9, kind & 0x0F, CL, kind);

   /* Up to the end of the disc */
   if ((kind & 0xC0) == 0xC0)
   {
      memcpy(job->command + 2, job->kept, 3);
      job->command[9] = 0x40;
   }
}

static int start_play(uint8_t kind)
{
   const uint8_t from = rd(BH);
   job_t *job         = start_job(kind);

   if (from == 0xFF)
      return finish_job(job, 0);

   /* To go on from where it is, there is no position to tell. */
   job->step          = ((from & 0xC0) == 0xC0) ? 1 : 0;
   if (!job->step)
      command_position(job, 0xD8, 0, AL, from);
   return 60;
}

static int start_command(uint8_t kind)
{
   job_t *job = start_job(kind);

   switch (kind)
   {
      case JOB_STATUS:
         command(job, 0x00, 6);
         break;

      case JOB_PAUSE:
      case JOB_SUBQ:
         command(job, 0xDD, 10);
         job->command[1] = 10;
         break;

      case JOB_DINFO:
         command_dinfo(job, rd(AL), rd(AH));
         break;

      case JOB_CONTENTS:
         command_dinfo(job, 0, 0);
         break;

      case JOB_RESET:
         out(0x1804, 0x02);
         pass(200);
         out(0x1804, 0x00);
         job->cycles = 4000;
         break;
   }

   return 60;
}

static int start_base(void)
{
   uint32_t record;
   uint8_t position[3];
   const uint8_t kind = rd(BH);
   job_t *job;

   position[0] = rd(AL);
   position[1] = rd(AH);
   position[2] = rd(BL);

   job          = start_job(JOB_BASE);
   job->kept[0] = kind;

   if (kind & 0x80)
   {
      command_dinfo(job, 2, position[0]);
      return 60;
   }

   record = (kind & 0x40) ? msf_record(position)
      : (uint32_t)((position[0] << 16) | (position[1] << 8) | position[2]);

   set_bases(kind, record);
   finish_job(job, 0);
   return 70;
}

static int start_adpcm_load(void)
{
   job_t *job    = start_job(JOB_ADPCM_LOAD);

   job->kept[0]  = rd(AL);
   job->kept[3]  = rd(DH);
   job->record   = (rd(CL) << 16) | (rd(CH) << 8) | rd(DL);
   job->address  = rd16(BL);

   if (!job->kept[0])
      return finish_job(job, 0x22);

   if (!job->kept[3])
      adpcm_set_write(job->address);
   send_read(job);
   job->to       = TO_ADPCM;
   return 100;
}

static int start_cplay(void)
{
   job_t *job    = start_job(JOB_CPLAY);

   adpcm_reset();
   out(0x180E, rd(DH));
   adpcm_set_write(0);

   cplay.left    = rd(AL) | (rd(AH) << 8) | (rd(BL) << 16);
   job->kept[0]  = 32;
   job->record   = (rd(CL) << 16) | (rd(CH) << 8) | rd(DL);
   if (!cplay.left)
      return finish_job(job, 0x22);

   send_read(job);
   job->to       = TO_ADPCM;
   return 100;
}

/* Two that no manual has: data from the disc for ADPCM, while the program goes
 * on. It calls the second one again and again, which does what can be done
 * right away. All that this goes by is in RAM. */

enum { LOAD_IDLE, LOAD_SELECT, LOAD_COMMAND, LOAD_READY, LOAD_DATA };

/* AX: how many records, BX: where to, CX and DL: the first one */
static void start_load(void)
{
   const uint32_t record = base_record(0)
      + ((rd(CL) << 16) | (rd(CH) << 8) | rd(DL));

   wr(CL, (uint8_t)(record >> 16));
   wr(CH, (uint8_t)(record >> 8));
   wr(DL, (uint8_t)record);
   wr(LOAD_FROM, (uint8_t)(record >> 16));
   wr(LOAD_FROM + 1, (uint8_t)(record >> 8));
   wr(LOAD_FROM + 2, (uint8_t)record);
   wr(LOAD_COUNT, rd(AL));
   wr16(LOAD_TO, rd16(BL));
   wr(LOAD_POS, 0);
   wr(LOAD_STEP, LOAD_SELECT);
   ret_a(LOAD_SELECT);
   set_carry(0);
}

/* A is 0 while there is nothing to do. The carry comes with the end, and then
 * A has what the drive said about it. */
static void go_on_with_load(void)
{
   unsigned wait;
   uint8_t bus;
   const uint8_t pos = rd(LOAD_POS);

   set_carry(0);
   HuCPU.X = 0;
   HuCPU.Y = 0;

   switch (rd(LOAD_STEP))
   {
      case LOAD_SELECT:
         /* It never gets any further if the drive is still busy. */
         if (in(0x1800) & BUS_BSY)
            out(0x1801, 0x81);
         else
         {
            select_drive();
            wr(LOAD_STEP, LOAD_COMMAND);
         }
         ret_a(rd(LOAD_STEP));
         return;

      case LOAD_COMMAND:
         bus = in(0x1800) & (BUS_PHASE | BUS_REQ);
         wr(LOAD_BUS, bus);

         switch (bus)
         {
            case PHASE_CMD | BUS_REQ:
               out(0x1801, (pos == 0) ? 0x08 : (pos < 5)
                     ? rd(LOAD_FROM + pos - 1) : 0x00);
               ack_byte();
               wr(LOAD_POS, pos + 1);
               HuCPU.X = pos;
               ret_a(BUS_BSY);
               return;

            case PHASE_DATA | BUS_REQ:
               wr(LOAD_STEP, LOAD_READY);
               ret_a(LOAD_READY);
               return;

            case PHASE_STAT | BUS_REQ:
               wr(LOAD_STEP, LOAD_DATA);
               ret_a(LOAD_DATA);
               return;
         }
         ret_a(bus);
         return;

      case LOAD_READY:
         adpcm_set_write(rd16(LOAD_TO));
         out(0x180B, 0x02);
         wr(LOAD_STEP, LOAD_DATA);
         ret_a(LOAD_DATA);
         return;

      case LOAD_DATA:
         bus = in(0x1800) & (BUS_PHASE | BUS_REQ);
         wr(LOAD_BUS, bus);
         ret_a(bus);

         if (bus == (PHASE_STAT | BUS_REQ))
         {
            const uint8_t status = in(0x1801);

            out(0x180B, 0x00);
            ack_byte();
            for (wait = 0; wait < 64 && clear_bus(); wait++)
               pass(20);
            wr(LOAD_BUS, 0);
            wr(LOAD_BUS + 1, status);
            wr(LOAD_STEP, LOAD_IDLE);
            ret_a(status);
            set_carry(1);
         }
         return;
   }

   ret_a(0);
}

static int start_boot(void);

/* All of a program that the first record of the disc tells about */

static uint32_t boot_field(unsigned at)
{
   return rd(0x2800 + at);
}

enum
{
   BOOT_READY, BOOT_TRACKS, BOOT_TRACK, BOOT_BLOCK, BOOT_LOAD, BOOT_SLEEP,
   BOOT_COLORS, BOOT_MAP, BOOT_TILES, BOOT_SOUND,
   BOOT_END, BOOT_SCREEN, BOOT_PLAYER, BOOT_SEARCH, BOOT_POSITION
};

/* What it can ask for to see and hear until the program is loaded */
#define OPEN_PICTURE 0x01
#define OPEN_SOUND   0x02
#define OPEN_DARK    0x20       /* The picture does not show yet, */
#define OPEN_SILENT  0x40       /* and the sound does not play. */
#define OPEN_AGAIN   0x80
#define OPEN_COLORS  0x3000     /* They get there first */

/* Where they are is in 3 bytes at "at". */
static void boot_read(job_t *job, unsigned at, unsigned skip, uint8_t count,
      uint8_t to)
{
   command_read(job, job->record + ((boot_field(at) << 16)
            | (boot_field(at + 1) << 8) | boot_field(at + 2)) + skip, count);
   job->to   = to;
   job->left = count * SECTOR;
}

static void boot_to_vram(job_t *job, uint32_t address)
{
   job->address = 0;
   vdc(0x00, address);
   vdc_select(0x02);
}

static void boot_program(job_t *job)
{
   job->jump    = boot_field(6) | (boot_field(7) << 8);
   job->address = boot_field(4) | (boot_field(5) << 8);
   job->step    = BOOT_LOAD;
   boot_read(job, 0, 0, (uint8_t)boot_field(3), TO_MEMORY);
}

static void boot_sound(job_t *job)
{
   if ((boot_field(13) & OPEN_SOUND) && boot_field(23))
   {
      job->step = BOOT_SOUND;
      adpcm_set_write(0);
      boot_read(job, 20, 0, (uint8_t)boot_field(23), TO_ADPCM);
   }
   else
      boot_program(job);
}

/* For a disc without a program: it plays the tracks. Its variables are in RAM,
 * where they are part of the state. */

#define PLAYER_STATE  0x3000
#define PLAYER_TRACK  0x3001    /* As a number, and so are the next two */
#define PLAYER_FIRST  0x3002
#define PLAYER_LAST   0x3003
#define PLAYER_END    0x3004    /* The last frame, as BCD */
#define PLAYER_PADS   0x3007
#define PLAYER_ASKED  0x3008    /* When it asked for the position */
#define PLAYER_MIN    0x3009
#define PLAYER_SEC    0x300A
#define PLAYER_SHOWN  0x3010    /* What the digits and the word show */

#define PLAYER_TILES  0x100
#define PLAYER_EVERY  8         /* Frames from one position to the next */

#define PAD_I         0x01
#define PAD_II        0x02
#define PAD_RUN       0x08
#define PAD_RIGHT     0x20
#define PAD_LEFT      0x80

enum
{
   PLAYER_STOPPED,
   PLAYER_PLAYING,
   PLAYER_PAUSED
};

/* Each character has the 4 tiles of its place for itself. */
static void player_text(unsigned column, unsigned row, const char *text)
{
   for (; *text; text++, column++)
   {
      unsigned i, half;
      uint16_t lines[16];
      const uint32_t tile = PLAYER_TILES + (row * 16 + column) * 4;
      const char c        = *text;
      const uint32_t code = (c >= '0' && c <= '9') ? 0x824FU + (c - '0')
         : (c >= 'A' && c <= 'Z') ? 0x8260U + (c - 'A')
         : (c == ':') ? 0x8146U : (c == '/') ? 0x815EU
         : (c == '>') ? 0x81A8U : (c == '<') ? 0x81A9U : 0x8140U;

      SysCard_Glyph(code, 0, lines);
      vdc(0x00, tile * 16);
      vdc_select(0x02);
      for (i = 0; i < 64; i++)
      {
         /* The left half and the right one of the upper lines, and then of the
          * others. Only the first bit of a pixel is set. */
         const unsigned line = lines[(i >> 5) * 8 + (i & 7)];

         half = (i >> 4) & 1;
         out(0x0002, (i & 8) ? 0 : (uint8_t)(half ? line : line >> 8));
         out(0x0003, 0);
      }
   }
}

static void player_show(void)
{
   static const char words[3][6]   = { "STOP ", "PLAY ", "PAUSE" };
   static const uint8_t columns[6] = { 8, 9, 8, 9, 11, 12 };
   unsigned i;
   const uint8_t state             = rd(PLAYER_STATE);
   uint8_t values[3];

   values[0] = to_bcd(rd(PLAYER_TRACK));
   values[1] = rd(PLAYER_MIN);
   values[2] = rd(PLAYER_SEC);

   for (i = 0; i < 6; i++)
   {
      char text[2];

      text[0] = '0' + ((i & 1) ? values[i / 2] & 0xF : values[i / 2] >> 4);
      text[1] = 0;
      if (rd(PLAYER_SHOWN + i) != (uint8_t)text[0])
      {
         wr(PLAYER_SHOWN + i, (uint8_t)text[0]);
         player_text(columns[i], (i < 2) ? 3 : 5, text);
      }
   }

   if (rd(PLAYER_SHOWN + 6) != state + 1)
   {
      wr(PLAYER_SHOWN + 6, state + 1);
      player_text(8, 7, words[(state < 3) ? state : 0]);
   }
}

/* A row of the map with each, and then a text. Returns 0 after the last. */
static int player_screen(unsigned part)
{
   static const struct
   {
      uint8_t column, row;
      char text[15];
   } texts[] =
   {
      { 3,  1, "CD PLAYER" },
      { 2,  3, "TRACK" },
      { 2,  5, "TIME" },
      { 10, 5, ":" },
      { 1,  9, "RUN PLAY/PAUSE" },
      { 1, 11, "II  STOP" },
      { 1, 13, "<>  TRACK" }
   };
   enum { ROWS = 30, TEXTS = sizeof(texts) / sizeof(texts[0]) };

   if (part < ROWS)
   {
      unsigned x;

      vdc(0x00, part * 32);
      vdc_select(0x02);
      for (x = 0; x < 32; x++)
      {
         const uint32_t tile = PLAYER_TILES + ((part / 2) * 16 + x / 2) * 4
            + (part & 1) * 2 + (x & 1);
         out(0x0002, (uint8_t)tile);
         out(0x0003, (uint8_t)(tile >> 8));
      }
   }
   else if (part < ROWS + TEXTS)
   {
      part -= ROWS;
      player_text(texts[part].column, texts[part].row, texts[part].text);
   }
   else if (part == ROWS + TEXTS)
   {
      char last[4];
      const uint8_t tracks = to_bcd(rd(PLAYER_LAST));

      last[0] = '/';
      last[1] = '0' + (tracks >> 4);
      last[2] = '0' + (tracks & 0xF);
      last[3] = 0;
      player_text(10, 3, last);
      player_show();
   }
   else
   {
      out(0x0402, 0);
      out(0x0403, 0);
      out(0x0404, 0x02);
      out(0x0405, 0x00);
      out(0x0404, 0xFF);
      out(0x0405, 0x01);
      return 0;
   }

   return 1;
}

static void player_track(job_t *job, uint8_t track)
{
   wr(PLAYER_STATE, PLAYER_PLAYING);
   wr(PLAYER_TRACK, track);
   wr(PLAYER_MIN, 0);
   wr(PLAYER_SEC, 0);
   command(job, 0xD8, 10);
   job->command[2] = to_bcd(track);
   job->command[9] = 0x80;
   job->step       = BOOT_SEARCH;
}

/* Up to the end of the disc, from where it is */
static void player_go_on(job_t *job)
{
   unsigned i;

   wr(PLAYER_STATE, PLAYER_PLAYING);
   command(job, 0xD9, 10);
   job->command[1]     = 3;
   job->command[9]     = 0x40;
   for (i = 0; i < 3; i++)
      job->command[2 + i] = rd(PLAYER_END + i);
   job->step           = BOOT_PLAYER;
}

static void player_wait(job_t *job, uint8_t state)
{
   wr(PLAYER_STATE, state);
   command(job, 0xDA, 10);
   job->step = BOOT_PLAYER;
}

static void player_start(job_t *job)
{
   uint8_t m, s, f;

   LBA_to_AMSF(msf_record(job->buffer) - 1, &m, &s, &f);
   wr(PLAYER_END, to_bcd(m));
   wr(PLAYER_END + 1, to_bcd(s));
   wr(PLAYER_END + 2, to_bcd(f));
   wr(PLAYER_STATE, PLAYER_STOPPED);
   wr(PLAYER_TRACK, rd(PLAYER_FIRST));
   wr(PLAYER_MIN, 0);
   wr(PLAYER_SEC, 0);
   wr(PLAYER_PADS, 0xFF);
   job->kept[2] = 0;
   job->step    = BOOT_SCREEN;
}

/* Returns 0 if there is nothing to do. */
static int player_pads(job_t *job)
{
   const uint8_t pads  = rd(JOY);
   const uint8_t hit   = pads & ~rd(PLAYER_PADS);
   const uint8_t state = rd(PLAYER_STATE);
   uint8_t track       = rd(PLAYER_TRACK);

   wr(PLAYER_PADS, pads);

   /* With SELECT, RUN is a reset. */
   if ((hit & (PAD_RUN | PAD_I)) && !(pads & 0x04))
   {
      if (state == PLAYER_PLAYING)
         player_wait(job, PLAYER_PAUSED);
      else if (state == PLAYER_PAUSED)
         player_go_on(job);
      else
         player_track(job, track);
   }
   else if ((hit & PAD_II) && state != PLAYER_STOPPED)
   {
      wr(PLAYER_MIN, 0);
      wr(PLAYER_SEC, 0);
      player_wait(job, PLAYER_STOPPED);
   }
   else if (hit & (PAD_LEFT | PAD_RIGHT))
   {
      /* Back to the start of this one first, if it is not there */
      if (hit & PAD_RIGHT)
         track += (track < rd(PLAYER_LAST));
      else if (!rd(PLAYER_MIN) && rd(PLAYER_SEC) < 2)
         track -= (track > rd(PLAYER_FIRST));

      if (state != PLAYER_STOPPED)
         player_track(job, track);
      else
         wr(PLAYER_TRACK, track);
   }
   else
      return 0;

   player_show();
   return 1;
}

static void player_position(job_t *job)
{
   if (rd(PLAYER_STATE) == PLAYER_PLAYING)
   {
      if (job->buffer[0] == 3)
      {
         wr(PLAYER_STATE, PLAYER_STOPPED);
         wr(PLAYER_TRACK, rd(PLAYER_FIRST));
         wr(PLAYER_MIN, 0);
         wr(PLAYER_SEC, 0);
      }
      else
      {
         wr(PLAYER_TRACK, (uint8_t)from_bcd(job->buffer[2]));
         wr(PLAYER_MIN, job->buffer[4]);
         wr(PLAYER_SEC, job->buffer[5]);
      }
      player_show();
   }
   job->step = BOOT_PLAYER;
}

static int boot_step(job_t *job)
{
   unsigned i;
   static const char id[] = "PC Engine CD-ROM SYSTEM";

   /* Without a disc for it, or with one that was just put in, it waits. */
   if (job->status && job->step >= BOOT_PLAYER)
      return start_boot();
   if (job->status && job->step != BOOT_SLEEP)
   {
      job->step    = BOOT_SLEEP;
      job->cycles  = 1000000;
   }

   switch (job->step)
   {
      case BOOT_READY:
         job->step    = BOOT_TRACKS;
         command_dinfo(job, 0, 0);
         break;

      case BOOT_TRACKS:
         job->step    = BOOT_TRACK;
         job->kept[0] = (uint8_t)from_bcd(job->buffer[0]);
         job->kept[1] = (uint8_t)from_bcd(job->buffer[1]);
         wr(PLAYER_FIRST, job->kept[0]);
         wr(PLAYER_LAST, job->kept[1]);
         command_dinfo(job, 2, job->buffer[0]);
         break;

      case BOOT_TRACK:
         if (job->buffer[3] & 0x04)
         {
            job->step    = BOOT_BLOCK;
            job->record  = msf_record(job->buffer);
            set_base(0, job->record);
            set_base(1, job->record);
            command_read(job, job->record + 1, 1);
            job->to      = TO_MEMORY;
            job->address = 0x2800;
            job->left    = SECTOR;
         }
         else if (job->kept[0] < job->kept[1])
            command_dinfo(job, 2, to_bcd(++job->kept[0]));
         else
         {
            job->step    = BOOT_END;
            command_dinfo(job, 1, 0);
         }
         break;

      case BOOT_BLOCK:
         for (i = 0; i < sizeof(id) - 1; i++)
         {
            if (boot_field(0x20 + i) != (uint8_t)id[i])
            {
               job->step    = BOOT_END;
               command_dinfo(job, 1, 0);
               return 60;
            }
         }

         for (i = 0; i < 5; i++)
            HuCPU.MPR[2 + i] = (uint8_t)(rom[0x1FF5] + boot_field(8 + i));
         HuC6280_FlushMPRCache();

         if (boot_field(13) & OPEN_PICTURE)
         {
            job->step    = BOOT_COLORS;
            job->address = OPEN_COLORS;
            wr(CR_LOW, 0x08);
            boot_read(job, 14, 0, 1, TO_MEMORY);
            job->left    = 512;
         }
         else
            boot_sound(job);
         break;

      case BOOT_COLORS:
         out(0x0402, 0);
         out(0x0403, 0);
         for (i = 0; i < 512; i++)
            out(0x0404 | (i & 1), rd(OPEN_COLORS + i));
         /* Those for sprites start with the second half of the others, and the
          * rest is black. */
         for (i = 256; i < 768; i++)
            out(0x0404 | (i & 1), (i < 512) ? rd(OPEN_COLORS + i) : 0);
         for (i = 0; i < 512; i++)
            wr(OPEN_COLORS + i, 0);
         job->step    = BOOT_MAP;
         boot_to_vram(job, 0);
         boot_read(job, 14, 1, 1, TO_VRAM);
         break;

      case BOOT_MAP:
         job->step    = BOOT_TILES;
         if (boot_field(17))
         {
            boot_to_vram(job, boot_field(18) | (boot_field(19) << 8));
            boot_read(job, 14, 2, (uint8_t)boot_field(17), TO_VRAM);
         }
         break;

      case BOOT_TILES:
         if (!(boot_field(13) & OPEN_DARK))
            wr(CR_LOW, 0x88);
         boot_sound(job);
         break;

      case BOOT_SOUND:
         if (!(boot_field(13) & OPEN_SILENT))
         {
            wr(PLAY_AGAIN, boot_field(13) & OPEN_AGAIN);
            wr16(PLAY_LENGTH, boot_field(23) * SECTOR);
            wr16(PLAY_START, 0);
            wr(PLAY_RATE, boot_field(24) & 0xF);
            adpcm_play();
            out(0x1802, CD_IRQ_END);
            out(0x180D, 0x60);
         }
         boot_program(job);
         break;

      case BOOT_LOAD:
         job_count    = 0;
         for (i = 0; i < SECTOR; i++)
         {
            /* Unless that is where it goes itself */
            const uint32_t at = 0x2800 + i;
            if (at < (boot_field(4) | (boot_field(5) << 8)))
               wr(at, 0);
         }
         HuCPU.PC     = job->jump;
         HuCPU.S      = 0xFF;
         HuCPU.X      = 0xFF;
         HuCPU.Y      = 0xFF;
         HuCPU.P      = 0;
         ret_a(0);
         break;

      case BOOT_END:
         player_start(job);
         break;

      case BOOT_SCREEN:
         if (!player_screen(job->kept[2]++))
            job->step = BOOT_PLAYER;
         break;

      case BOOT_PLAYER:
         if (player_pads(job))
            break;
         if ((uint8_t)(rd(IRQ_COUNT) - rd(PLAYER_ASKED)) < PLAYER_EVERY)
            return until_event(40);
         wr(PLAYER_ASKED, rd(IRQ_COUNT));
         job->step    = BOOT_POSITION;
         command(job, 0xDD, 10);
         break;

      case BOOT_SEARCH:
         wr(PLAYER_ASKED, rd(IRQ_COUNT));
         player_go_on(job);
         break;

      case BOOT_POSITION:
         player_position(job);
         break;

      case BOOT_SLEEP:
         if (job->cycles)
         {
            job->cycles = (job->cycles > 100) ? job->cycles - 100 : 0;
            return 100;
         }
         job->step    = BOOT_READY;
         command(job, 0x00, 6);
         break;
   }

   job->status = 0;
   return 60;
}

/* When there is no command under way. "status" is that of the last. */
static int next_step(job_t *job)
{
   unsigned i;

   if (job->kind == JOB_BOOT)
      return boot_step(job);

   /* What it says is wrong comes with another command, and is known in step
    * 100. */
   if (job->step == 100)
   {
      const uint8_t error = job->buffer[12] ? job->buffer[12] : 0x04;

      job->status = 0;
      if (job->kind >= JOB_READ && job->kind <= JOB_CPLAY
            && ++job->tries < TRIES)
         return again_read(job);
      /* The first command after the disc was changed */
      if (     job->kind != JOB_SEEK && ++job->tries < 2
            && job->buffer[2] == 0x06)
      {
         const uint8_t tries = job->tries;

         job_count--;
         if (job->kind == JOB_BASE)
            start_base();
         else if (job->kind == JOB_PLAY || job->kind == JOB_SEARCH)
            start_play(job->kind);
         else
            start_command(job->kind);
         job->tries          = tries;
         return 60;
      }
      return finish_job(job, error);
   }
   if (job->status && job->kind != JOB_PAUSE)
   {
      job->status = 0;
      command(job, 0x03, 6);
      job->command[4] = 18;
      job->step       = 100;
      return 60;
   }

   switch (job->kind)
   {
      case JOB_RESET:
         if (job->cycles > 100)
         {
            job->cycles -= 100;
            return 100;
         }
         break;

      case JOB_BASE:
         {
            const uint32_t record = msf_record(job->buffer);

            set_bases(job->kept[0], record);
         }
         break;

      case JOB_READ:
         read_done(job);
         break;

      case JOB_EXEC:
         read_done(job);
         finish_job(job, 0);
         HuCPU.S += 2;
         HuCPU.PC = job->jump;
         return 20;

      case JOB_ADPCM_LOAD:
         read_done(job);
         break;

      case JOB_CPLAY:
         read_done(job);
         cplay.record  = base_record(job->base) + job->record + job->kept[0];
         cplay.left   -= job->kept[0];
         cplay.active  = 1;
         cplay.reading = 0;
         wr(PLAY_AGAIN, 0);
         adpcm_length(0xFFFF);
         out(0x1802, CD_IRQ_END | ((cplay.left > 0) ? CD_IRQ_HALF : 0));
         out(0x180D, 0x60);
         break;

      case JOB_PLAY:
         if (job->step == 0)
            job->step = 1;
         if (job->step == 1)
         {
            /* The end of the disc is only known to the drive. */
            if ((rd(DH) & 0xC0) == 0xC0)
            {
               job->step = 2;
               command_dinfo(job, 1, 0);
               return 60;
            }
            job->step = 3;
            command_end(job);
            return 60;
         }
         if (job->step == 2)
         {
            /* The frame before, which is what counts */
            uint8_t m, s, f;

            LBA_to_AMSF(msf_record(job->buffer) - 1, &m, &s, &f);
            job->kept[0] = to_bcd(m);
            job->kept[1] = to_bcd(s);
            job->kept[2] = to_bcd(f);
            job->step    = 3;
            command_end(job);
            return 60;
         }
         break;

      case JOB_PAUSE:
         if (job->step == 0 && !job->status && !job->buffer[0])
         {
            job->step = 1;
            command(job, 0xDA, 10);
            return 60;
         }
         job->status = 0;
         break;

      case JOB_SUBQ:
         {
            const uint32_t to = rd16(BL);
            for (i = 0; i < 10; i++)
               wr((to + i) & 0xFFFF, job->buffer[i]);
            wr16(AL, 0);
            wr16(BL, to + 10);
         }
         break;

      case JOB_DINFO:
         {
            const uint32_t to = rd16(BL);
            for (i = 0; i < job->pos; i++)
               wr((to + i) & 0xFFFF, job->buffer[i]);
         }
         break;

      case JOB_CONTENTS:
         if (job->step == 0)
         {
            wr(AL, job->buffer[0]);
            wr(AH, job->buffer[1]);
            job->step = 1;
            command_dinfo(job, 1, 0);
            return 60;
         }
         for (i = 0; i < 3; i++)
            wr(CD_BUFFER + i, job->buffer[i]);
         wr16(BL, CD_BUFFER);
         break;
   }

   /* There is a carry without an error as well. */
   finish_job(job, 0);
   if (job->kind == JOB_BASE || (job->kind >= JOB_READ
            && job->kind != JOB_CPLAY))
      set_carry(1);
   return 20;
}

static int cd_job(job_t *job)
{
   const int cycles = run_command(job);

   if (cycles)
   {
      /* For what is played with an interrupt at its end, or over and over, the
       * answer only comes then. */
      if (     job->kind == JOB_PLAY && job->phase == CD_DATA
            && job->command[0] == 0xD9
            && (job->command[1] == 1 || job->command[1] == 2))
      {
         if (job->command[1] == 2)
            out(0x1802, in(0x1802) | CD_IRQ_DONE);
         finish_job(job, 0);
      }
      return cycles;
   }

   return next_step(job);
}

static int run_job(void)
{
   job_t *job = top_job();

   if (!job)
   {
      HuCPU.PC += 2;
      return 20;
   }

   /* Again with the next call */
   HuCPU.PC = ROM_WAIT;

   switch (job->kind)
   {
      case JOB_DELAY:
         {
            const int cycles = (job->cycles < 64) ? (int)job->cycles : 64;

            job->cycles     -= cycles;
            if (!job->cycles)
            {
               finish_job(job, 0);
               HuCPU.A = job->A;
               HuCPU.P = (HuCPU.P & ~(N_FLAG | Z_FLAG | C_FLAG))
                  | (job->carry & (N_FLAG | Z_FLAG | C_FLAG));
            }
            return cycles ? cycles : 1;
         }

      case JOB_CLEAR:
         {
            /* As long as the original takes, with what the writes do */
            enum { WORDS = 4, CYCLES = WORDS * 36 };
            const uint32_t from = HuCPU.timestamp;
            int32_t cycles;
            unsigned i;

            vdc(0x00, job->address);
            vdc_select(0x02);
            for (i = 0; i < WORDS && job->left; i++, job->left--)
            {
               out(0x0002, 0);
               out(0x0003, 0);
               job->address++;
            }
            vdc_select(rd(VDC_REG));

            if (!job->left)
            {
               finish_job(job, 0);
               ret_a(HuCPU.MPR[6]);
               set_carry(0);
            }
            cycles = CYCLES - (int32_t)((HuCPU.timestamp - from)
                  * HuCPU.overclock_rate / HuCPU.cycle_cost);
            return (cycles > 0) ? (int)cycles : 1;
         }

      case JOB_VSYNC:
         {
            const uint8_t count = rd(IRQ_COUNT);

            if (count == job->A)
               return until_event(12);
            finish_job(job, 0);
            ret_a(count);
            HuCPU.P |= job->carry;
            return 20;
         }

      case JOB_ADPCM_READ:
      case JOB_ADPCM_WRITE:
         {
            int n;
            for (n = 0; n < STEP_BYTES && job->left; n++)
            {
               if (job->kind == JOB_ADPCM_READ)
               {
                  const uint8_t value = in(0x180A);
                  if (job->step < 2)
                  {
                     /* The first two are from before */
                     job->step++;
                     job->tries = value;
                  }
                  else
                     take_byte(job, value);
               }
               else
                  out(0x180A, give_byte(job));
               pass(74);
            }
            if (job->left)
               return 10;
            wr16(AL, 0);
            if (job->to == TO_MEMORY)
               wr16(BL, job->address);
            return finish_job(job, 0);
         }
   }

   return cd_job(job);
}

static int start_adpcm_copy(uint8_t kind)
{
   job_t *job   = start_job(kind);

   job->left    = rd16(AL);
   if (kind == JOB_ADPCM_READ)
      adpcm_set_read(rd16(CL));
   else
      adpcm_set_write(rd16(CL));

   if (!job->left || !destination(job, rd(DH)))
      return finish_job(job, 0x22);

   select_vram(job, (kind == JOB_ADPCM_READ) ? 0x00 : 0x01);
   job->X       = rd(CL);
   job->Y       = rd(CH);
   return 60;
}

/* Backup RAM. Files are one after the other, each with its size, a checksum, a
 * name of 12 bytes and its data. A size of 0 is behind the last. The header has
 * the end of the memory and that of the files, as they are at $8000. */

#define BM_BANK   0xF7
#define BM_FIRST  0x10
#define BM_HEADER 16

static uint8_t bm_rd(uint32_t at)
{
   return HuCPU.ReadMap[BM_BANK]((BM_BANK << 13) | (at & 0x1FFF));
}

static void bm_wr(uint32_t at, uint8_t value)
{
   HuCPU.WriteMap[BM_BANK]((BM_BANK << 13) | (at & 0x1FFF), value);
}

static uint32_t bm_rd16(uint32_t at)
{
   return bm_rd(at) | (bm_rd(at + 1) << 8);
}

static void bm_wr16(uint32_t at, uint32_t value)
{
   bm_wr(at, (uint8_t)value);
   bm_wr(at + 1, (uint8_t)(value >> 8));
}

static uint32_t bm_end(void)
{
   return bm_rd16(4) & 0x1FFF;
}

static uint32_t bm_next(void)
{
   return bm_rd16(6) & 0x1FFF;
}

/* Of a file, or 0. What cannot be right counts as the end. */
static uint32_t bm_size(uint32_t at)
{
   const uint32_t size = bm_rd16(at);

   return (size < BM_HEADER || at + size > bm_end()) ? 0 : size;
}

static uint32_t bm_find(uint32_t name)
{
   uint32_t at, size;

   for (at = BM_FIRST; (size = bm_size(at)); at += size)
   {
      unsigned i;
      for (i = 0; i < 12; i++)
         if (bm_rd(at + 4 + i) != rd((name + i) & 0xFFFF))
            break;
      if (i == 12)
         return at;
   }
   return 0;
}

/* That of all of it, with the one that is there, is 0. */
static uint32_t bm_sum(uint32_t at, uint32_t size)
{
   uint32_t i, sum = 0;

   for (i = 4; i < size; i++)
      sum += bm_rd(at + i);
   return (0 - sum) & 0xFFFF;
}

static void bm_remove(uint32_t at)
{
   const uint32_t size = bm_size(at);
   const uint32_t end  = bm_next();

   for (; at + size < end; at++)
      bm_wr(at, bm_rd(at + size));
   bm_wr16(at, 0);
   bm_wr16(6, 0x8000 + at);
}

static uint8_t bm_write(void)
{
   uint32_t i, size, at;
   const uint32_t name  = rd16(AL);
   const uint32_t from  = rd16(BL);
   const uint32_t count = rd16(CL);
   uint32_t space       = bm_end() - bm_next();
   const uint32_t old   = bm_find(name);

   if (old)
      space            += bm_size(old);
   size                 = count + BM_HEADER;
   if (size + 2 > space)
      return 1;
   if (old)
      bm_remove(old);

   at                   = bm_next();
   for (i = 0; i < 12; i++)
      bm_wr(at + 4 + i, rd((name + i) & 0xFFFF));
   for (i = 0; i < count; i++)
      bm_wr(at + BM_HEADER + i, rd((from + i) & 0xFFFF));
   bm_wr16(at, size);
   bm_wr16(at + 2, bm_sum(at, size));
   bm_wr16(at + size, 0);
   bm_wr16(6, 0x8000 + at + size);
   return 0;
}

static uint8_t bm_read(void)
{
   uint32_t i, size, from, count;
   const uint32_t to = rd16(BL);
   const uint32_t at = bm_find(rd16(AL));

   if (!at)
      return 1;
   size              = bm_size(at);
   if (bm_sum(at, size) != bm_rd16(at + 2))
      return 2;

   from              = BM_HEADER + rd16(DL);
   count             = rd16(CL);
   for (i = 0; i < count && from + i < size; i++)
      wr((to + i) & 0xFFFF, bm_rd(at + from + i));
   return 0;
}

static uint8_t bm_files(void)
{
   uint32_t i, at, size;
   unsigned number   = rd(AL);
   const uint32_t to = rd16(BL);

   if (!number)
      return 1;
   for (at = BM_FIRST; (size = bm_size(at)); at += size)
      if (!--number)
         break;
   wr(AL, (uint8_t)number);
   if (!size)
      return 1;

   for (i = 0; i < 12; i++)
      wr((to + i) & 0xFFFF, bm_rd(at + 4 + i));
   wr((to + 12) & 0xFFFF, (uint8_t)(size - BM_HEADER));
   wr((to + 13) & 0xFFFF, (uint8_t)((size - BM_HEADER) >> 8));
   return 0;
}

static uint8_t bm_format(void)
{
   static const char password[] = "!BM FORMAT!";
   unsigned i;
   const uint32_t from          = rd16(AL);

   for (i = 0; i < sizeof(password) - 1; i++)
      if (rd((from + i) & 0xFFFF) != (uint8_t)password[i])
         return 1;

   bm_wr(0, 'H');
   bm_wr(1, 'U');
   bm_wr(2, 'B');
   bm_wr(3, 'M');
   bm_wr16(4, 0x8800);
   bm_wr16(6, 0x8000 + BM_FIRST);
   for (i = 8; i < 2048; i++)
      bm_wr(i, 0);
   return 0;
}

static int backup(unsigned fn)
{
   uint8_t error;

   out(0x1807, 0x80);

   if (fn == 24)
      error = bm_format();
   else if (     bm_rd(0) != 'H' || bm_rd(1) != 'U'
              || bm_rd(2) != 'B' || bm_rd(3) != 'M')
      error = 0xFF;
   else switch (fn)
   {
      case 25: /* BM_FREE */
         {
            const uint32_t used = bm_next() + BM_HEADER + 2;
            const uint32_t end  = bm_end();

            wr16(CL, (used < end) ? end - used : 0);
            error               = 0;
         }
         break;

      case 26:
         error = bm_read();
         break;

      case 27:
         error = bm_write();
         break;

      case 28: /* BM_DELETE */
         {
            const uint32_t at = bm_find(rd16(AL));

            if (at)
               bm_remove(at);
            error             = at ? 0 : 1;
         }
         break;

      default:
         error = bm_files();
         break;
   }

   in(0x1803);          /* Which closes it */

   ret_error(error);
   take_time(8000);
   return 60;
}

/* Arithmetic. The numbers are in _AX and _BX, and the results from _CL on. */

static uint32_t square_root(uint32_t value)
{
   uint32_t root = 0;

   while ((root + 1) * (root + 1) <= value)
      root++;
   return root;
}

static int divide(int is_signed)
{
   uint32_t quotient, rest;
   const uint32_t a = rd16(AL);
   const uint32_t b = rd16(BL);

   if (is_signed)
   {
      const int32_t sa = (int16_t)a;
      const int32_t sb = (int16_t)b;

      quotient         = sb ? (uint32_t)(sa / sb) : 0xFFFF;
      rest             = sb ? (uint32_t)(sa % sb) : a;
   }
   else if (!b)
   {
      wr16(CL, 0);
      ret_a(0);
      set_carry(0);
      return 102;
   }
   else
   {
      quotient         = a / b;
      rest             = a % b;
   }

   wr16(CL, quotient);
   wr16(DL, rest);
   HuCPU.X = 0;
   ret_a((is_signed && (rest & 0x8000)) ? (uint8_t)(rest >> 8)
         : (uint8_t)rest);
   set_carry(0);
   return 1080;
}

/* Of whole degrees up to 88, times 256 */
static int sine(uint8_t degrees)
{
   if (degrees > 88)
   {
      ret_a((uint8_t)(degrees - 89));
      HuCPU.A = degrees;
      set_carry(1);
      return 90;
   }

   ret_a((uint8_t)(sin(degrees * 3.14159265358979323846 / 180.0) * 256.0
            + 0.5));
   HuCPU.X = degrees;
   set_carry(0);
   return 97;
}

static int math_function(unsigned fn)
{
   switch (fn)
   {
      case 60: /* BINBCD */
         {
            const uint8_t a = HuCPU.A;

            set_carry(a > 99);
            ret_a((a > 99) ? a : to_bcd(a));
            return (a > 99) ? 10 : 40 + (a / 10) * 9;
         }

      case 61: /* BCDBIN */
         {
            const uint8_t a = HuCPU.A;
            const int wrong = (a >> 4) > 9 || (a & 0xF) > 9;

            set_carry(wrong);
            ret_a(wrong ? a : (uint8_t)from_bcd(a));
            return 59;
         }

      case 62: /* RND */
         {
            /* The third is never changed. */
            const uint8_t x = rd(RANDOM);
            const uint8_t y = rd(RANDOM + 1);
            const uint8_t z = rd(RANDOM + 2);
            const uint8_t a = (uint8_t)((y ^ z) << 1)
               | ((x ^ (x >> 7) ^ (y >> 6)) & 1);
            const uint8_t b = (uint8_t)((x ^ y) << 1) | (x >> 7);

            wr(RANDOM, a ^ b);
            wr(RANDOM + 1, b ^ (z >> 7));
            ret_a(a);
            return 83;
         }

      case 63: /* MUL8U */
         {
            const uint32_t t = rd(AL) * rd(BL);

            wr16(CL, t);
            HuCPU.A = (uint8_t)t;
            HuCPU.X = (uint8_t)(t >> 8);
            HuCPU.Y = 0;
            return 298;
         }

      case 64: /* MUL8S */
         {
            const int32_t t = (int8_t)rd(AL) * (int8_t)rd(BL);

            wr16(CL, (uint32_t)t);
            HuCPU.X = 0;
            HuCPU.Y = 0;
            ret_a((uint8_t)((uint32_t)t >> 8));
            return 345;
         }

      case 65: /* MUL16U */
      case 79: /* MUL16S */
         {
            const uint32_t a = rd16(AL);
            const uint32_t b = rd16(BL);
            const uint32_t t = (fn == 65) ? a * b
               : (uint32_t)((int32_t)(int16_t)a * (int16_t)b);

            wr16(CL, t);
            wr16(DL, t >> 16);
            HuCPU.X = 0;
            ret_a((uint8_t)(t >> 24));
            return (fn == 65) ? 948 : 1075;
         }

      case 66: /* DIV16S */
         return divide(1);

      case 67: /* DIV16U */
         return divide(0);

      case 68: /* SQRT */
         wr(CL, (uint8_t)square_root(rd16(AL)));
         HuCPU.Y = 0;
         return 960;

      case 69: /* SIN */
         return sine(HuCPU.A);

      case 70: /* COS */
         return sine((uint8_t)(90 - HuCPU.A)) + 6;

      case 71: /* ATNI: from 64ths, to whole degrees */
         {
            const uint32_t t = rd16(AL);

            ret_a((uint8_t)(atan(HuCPU.X / 64.0)
                     * (180.0 / 3.14159265358979323846) + 0.5));
            wr16(AL, ((t >> 9) << 8) | ((t >> 2) & 0x7F) | ((t & 1) << 7));
            set_carry((t >> 1) & 1);
            return 109;
         }

      case 80: /* CBASIS */
         {
            const unsigned a = rd(AL);
            const unsigned b = rd(BL);

            wr(CL, (uint8_t)(b ? a / b : 0xFF));
            wr(DL, (uint8_t)(b ? a % b : a));
            HuCPU.A = rd(CL);
            HuCPU.X = rd(DL);
            HuCPU.Y = 0;
            return 294;
         }
   }

   return 4;
}

/* The screen */

static int screen_mode(void)
{
   unsigned space, start;
   uint8_t memory;
   unsigned mode    = HuCPU.A & 1;
   unsigned width   = HuCPU.X;
   unsigned height  = HuCPU.Y;
   const int wrong  = width < 8 || width > (mode ? 0x2CU : 0x22U)
      || height < 8 || height > 0x1E;

   if (wrong)
   {
      mode          = 0;
      width         = 32;
      height        = 30;
   }
   else
   {
      wr(SCR_MODE, (uint8_t)mode);
      wr(SCR_MODE + 1, (uint8_t)width);
      wr(SCR_MODE + 2, (uint8_t)height);
   }

   memory           = (rd(VDC_MWR) & 0xF0) | (mode ? 0x0A : 0x00);
   space            = (mode ? 52 : 38) - width;
   start            = mode ? (space - 3) / 2 : (space - 1) / 2;

   vdc(0x0C, (0x0F00 + ((30 - height) << 10)) | 0x02);
   vdc(0x0D, height * 8 - 1);
   vdc(0x0E, 0xF6 - (30 - height) * 4);
   out(0x0400, 0x04 | mode);
   vdc(0x0A, (start << 8) | (mode ? 3 : 2));
   vdc(0x0B, ((space - start) << 8) | (width - 1));
   vdc_select(0x09);
   out(0x0002, memory);

   wr(VDC_MWR, memory);
   HuCPU.X          = (uint8_t)(width - 1);
   HuCPU.Y          = memory;
   ret_a(memory);
   if (wrong)
      ret_error(1);
   else
      set_carry(0);
   return 342;
}

static int screen_function(unsigned fn)
{
   uint8_t a = HuCPU.A;
   unsigned i;

   switch (fn)
   {
      case 35: /* SCRSIZ */
         HuCPU.Y = (a << 4) & 0x70;
         a       = (rd(VDC_MWR) & 0x8F) | HuCPU.Y;
         wr(VDC_MWR, a);
         vdc_select(0x09);
         out(0x0002, a);
         ret_a(a);
         return 67;

      case 36: /* DOTMOD */
         a       = (rd(VDC_MWR) & 0xFC) | (a & 0x03);
         HuCPU.Y = a;
         wr(VDC_MWR, a);
         vdc_select(0x09);
         out(0x0002, a);
         ret_a(a);
         return 55;

      case 37:
         return screen_mode();

      case 38: /* IMODE */
      case 39: /* VMODE */
      case 40: /* HMODE */
         {
            uint8_t high = rd(CR_HIGH);

            if (fn == 38)
               high = (high & ~0x18) | ((a << 3) & 0x18);
            else if (fn == 39)
               high = (high & ~0x08) | (a ? 0x08 : 0x00);
            else
               high = (high & ~0x10);
            wr(CR_HIGH, high);
            vdc_select(0x05);
            out(0x0003, high);
            ret_a(high);
         }
         return 50;

      case 42: /* RCRON */
      case 43: /* RCROFF */
      case 44: /* IRQON */
      case 45: /* IRQOFF */
         {
            const uint8_t bit = (fn < 44) ? 0x04 : 0x08;
            uint8_t low       = rd(CR_LOW);

            low               = (fn & 1) ? (low & ~bit) : (low | bit);
            wr(CR_LOW, low);
            vdc_select(0x05);
            out(0x0002, low);
            ret_a(low);
         }
         return 37;

      case 46: /* BGON */
      case 47: /* BGOFF */
      case 48: /* SPRON */
      case 49: /* SPROFF */
      case 50: /* DSPON */
      case 51: /* DSPOFF */
         {
            const uint8_t bits = (fn < 48) ? 0x80 : (fn < 50) ? 0x40 : 0xC0;
            const uint8_t low  = rd(CR_LOW);

            wr(CR_LOW, (fn & 1) ? (low & ~bits) : (low | bits));
         }
         return 14;

      case 52: /* DMAMOD */
         wr(VDC_DCR, a);
         vdc_select(0x0F);
         out(0x0002, a);
         ret_a(a);
         return 34;

      case 53: /* SPRDMA */
         vdc_select(0x13);
         out(0x0002, rd(SATB));
         out(0x0003, rd(SATB + 1));
         ret_a(rd(SATB + 1));
         return 38;

      case 54: /* SATCLR */
         vdc(0x00, rd16(SATB));
         vdc_select(0x02);
         for (i = 0; i < 256; i++)
         {
            out(0x0002, 0);
            out(0x0003, 0);
         }
         HuCPU.A = 0x02;
         HuCPU.X = 0;
         return 3700;

      case 55: /* SPRPUT */
         {
            const uint8_t sprite = rd(SPRITE);

            if (sprite > 63)
            {
               ret_error(1);
               return 20;
            }
            vdc(0x00, rd16(SATB) + sprite * 4);
            vdc_select(0x02);
            for (i = 0; i < 8; i++)
               out(0x0002 | (i & 1), rd(SPRITE + 1 + i));
            wr(SPRITE, (uint8_t)(sprite + 1));
            HuCPU.A  = 0;
            HuCPU.P &= ~(N_FLAG | Z_FLAG);
            set_carry(1);
         }
         return 204;

      case 56: /* SETRCR */
         vdc_select(0x06);
         out(0x0002, a);
         out(0x0003, HuCPU.X);
         return 35;

      case 57: /* SETRED */
      case 58: /* SETWRT */
         vdc((fn == 57) ? 0x01 : 0x00, a | (HuCPU.X << 8));
         vdc_select(0x02);
         ret_a(0x02);
         return 44;

      case 59: /* SETDMA */
         vdc(0x10, rd16(BL));
         vdc(0x11, rd16(DL));
         vdc(0x12, rd16(CL));
         vdc_select(0x02);
         ret_a(0x02);
         return 110;
   }

   return 4;
}

static int adpcm_function(unsigned fn)
{
   switch (fn)
   {
      case 16: /* AD_RESET */
         adpcm_reset();
         HuCPU.A = 0x6F;
         return 35;

      case 20: /* AD_PLAY */
         {
            const uint8_t mode  = rd(DL);
            const uint8_t rate  = rd(DH);

            if (in(0x180D) & 0x20)
            {
               ret_a(0x20);
               HuCPU.X          = 0;
               return 30;
            }
            HuCPU.X             = 0;
            if (!(mode & 0x7F))
            {
               wr(PLAY_AGAIN, mode & 0x80);
               wr16(PLAY_LENGTH, rd16(AL));
               wr16(PLAY_START, rd16(BL));
               if (rate > 15)
               {
                  ret_error(0x10);
                  return 60;
               }
               wr(PLAY_RATE, rate);
               adpcm_play();
               HuCPU.X          = rd(AL);
               HuCPU.Y          = rd(AH);
            }
            cplay.active        = 0;
            out(0x1802, (in(0x1802) & ~CD_ACK) | CD_IRQ_END);
            out(0x180D, 0x60);
            ret_error(0);
         }
         return 160;

      case 22: /* AD_STOP */
         adpcm_stop();
         cplay.active = 0;
         HuCPU.A      = 0x60;
         return 47;

      case 23: /* AD_STAT */
         {
            const uint8_t status = in(0x180C);

            HuCPU.X = (status & 0x01) ? 0x01 : (in(0x1803) & CD_IRQ_HALF);
            ret_a(in(0x180D) & 0x20);
         }
         return 38;
   }

   return 4;
}

static int start_boot(void)
{
   static const uint8_t banks[8] =
   {
      0xFF, 0xF8, 0x80, 0x81, 0x82, 0x83, 0x84, 0x00
   };
   unsigned i;
   uint32_t j;

   job_count      = 0;
   memset(&cplay, 0, sizeof(cplay));
   SysCardPSG_Power();
   memcpy(HuCPU.MPR, banks, sizeof(banks));
   HuC6280_FlushMPRCache();

   for (i = 0; i < 0x2000; i++)
      wr(0x2000 + i, 0);

   for (i = 0; i < 6; i++)
   {
      out(0x0800, (uint8_t)i);
      out(0x0804, 0);
   }

   out(0x0C01, 0);
   out(0x1402, 0);
   out(0x1403, 0);
   adpcm_reset();
   out(0x180F, 0);

   wr(CR_LOW, 0x88);
   wr(MAIN_SYNC, 0x80);
   wr16(SATB, 0x1000);
   wr(JOY_RESET, 0x1F);
   for (i = 0; i < 4; i++)
      wr16(0x2200 + i * 2, ROM_RTI);
   wr16(HOOK_VSYNC, ROM_RTS);
   wr16(HOOK_HSYNC, ROM_RTS);
   wr16(SOFT_RESET, ROM_BOOT);

   vdc(0x05, 0);
   for (i = 6; i < 9; i++)
      vdc((uint8_t)i, 0);
   vdc(0x0F, 0);
   vdc(0x00, 0);
   vdc_select(0x02);
   for (j = 0; j < 0x8000; j++)
   {
      out(0x0002, 0);
      out(0x0003, 0);
   }
   vdc(0x13, 0x1000);

   out(0x0402, 0);
   out(0x0403, 0);
   for (i = 0; i < 512; i++)
   {
      out(0x0404, 0);
      out(0x0405, 0);
   }

   HuCPU.A        = 0;
   HuCPU.X        = 32;
   HuCPU.Y        = 30;
   screen_mode();
   vdc_select(0x05);
   out(0x0002, 0x88);
   out(0x0003, 0x00);
   vdc_select(0x02);
   out(0x1804, 0x02);
   pass(200);
   out(0x1804, 0x00);

   command(start_job(JOB_BOOT), 0x00, 6);
   HuCPU.P       &= ~I_FLAG;
   return 200;
}

/* EX_GETFNT: a character by its code in Shift JIS, as lines of 16 pixels. There
 * are always 32 bytes. */
int SysCard_Glyph(uint32_t code, int small, uint16_t *lines)
{
   unsigned i, row, index;
   const unsigned high = code >> 8;
   unsigned low        = code & 0xFF;

   if (     low < 0x40 || low == 0x7F || low > 0xFC
         || !(    (code >= 0x8140 && code <= 0x849E)
               || (code >= 0x889F && code <= 0x989E)))
      return 0;

   /* Each value of the high byte has two rows. 8 to 15 are not there. */
   row    = (high - 0x81) * 2 - ((high >= 0x88) ? 8 : 0);
   low   -= (low > 0x7F) ? 0x41 : 0x40;
   index  = row * 94 + low;

   for (i = 0; i < 16; i++)
   {
      unsigned line = 0;

      if (!small)
         line = font_16[index * 16 + i];
      else if (i < 12)
      {
         const uint16_t *words = font_12 + index * 9 + i * 12 / 16;
         const unsigned at     = i * 12 % 16;

         line = words[0] << at;
         if (at > 4)
            line |= words[1] >> (16 - at);
         line &= 0xFFF0;
      }
      lines[i] = (uint16_t)line;
   }

   return 1;
}

static int get_character(void)
{
   unsigned i;
   uint16_t lines[16];
   const uint32_t to = rd16(BL);
   const int small   = rd(DH) & 1;

   if (!SysCard_Glyph(rd16(AL), small, lines))
   {
      ret_error(1);
      return 38;
   }

   for (i = 0; i < 16; i++)
   {
      wr((to + i * 2) & 0xFFFF, (uint8_t)(lines[i] >> 8));
      wr((to + i * 2 + 1) & 0xFFFF, (uint8_t)lines[i]);
   }

   HuCPU.X = 0;
   ret_a(0);
   set_carry(1);
   return small ? 2330 : 1228;
}

static int call(unsigned fn)
{
   if (fn >= 24 && fn <= 29)
      return backup(fn);
   if ((fn >= 60 && fn <= 71) || fn == 79 || fn == 80)
      return math_function(fn);
   if (fn >= 35 && fn <= 59 && fn != 41)
      return screen_function(fn);

   switch (fn)
   {
      case 0: /* CD_BOOT */
      case 81: /* This is where a card has it. */
         HuCPU.PC = ROM_BOOT;
         return 4;

      case 1:
         return start_command(JOB_RESET);

      case 2:
         return start_base();

      case 3:
         return start_read(JOB_READ);

      case 4: /* CD_SEEK */
         {
            job_t *job   = start_job(JOB_SEEK);

            job->kept[0] = 1;
            job->to      = TO_NOWHERE;
            job->record  = (rd(CL) << 16) | (rd(CH) << 8) | rd(DL);
            send_read(job);
         }
         return 60;

      case 5:
         return start_read(JOB_EXEC);

      case 6:
         return start_play(JOB_PLAY);

      case 7:
         return start_play(JOB_SEARCH);

      case 8:
         return start_command(JOB_PAUSE);

      case 9: /* CD_STAT */
         if (HuCPU.A)
            return start_command(JOB_STATUS);
         ret_a(in(0x1800) & BUS_BSY);
         set_carry(1);
         return 15;

      case 10:
         return start_command(JOB_SUBQ);

      case 11:
         return start_command(JOB_DINFO);

      case 12:
         return start_command(JOB_CONTENTS);

      case 13: /* CD_SUBRQ */
         if (in(0x1803) & 0x10)
         {
            ret_a(in(0x1807));
            set_carry(0);
         }
         else
            set_carry(1);
         return 18;

      case 14: /* CD_PCMRD */
         out(0x1805, HuCPU.A);
         HuCPU.X  = in(0x1805);
         HuCPU.Y  = in(0x1806);
         ret_error(0);
         return 190;

      case 15: /* CD_FADE */
         out(0x180F, HuCPU.A);
         return 11;

      case 16:
      case 20:
      case 22:
      case 23:
         return adpcm_function(fn);

      case 17:
         return start_adpcm_load();

      case 18:
         return start_adpcm_copy(JOB_ADPCM_READ);

      case 19:
         return start_adpcm_copy(JOB_ADPCM_WRITE);

      case 21:
         return start_cplay();

      case 30: /* EX_GETVER */
         HuCPU.X = 0x03;
         HuCPU.Y = 0x00;
         ret_a(0);
         return 14;

      case 31: /* EX_SETVEC */
         {
            const uint8_t a   = HuCPU.A;
            const uint32_t at = (a == 6) ? SOFT_RESET
               : 0x2200U + (a & 7) * 2;

            wr16(at, HuCPU.X | (HuCPU.Y << 8));
            if (a != 6)
               HuCPU.X        = (uint8_t)(a * 2 + 1);
         }
         return 56;

      case 32:
         return get_character();

      case 33: /* EX_JOYSNS */
         if (read_pads())
            soft_reset();
         HuCPU.Y  = 5;
         ret_a(0);
         set_carry(1);
         return 120;

      case 41: /* EX_VSYNC */
         {
            job_t *job  = start_job(JOB_VSYNC);

            /* It would never come otherwise. */
            job->A      = rd(IRQ_COUNT);
            job->carry  = HuCPU.P & I_FLAG;
            HuCPU.P    &= ~I_FLAG;
         }
         return 20;

      case 72: /* PSG_BIOS */
         ret_a(SysCardPSG_Call(rd(DH), rd(AL), rd(AH)));
         return 200;

      case 75: /* PSG_DRIVER */
         return SysCardPSG_Run();

      case 73: /* GRP_BIOS */
         {
            int carry;
            const uint32_t cycles = SysCardGfx_Call(rd(DH), &carry);

            if (cycles == SYSCARDGFX_CLEAR)
            {
               job_t *job   = start_job(JOB_CLEAR);

               job->address = SysCardGfx_Area();
               job->left    = SYSCARDGFX_WORDS;
               return 20;
            }

            vdc_select(rd(VDC_REG));
            /* What it ends with is to put this bank back. */
            ret_a(HuCPU.MPR[6]);
            set_carry(carry);
            return (int)cycles;
         }

      case 74: /* EX_MEMOPEN */
         HuCPU.X = 0x83;
         ret_a(0x68);
         set_carry(0);
         return 53;

      case 76: /* EX_COLORCMD */
         run_colors();
         ret_a(0);
         return 11;

      case 77:
         start_load();
         return 150;

      case 78:
         go_on_with_load();
         return 55;
   }

   return 4;
}

/* The CPU has everything where it is while it does not run, and PC at the byte
 * after the $FC. */
static int trap(void)
{
   const unsigned fn = rom[HuCPU.PC & 0x1FFF];
   int cycles;

   HuCPU.PC++;

   switch (fn)
   {
      case FN_WAIT:
         HuCPU.PC--;
         return run_job();
      case FN_IRQ2:
         return irq2();
      case FN_IRQ1:
         return irq1();
      case FN_IRQ1_END:
         return irq1_end();
      case FN_TIMER:
         return irq_timer();
      case FN_BOOT:
         return start_boot();
   }

   if (fn >= FN_COUNT)
      return 4;

   cycles = call(fn);
   if (cycles > 150)
   {
      take_time(cycles);
      return 20;
   }
   return cycles;
}

static void put_code(uint32_t address, const uint8_t *code, unsigned size)
{
   memcpy(rom + (address & 0x1FFF), code, size);
}

const uint8_t *SysCard_Init(size_t *size)
{
   /* An interrupt that is the game's own goes there right away. */
   static const uint8_t wait[]  = { 0xFC, FN_WAIT, 0x60 };
   static const uint8_t irq_2[] =
   {
      0x0F, 0xF5, 0x03,         /* BBR0 <$F5 */
      0x6C, 0x00, 0x22,         /* JMP ($2200) */
      0x48, 0xDA, 0x5A,         /* PHA, PHX, PHY */
      0xFC, FN_IRQ2,
      0x7A, 0xFA, 0x68, 0x40    /* PLY, PLX, PLA, RTI */
   };
   static const uint8_t irq_1[] =
   {
      0x1F, 0xF5, 0x03,
      0x6C, 0x02, 0x22,
      0x48, 0xDA, 0x5A,
      0xFC, FN_IRQ1,
      0xFC, FN_IRQ1_END,
      0x7A, 0xFA, 0x68, 0x40
   };
   static const uint8_t timer[] =
   {
      0x2F, 0xF5, 0x03,
      0x6C, 0x04, 0x22,
      0x48, 0xDA, 0x5A,
      0xFC, FN_TIMER,
      0x7A, 0xFA, 0x68, 0x40
   };
   static const uint8_t boot[]  =
   {
      0x78, 0xD4, 0xD8,         /* SEI, CSH, CLD */
      0xA9, 0xFF, 0x53, 0x01,   /* LDA #$FF, TAM #$01 */
      0xA9, 0xF8, 0x53, 0x02,   /* LDA #$F8, TAM #$02 */
      0xA2, 0xFF, 0x9A,         /* LDX #$FF, TXS */
      0xFC, FN_BOOT
   };
   static const uint8_t ends[]  = { 0x60, 0x40 };
   static const uint16_t vectors[5] =
   {
      ROM_IRQ2, ROM_IRQ1, ROM_TIMER, ROM_RTI, ROM_BOOT
   };
   unsigned i;

   memset(rom, 0xFF, sizeof(rom));

   for (i = 0; i < FN_COUNT; i++)
   {
      rom[i * 3]     = 0xFC;
      rom[i * 3 + 1] = (uint8_t)i;
      rom[i * 3 + 2] = 0x60;
   }

   put_code(ROM_WAIT, wait, sizeof(wait));
   put_code(ROM_IRQ2, irq_2, sizeof(irq_2));
   put_code(ROM_IRQ1, irq_1, sizeof(irq_1));
   put_code(ROM_TIMER, timer, sizeof(timer));
   put_code(ROM_BOOT, boot, sizeof(boot));
   put_code(ROM_RTS, ends, sizeof(ends));

   for (i = 0; i < 5; i++)
   {
      rom[0x1FF6 + i * 2] = (uint8_t)vectors[i];
      rom[0x1FF7 + i * 2] = (uint8_t)(vectors[i] >> 8);
   }

   /* Games look here for the first bank of the RAM that a disc is loaded to. */
   rom[0x1FF5] = 0x80;

   HuCPU.Trap  = trap;
   *size       = sizeof(rom);
   return rom;
}

void SysCard_Power(void)
{
   job_count = 0;
   memset(jobs, 0, sizeof(jobs));
   memset(&cplay, 0, sizeof(cplay));
   SysCardPSG_Power();
}

/* A game can only be in one of its calls for long that all start over just as
 * well: the wait for the next picture. */
int SysCard_ChangeCard(int to_ours)
{
   enum { VSYNC = 0xE000 + 41 * 3, JSR = 0x20, JMP = 0x4C, STACK = 0x2100 };
   unsigned at     = HuCPU.S + 1;
   const job_t *job = to_ours ? NULL : top_job();

   if (HuCPU.MPR[7])
      return 0;

   /* That it is one with the same calls */
   if (!to_ours && (!HuCPU.FastMap[0] || HuCPU.FastMap[0][41 * 3] != JMP))
      return 0;

   /* ADPCM that is played while the disc is read goes on by interrupts. */
   if (to_ours ? (in(0x1802) & CD_IRQ_HALF) : cplay.active)
      return 0;

   if (HuCPU.PC >= 0xE000)
   {
      uint32_t from, to;

      if (at > 0xFE)
         return 0;

      /* By the call that it goes back to, or by the jump that this went to.
       * There is only I/O before $2000. */
      from  = rd16(STACK + at) - 2;
      if (from < 0x2000 || from >= 0xE000 - 2 || rd(from) != JSR)
         return 0;
      to    = rd16(from + 1);
      if (to >= 0x2000 && to < 0xE000 - 2 && rd(to) == JMP)
         to = rd16(to + 1);
      if (to != VSYNC)
         return 0;

      HuCPU.PC = VSYNC;
      if (job)
         HuCPU.P |= job->carry & I_FLAG;
      at += 2;
   }

   /* Nothing may go back into the other one. This can also be data. */
   for (; at < 0xFF; at++)
      if (rd16(STACK + at) >= 0xE000)
         return 0;

   job_count = 0;
   SysCardPSG_ChangeCard(to_ours);
   return 1;
}

/* Up to "address", all of it is bytes. */
#define JOB_BYTES offsetof(job_t, address)
#define JOB_SIZE  (JOB_BYTES + 5 * 4)

static void put32(uint8_t *to, uint32_t value)
{
   to[0] = (uint8_t)value;
   to[1] = (uint8_t)(value >> 8);
   to[2] = (uint8_t)(value >> 16);
   to[3] = (uint8_t)(value >> 24);
}

static uint32_t get32(const uint8_t *from)
{
   return from[0] | (from[1] << 8) | (from[2] << 16)
      | ((uint32_t)from[3] << 24);
}

int SysCard_StateAction(StateMem *sm, int load, int data_only)
{
   static uint8_t data[JOB_MAX * JOB_SIZE];

   static SFORMAT StateRegs[] =
   {
      SFARRAYN(data, sizeof(data), "jobs"),
      SFVAR(job_count),
      SFVAR(cplay.record),
      SFVAR(cplay.left),
      SFVAR(cplay.active),
      SFVAR(cplay.reading),
      SFEND
   };

   unsigned i;
   int ret;

   for (i = 0; i < JOB_MAX; i++)
   {
      uint8_t *to = data + i * JOB_SIZE;

      memcpy(to, &jobs[i], JOB_BYTES);
      put32(to + JOB_BYTES, jobs[i].address);
      put32(to + JOB_BYTES + 4, jobs[i].left);
      put32(to + JOB_BYTES + 8, jobs[i].record);
      put32(to + JOB_BYTES + 12, jobs[i].jump);
      put32(to + JOB_BYTES + 16, jobs[i].cycles);
   }

   ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "SYSCARD", false);
   ret &= SysCardPSG_StateAction(sm, load, data_only);

   if (load)
   {
      if (job_count > JOB_MAX)
         job_count = JOB_MAX;

      for (i = 0; i < JOB_MAX; i++)
      {
         const uint8_t *from = data + i * JOB_SIZE;

         memcpy(&jobs[i], from, JOB_BYTES);
         jobs[i].address     = get32(from + JOB_BYTES);
         jobs[i].left        = get32(from + JOB_BYTES + 4);
         jobs[i].record      = get32(from + JOB_BYTES + 8);
         jobs[i].jump        = get32(from + JOB_BYTES + 12);
         jobs[i].cycles      = get32(from + JOB_BYTES + 16);

         if (jobs[i].length > sizeof(jobs[i].command))
            jobs[i].length   = sizeof(jobs[i].command);
         if (jobs[i].pos > sizeof(jobs[i].buffer))
            jobs[i].pos      = sizeof(jobs[i].buffer);
      }
   }

   return ret;
}
