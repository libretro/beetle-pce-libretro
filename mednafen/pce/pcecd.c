/* Mednafen - Multi-system Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2004 Ki
 *  Copyright (C) 2007-2011 Mednafen Team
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
/*
 Stuff to test:
	ADPCM playback rate relative to main PC Engine master clock rate.  (Might vary significantly from system-to-system
	due to imperfections in the separate clocks)

	Figure out how the ADPCM DMA control bits work.

	Determine real fade timings.

	Determine what D0 of the fade control register does(maybe mutes the channel not being fad-controlled if it's set?).

	Determine what D7 of the fade control register does("TEST"), assuming it even exists on the production model PCE CD.

	Handle D2 of register at 0x1804 better.  Determine what the other bits of 0x1804 are for.

	Determine what registers and bits setting D7 of $180D causes to reset.

	Test behavior of D0-D3 of $180D on a real system(already tested D4).  (Does setting the read address
	cause a new byte to be loaded into the read buffer?)

	Test ADPCM write performance at all frequencies when playback is occurring.

	OTHER STUFF.
*/

/*
 Notes:
	Reading from $180A decrements length.  Appears to saturate at 0x0000.
		Side effects include at least: half/end IRQ bit setting.  Oddly enough, when the end flags are set via read from $180A, the intermediate
		flag appears to be cleared.  This wouldn't appear to occur in normal ADPCM playback, ie both end and intermediate flags are 1 by the end
		of playback(though if D6 of $180D is cleared, the intermediate flag is apparently cleared on the next sample clock, either intentionally or due to
		some kind of length underflow I don't know; but the mode of operation of having D6 cleared is buggy, and I doubt games rely on any of its
		weirder nuances).

	Writing to $180A increments length.  Appears to saturate at 0xFFFF.
		Side effects include at least: half IRQ bit setting/clearing.

	For $180A port read/write accesses at least, half_point = (bool)(length < 32768), evaluated before length is decremented or incremented.

	ADPCM RAM reads due to playback apparently aren't reflected in $180A as ADPCM read busy state.  Unknown if it shares the same
	buffer as $180A port reads though.

	Having D4 of $180D set clears the end flags(and they will not be set as long as D4 is set).  It doesn't clear the intermediate/half flag though.
	Short of resetting the ADPCM hardware by setting D7 of $180D, this was the only way I could find to clear the end flags via software.

	Having D4 of $180D set does NOT prevent the half flag from being set(at least not during reads/writes to $180A).

	ADPCM playback doesn't seem to start if the end flags are set and 0x60 is written to $180D, but starts(at least as can be determined from a program
	monitoring the status bits) if 0x20 is written(IE D6 is clear).  More investigation is needed(unlikely to affect games though).

	ADPCM playback starting is likely delayed(or at certain intervals) compared to writes to $180D.  Investigation is needed, but emulating a non-constant
	granularity-related delay may be undesirable due to the potential of triggering race conditions in game code.

	I say "end flags", but I'm assuming there's effectively one end flag, that's present in both $1803 and $180C reads(though in different positions).
*/

/*
	Design notes:
		For a given timestamp, any calls to SCSICD_Run() called from above PCECD_Run() must be preceded by a call to PCECD_Run() or else
		timekeeping variables will get out of sync and everything will go boom.
*/

#include <stdlib.h>
#include <string.h>

#include "../mednafen.h"
#include "../cdrom/scsicd.h"
#include "../sound/okiadpcm.h"
#include "pcecd.h"

#define SUBCHANNEL_FIFO_SIZE 16

/* How long the ACK lasts that comes with a read of $1808 */
#define ACK_TIME (15 * 3)

/* Far away, with room to add to it */
#define NO_EVENT 0x3FFFFFFF

static void (*IRQCB)(bool asserted);
static mixer_t *mixer;

/* Settings */
static double CDDABaseVolume;
static double ADPCMBaseVolume;
static uint32_t ADPCMMask;      /* Of the bits that reach the DAC */

static bool bBRAMEnabled;
static uint8_t _Port[15];
static bool ACKStatus;

/* As it was last passed on, or -1 if that is not known */
static int irq_line;

static struct
{
   uint8_t data[SUBCHANNEL_FIFO_SIZE];
   uint32_t read_pos;
   uint32_t write_pos;
   uint32_t in_count;
} SubChannelFIFO;

static int16_t RawPCMVolumeCache[2];
static int32_t ClearACKDelay;
static int32_t lastts;
static int32_t scsicd_ne;

/* Nothing goes on until the next event, no matter how often it is looked at. */
static bool quiet;

static okiadpcm_t MSM5205;

static uint8_t ADPCM_RAM[0x10000];

static struct
{
   uint16_t Addr;
   uint16_t ReadAddr;
   uint16_t WriteAddr;
   uint16_t LengthCount;

   bool HalfReached;
   bool EndReached;
   bool Playing;

   uint8_t LastCmd;
   uint32_t SampleFreq;

   uint8_t PlayBuffer;
   uint8_t ReadBuffer;
   int32_t ReadPending;
   int32_t WritePending;
   uint8_t WritePendingValue;

   uint32_t PlayNibble;         /* 0 or 4 */

   int64_t bigdivacc;
   int64_t bigdiv;

   int32_t last_pcm;
} ADPCM;

static struct
{
   uint8_t Command;
   int32_t Volume;

   int32_t CycleCounter;
   uint32_t CountValue;         /* What CycleCounter starts over from */
   bool Clocked;
} Fader;

static int32_t CDDAFadeVolume;
static int32_t ADPCMTotalVolume;

static void Fader_SyncWhich(void)
{
   const int32_t ADPCMFadeVolume = (Fader.Command & 0x2) ? Fader.Volume : 65536;

   CDDAFadeVolume   = (Fader.Command & 0x2) ? 65536 : Fader.Volume;
   ADPCMTotalVolume = (int32_t)(ADPCMBaseVolume * ADPCMFadeVolume);
   SCSICD_SetCDDAVolume(CDDAFadeVolume * CDDABaseVolume / 65536);
}

static uint32_t Fader_Period(void)
{
   /* 2.5 or 6 seconds from full volume to none */
   return 3 * ((Fader.Command & 0x4) ? 273 : 655);
}

static void Fader_Run(int32_t clocks, int32_t timestamp)
{
   Fader.CycleCounter -= clocks;

   while (Fader.CycleCounter <= 0)
   {
      if (Fader.Volume)
      {
         /* What is due by now has the volume from before. */
         SCSICD_Run(timestamp);
         Fader.Volume--;
         Fader_SyncWhich();
      }

      Fader.CycleCounter += Fader.CountValue;
   }
}

static INLINE int32_t CalcNextEvent(int32_t next_event)
{
   /* That of the ADPCM also counts while nothing plays. It can catch up then,
    * but for a drive that is in the middle of something. */
   if (ADPCM.Playing || !quiet)
   {
      const int32_t adpcm = (int32_t)((ADPCM.bigdiv + 65535) >> 16);

      if (next_event > adpcm)
         next_event = adpcm;
   }

   if (ADPCM.WritePending > 0 && next_event > ADPCM.WritePending)
      next_event = ADPCM.WritePending;

   if (ADPCM.ReadPending > 0 && next_event > ADPCM.ReadPending)
      next_event = ADPCM.ReadPending;

   if (ClearACKDelay > 0 && next_event > ClearACKDelay)
      next_event = ClearACKDelay;

   if (next_event > scsicd_ne)
      next_event = scsicd_ne;

   if (Fader.Clocked && next_event > Fader.CycleCounter)
      next_event = Fader.CycleCounter;

   return next_event;
}

/* Until playing changes the flags. Each byte is two samples, and the length
 * only matters when it gets to the middle or the end. */
static int32_t ADPCM_TimeToChange(void)
{
   const uint32_t length = ADPCM.LengthCount;
   uint32_t bytes        = 0;
   int64_t time;

   if (ADPCM.HalfReached)
   {
      if (length < 32768)
         bytes = length;
   }
   else if (length > 32768)
      bytes    = length - 32768;

   time        = (ADPCM.bigdiv + ADPCM.bigdivacc * (16 - ADPCM.SampleFreq)
         * (bytes * 2) + 65535) >> 16;

   return (time < NO_EVENT) ? (int32_t)time : NO_EVENT;
}

/* When the drive or the playing ADPCM change those bits of $1803 */
static int32_t CalcNextFlag(int32_t next_event, unsigned irqs)
{
   const int32_t scsicd = (irqs & 0x10) ? scsicd_ne : SCSICD_NextSector();

   if (next_event > scsicd)
      next_event = scsicd;

   if (ADPCM.Playing && (irqs & 0x0C))
   {
      const int32_t adpcm = ADPCM_TimeToChange();

      if (next_event > adpcm)
         next_event = adpcm;
   }

   return next_event;
}

/* As CalcNextEvent(), but only for what shows in the registers, and there only
 * for those bits of $1803. With none of them, it is what has to go in order
 * when it catches up. */
static int32_t CalcNextChange(int32_t next_event, unsigned irqs)
{
   if (!quiet)
      return CalcNextEvent(next_event);

   if (ADPCM.WritePending > 0 && next_event > ADPCM.WritePending)
      next_event = ADPCM.WritePending;

   if (ADPCM.ReadPending > 0 && next_event > ADPCM.ReadPending)
      next_event = ADPCM.ReadPending;

   if (ClearACKDelay > 0 && next_event > ClearACKDelay)
      next_event = ClearACKDelay;

   return CalcNextFlag(next_event, irqs);
}

/* What the CPU has to stop for. All else waits until a register is looked at,
 * or for the end of the frame. In the middle of a sector, that also goes for
 * the end of an ACK, as it only brings the next byte. */
static int32_t CalcNextIRQ(void)
{
   const unsigned irqs = _Port[0x2];
   const uint32_t left = SCSICD_DataLeft();
   int32_t next_event  = NO_EVENT;

   /* Any access to the ADPCM RAM can set its flags. */
   if (     !left
         || ((irqs & 0x0C) && ((_Port[0xb] & 0x3)
               || (ADPCM.WritePending | ADPCM.ReadPending) > 0)))
      return CalcNextChange(next_event, irqs);

   /* The DMA takes the bytes by itself, and not faster than this. */
   if (_Port[0xb] & 0x3)
      next_event       = left * ACK_TIME;

   return CalcNextFlag(next_event, irqs);
}

static void update_irq_state(void)
{
   const int irq = (_Port[0x2] & _Port[0x3] & 0x7C) != 0;

   if (irq != irq_line)
   {
      irq_line = irq;
      IRQCB(irq != 0);
   }
}

void StuffSubchannel(uint8_t value, int subindex)
{
   if (subindex < 0)
      value = (subindex == -1) ? 0x80 : 0x00;
   else
      value &= 0x7F;

   if (SubChannelFIFO.in_count < SUBCHANNEL_FIFO_SIZE)
   {
      SubChannelFIFO.data[SubChannelFIFO.write_pos] = value;
      SubChannelFIFO.write_pos = (SubChannelFIFO.write_pos + 1)
         & (SUBCHANNEL_FIFO_SIZE - 1);
      SubChannelFIFO.in_count++;
   }

   _Port[0x3] |= 0x10;
   update_irq_state();
}

static uint8_t ReadSubchannel(void)
{
   uint8_t ret = 0x00;  /* Not sure what comes out of it when empty */

   if (SubChannelFIFO.in_count)
   {
      ret = SubChannelFIFO.data[SubChannelFIFO.read_pos];
      SubChannelFIFO.read_pos = (SubChannelFIFO.read_pos + 1)
         & (SUBCHANNEL_FIFO_SIZE - 1);
      SubChannelFIFO.in_count--;
   }

   if (!SubChannelFIFO.in_count)
   {
      _Port[0x3] &= ~0x10;
      update_irq_state();
   }

   return ret;
}

void CDIRQ(uint8_t irq, int set)
{
   if (set)
      _Port[0x3] |= irq;
   else
      _Port[0x3] &= ~irq;

   update_irq_state();
}

static void UpdateADPCMIRQState(void)
{
   _Port[0x3] = (_Port[0x3] & ~0xC)
      | (ADPCM.HalfReached ? 0x4 : 0x0)
      | (ADPCM.EndReached  ? 0x8 : 0x0);

   update_irq_state();
}

/* Also takes the byte off the bus, if there is one */
static uint8_t read_1808(int32_t timestamp)
{
   const uint8_t ret = SCSICD_GetDB();

   if (     SCSICD_GetREQ() && !SCSICD_GetACK()
         && !SCSICD_GetCD() && SCSICD_GetIO())
   {
      SCSICD_SetACK(1);
      ACKStatus     = true;
      scsicd_ne     = SCSICD_Run(timestamp);
      ClearACKDelay = ACK_TIME;
   }

   return ret;
}

void PCECD_SetSettings(const PCECD_Settings *settings)
{
   CDDABaseVolume  = 0.50f * (settings ? settings->CDDA_Volume : 1.0);
   ADPCMBaseVolume = 0.42735f * (settings ? settings->ADPCM_Volume : 1.0);

   /* The DAC inside of the MSM5205 has 10 of the 12 bits */
   ADPCMMask       = (settings && settings->ADPCM_ExtraPrecision) ? 0xFFF : 0xFFC;

   SCSICD_SetTransferRate(126000 * (settings ? settings->CD_Speed : 1));

   Fader_SyncWhich();
}

void PCECD_Init(const PCECD_Settings *settings, void (*irqcb)(bool),
      double master_clock, mixer_t *sound)
{
   ADPCM.last_pcm  = 0;
   lastts          = 0;
   IRQCB           = irqcb;
   irq_line        = -1;
   mixer           = sound;

   SCSICD_Init(sound, 126000, (uint32_t)master_clock);
   PCECD_SetSettings(settings);

   ADPCM.bigdivacc = (int64_t)(master_clock * 65536 / 32087.5);
}

static void ADPCM_ResetDecoder(void)
{
   MSM5205.sample   = 0x800;
   MSM5205.step     = 0;
   ADPCM.PlayNibble = 0;
}

/* What bit 7 of $180D does as well */
static void ADPCM_Reset(void)
{
   ADPCM.Addr        = 0;
   ADPCM.ReadAddr    = 0;
   ADPCM.WriteAddr   = 0;
   ADPCM.LengthCount = 0;
   ADPCM.LastCmd     = 0;

   ADPCM.HalfReached = false;
   ADPCM.EndReached  = false;
   ADPCM.Playing     = false;

   ADPCM_ResetDecoder();
   UpdateADPCMIRQState();
}

int32_t PCECD_Power(uint32_t timestamp)
{
   if ((int32_t)timestamp != lastts)
      PCECD_Run(timestamp);

   SCSICD_Power(timestamp);
   scsicd_ne               = 0x7fffffff;

   bBRAMEnabled            = false;
   ACKStatus               = false;
   ClearACKDelay           = 0;
   memset(_Port, 0, sizeof(_Port));
   memset(ADPCM_RAM, 0, sizeof(ADPCM_RAM));
   memset(&SubChannelFIFO, 0, sizeof(SubChannelFIFO));
   memset(RawPCMVolumeCache, 0, sizeof(RawPCMVolumeCache));

   ADPCM.ReadPending       = 0;
   ADPCM.WritePending      = 0;
   ADPCM.WritePendingValue = 0;
   ADPCM.ReadBuffer        = 0;
   ADPCM.PlayBuffer        = 0;
   ADPCM.SampleFreq        = 0;
   ADPCM.bigdiv            = ADPCM.bigdivacc * 16;

   irq_line                = -1;
   quiet                   = false;
   ADPCM_Reset();

   memset(&Fader, 0, sizeof(Fader));
   Fader_SyncWhich();

   return CalcNextEvent(NO_EVENT);
}

bool PCECD_IsBRAMEnabled(void)
{
   return bBRAMEnabled;
}

uint8_t MDFN_FASTCALL PCECD_Read(uint32_t timestamp, uint32_t A,
      int32_t *next_event)
{
   uint8_t ret          = 0;
   /* Which of the two channels $1805 and $1806 give */
   const unsigned right = (_Port[0x3] & 0x2) ? 1 : 0;

   *next_event          = 0;

   if ((A & 0x18c0) == 0x18c0)
   {
      static const uint8_t sig[4] = { 0x00, 0xAA, 0x55, 0x03 };

      return (A & 0xC) ? 0xFF : sig[A & 0x3];
   }

   /* These two start something. */
   if (     !quiet || (A & 0xf) == 0x8 || (A & 0xf) == 0xa
         || (int32_t)(timestamp - lastts) >= CalcNextChange(NO_EVENT, 0x1C))
      *next_event       = PCECD_Run(timestamp);

   switch (A & 0xf)
   {
      case 0x0:
         ret = (SCSICD_GetBSY() ? 0x80 : 0)
             | (SCSICD_GetREQ() ? 0x40 : 0)
             | (SCSICD_GetMSG() ? 0x20 : 0)
             | (SCSICD_GetCD()  ? 0x10 : 0)
             | (SCSICD_GetIO()  ? 0x08 : 0);
         break;

      case 0x1:
         ret = SCSICD_GetDB();
         break;

      case 0x2:
      case 0x4:
      case 0xb:
         ret = _Port[A & 0xf];
         break;

      case 0x3:
         bBRAMEnabled = false;
         ret          = _Port[0x3];
         _Port[0x3]  ^= 2;
         break;

      case 0x5:
         ret = RawPCMVolumeCache[right] & 0xff;
         break;

      case 0x6:
         ret = ((uint16_t)RawPCMVolumeCache[right]) >> 8;
         break;

      case 0x7:
         ret = ReadSubchannel();
         break;

      case 0x8:
         ret         = read_1808(timestamp);
         quiet       = false;
         *next_event = CalcNextIRQ();
         break;

      case 0xa:
         ADPCM.ReadPending = 19 * 3;
         ret               = ADPCM.ReadBuffer;
         *next_event       = CalcNextEvent(NO_EVENT);
         break;

      case 0xc:
         ret = (ADPCM.EndReached         ? 0x01 : 0)
             | (ADPCM.Playing            ? 0x08 : 0)
             | ((ADPCM.WritePending > 0) ? 0x04 : 0)
             | ((ADPCM.ReadPending > 0)  ? 0x80 : 0);
         break;

      case 0xd:
         ret = ADPCM.LastCmd;
         break;
   }

   return ret;
}

static void ADPCM_SetAddr(uint16_t addr)
{
   if (ADPCM.LastCmd & 0x80)
      return;

   ADPCM.Addr = addr;

   /* It appears to be constantly latched while D4 is set, as tested on a real
    * system. */
   if (ADPCM.LastCmd & 0x10)
      ADPCM.LengthCount = addr;
}

static void ADPCM_Command(uint8_t V)
{
   if (V & 0x80)
   {
      ADPCM_Reset();
      return;
   }

   if (!(V & 0x20))
      ADPCM.Playing = false;
   else if (!ADPCM.Playing)
   {
      ADPCM.bigdiv      = ADPCM.bigdivacc * (16 - ADPCM.SampleFreq);
      ADPCM.Playing     = true;
      ADPCM.HalfReached = false;        /* Not sure about this. */
      ADPCM_ResetDecoder();
   }

   if (V & 0x10)
   {
      ADPCM.LengthCount = ADPCM.Addr;
      ADPCM.EndReached  = false;
   }

   /* Without D2 and D0, it starts from the byte before */
   if (!(ADPCM.LastCmd & 0x8) && (V & 0x8))
      ADPCM.ReadAddr  = ADPCM.Addr - ((V & 0x4) ? 0 : 1);

   if (!(ADPCM.LastCmd & 0x2) && (V & 0x2))
      ADPCM.WriteAddr = ADPCM.Addr - ((V & 0x1) ? 0 : 1);

   ADPCM.LastCmd = V;
   UpdateADPCMIRQState();
}

int32_t MDFN_FASTCALL PCECD_Write(uint32_t timestamp, uint32_t A, uint8_t V)
{
   PCECD_Run(timestamp);
   quiet = false;

   switch (A & 0xf)
   {
      case 0x0:
         SCSICD_SetSEL(1);
         SCSICD_Run(timestamp);
         SCSICD_SetSEL(0);
         scsicd_ne   = SCSICD_Run(timestamp);

         /* TODO: Confirm that this really resets these. */
         _Port[0x3] &= ~(0x20 | 0x40);
         update_irq_state();
         break;

      case 0x1:
         _Port[0x1] = V;
         SCSICD_SetDB(V);
         scsicd_ne  = SCSICD_Run(timestamp);
         break;

      case 0x2:
         SCSICD_SetACK(V & 0x80);
         scsicd_ne  = SCSICD_Run(timestamp);
         _Port[0x2] = V;
         ACKStatus  = (V & 0x80) != 0;
         update_irq_state();
         break;

      case 0x4:
         SCSICD_SetRST(V & 0x2);
         scsicd_ne  = SCSICD_Run(timestamp);
         if (V & 0x2)
         {
            _Port[0x3] &= ~0x70;
            update_irq_state();
         }
         _Port[0x4] = V;
         break;

      case 0x5:
      case 0x6:
         {
            int16_t left, right;

            SCSICD_GetCDDAValues(&left, &right);
            RawPCMVolumeCache[0] = (int16_t)(((int64_t)abs(left)  * CDDAFadeVolume) >> 16);
            RawPCMVolumeCache[1] = (int16_t)(((int64_t)abs(right) * CDDAFadeVolume) >> 16);
         }
         break;

      case 0x7:
         if (V & 0x80)
            bBRAMEnabled = true;
         break;

      case 0x8:
         ADPCM_SetAddr((ADPCM.Addr & 0xFF00) | V);
         break;

      case 0x9:
         ADPCM_SetAddr((ADPCM.Addr & 0x00FF) | (V << 8));
         break;

      case 0xa:
         ADPCM.WritePending      = 3 * 11;
         ADPCM.WritePendingValue = V;
         break;

      case 0xb: /* DMA from the drive to the ADPCM RAM */
         _Port[0xb] = V;
         scsicd_ne  = SCSICD_NextEvent(false);
         break;

      case 0xd:
         ADPCM_Command(V);
         break;

      case 0xe:
         ADPCM.SampleFreq = V & 0x0F;
         break;

      case 0xf:
         Fader.Command = V;

         if (V & 0x8)
         {
            Fader.CountValue      = Fader_Period();
            if (!Fader.Clocked)
               Fader.CycleCounter = Fader.CountValue;
            Fader.Clocked         = true;
         }
         else
         {
            Fader.Volume          = 65536;
            Fader.CycleCounter    = 0;
            Fader.CountValue      = 0;
            Fader.Clocked         = false;
         }

         Fader_SyncWhich();
         break;
   }

   return CalcNextEvent(NO_EVENT);
}

/* Transfers all go by the length from before them */
static void ADPCM_UpdateHalf(void)
{
   ADPCM.HalfReached = (ADPCM.LengthCount < 32768);
}

static void ADPCM_Fetch(void)
{
   ADPCM_UpdateHalf();

   if (!(ADPCM.LastCmd & 0x10))
   {
      if (ADPCM.LengthCount)
         ADPCM.LengthCount--;
      else
      {
         if (ADPCM.EndReached)
            ADPCM.HalfReached = false;

         ADPCM.EndReached     = true;

         if (ADPCM.LastCmd & 0x40)
            ADPCM.Playing     = false;
      }
   }

   ADPCM.PlayBuffer = ADPCM_RAM[ADPCM.ReadAddr++];
}

static void ADPCM_Play(uint64_t t)
{
   int32_t pcm, delta;

   pcm               = okiadpcm_decode(&MSM5205,
         (ADPCM.PlayBuffer >> (ADPCM.PlayNibble ^ 4)) & 0x0F);
   pcm               = (int32_t)((uint32_t)pcm & ADPCMMask) - 2048;
   ADPCM.PlayNibble ^= 4;

   pcm               = (pcm * ADPCMTotalVolume + (1 << 11)) >> 12;
   delta             = pcm - ADPCM.last_pcm;

   if (delta)
   {
      /* The mixer runs at 1/12th of the clock */
      mixer_change_adpcm(mixer, (uint32_t)(t / 12), delta);
      ADPCM.last_pcm = pcm;
   }
}

static void ADPCM_Run(int32_t clocks, int32_t timestamp)
{
   ADPCM.bigdiv -= (int64_t)clocks << 16;

   while (ADPCM.bigdiv <= 0)
   {
      const uint64_t t = ((uint64_t)timestamp << 16) + ADPCM.bigdiv;

      ADPCM.bigdiv += ADPCM.bigdivacc * (16 - ADPCM.SampleFreq);

      if (ADPCM.Playing && !ADPCM.PlayNibble)
         ADPCM_Fetch();

      if (ADPCM.Playing)
         ADPCM_Play(t);
   }

   if (ADPCM.WritePending > 0)
   {
      ADPCM.WritePending -= clocks;

      if (ADPCM.WritePending <= 0)
      {
         ADPCM.WritePending = 0;

         ADPCM_UpdateHalf();
         if (!(ADPCM.LastCmd & 0x10) && ADPCM.LengthCount < 0xFFFF)
            ADPCM.LengthCount++;

         ADPCM_RAM[ADPCM.WriteAddr++] = ADPCM.WritePendingValue;
      }
   }

   if (ADPCM.WritePending <= 0 && (_Port[0xb] & 0x3))
   {
      /* The signals are only right once the drive has caught up */
      scsicd_ne = SCSICD_Run(timestamp);

      if (     !SCSICD_GetCD() && SCSICD_GetIO()
            && SCSICD_GetREQ() && !SCSICD_GetACK())
      {
         ADPCM.WritePendingValue = read_1808(timestamp);
         ADPCM.WritePending      = 10 * 3;
      }
   }

   if (ADPCM.ReadPending > 0)
   {
      ADPCM.ReadPending -= clocks;

      if (ADPCM.ReadPending <= 0)
      {
         ADPCM.ReadPending = 0;
         ADPCM.ReadBuffer  = ADPCM_RAM[ADPCM.ReadAddr++];

         ADPCM_UpdateHalf();
         if (!(ADPCM.LastCmd & 0x10))
         {
            if (ADPCM.LengthCount)
               ADPCM.LengthCount--;
            else
            {
               ADPCM.EndReached  = true;
               ADPCM.HalfReached = false;

               if (ADPCM.LastCmd & 0x40)
                  ADPCM.Playing  = false;
            }
         }
      }
   }

   UpdateADPCMIRQState();
}

/* For a time in which nothing is due at all, as the last few clocks before the
 * CPU gets to an event. Returns false if there is something. */
static INLINE bool skip_clocks(int32_t clocks)
{
   if (     !quiet
         || (Fader.Clocked && Fader.CycleCounter <= clocks)
         || ADPCM.bigdiv <= (int64_t)clocks << 16
         || (ADPCM.WritePending | ADPCM.ReadPending | ClearACKDelay) > 0
         || !SCSICD_Skip(clocks))
      return false;

   if (Fader.Clocked)
      Fader.CycleCounter -= clocks;
   ADPCM.bigdiv          -= (int64_t)clocks << 16;
   if (scsicd_ne != 0x7fffffff)
      scsicd_ne          -= clocks;
   return true;
}

int32_t MDFN_FASTCALL PCECD_Run(uint32_t in_timestamp)
{
   int32_t clocks     = in_timestamp - lastts;
   int32_t running_ts = lastts;

   while (clocks > 0 && !skip_clocks(clocks))
   {
      int32_t chunk_clocks = CalcNextChange(clocks, 0);

      /* The volume changes between samples. */
      if (quiet && Fader.Clocked && Fader.Volume)
         chunk_clocks      = CalcNextEvent(chunk_clocks);

      running_ts += chunk_clocks;

      if (ClearACKDelay > 0)
      {
         ClearACKDelay -= chunk_clocks;

         if (ClearACKDelay <= 0)
         {
            ACKStatus = false;
            SCSICD_SetACK(0);
            SCSICD_Run(running_ts);

            if (SCSICD_GetCD())
               _Port[0xb] &= ~1;
         }
      }

      if (Fader.Clocked)
         Fader_Run(chunk_clocks, running_ts);

      ADPCM_Run(chunk_clocks, running_ts);
      scsicd_ne = SCSICD_Run(running_ts);
      quiet     = cd_bus.settled;

      clocks -= chunk_clocks;
   }

   lastts = in_timestamp;

   return CalcNextIRQ();
}

void PCECD_ResetTS(uint32_t ts_base)
{
   SCSICD_ResetTS(ts_base);
   lastts = ts_base;
}

static int ADPCM_StateAction(StateMem *sm, int load, int data_only)
{
   static SFORMAT StateRegs[] =
   {
      SFARRAYN(ADPCM_RAM, sizeof(ADPCM_RAM), "ADPCM.RAM"),

      SFVAR(ADPCM.bigdiv),
      SFVAR(ADPCM.Addr),
      SFVAR(ADPCM.ReadAddr),
      SFVAR(ADPCM.WriteAddr),
      SFVAR(ADPCM.LengthCount),
      SFVAR(ADPCM.LastCmd),
      SFVAR(ADPCM.SampleFreq),

      SFVAR(ADPCM.ReadPending),
      SFVAR(ADPCM.ReadBuffer),
      SFVAR(ADPCM.PlayBuffer),

      SFVAR(ADPCM.WritePending),
      SFVAR(ADPCM.WritePendingValue),

      SFVARB(ADPCM.HalfReached),
      SFVARB(ADPCM.EndReached),
      SFVARB(ADPCM.Playing),

      SFVAR(ADPCM.PlayNibble),

      SFVARN(MSM5205.sample, "ad_sample"),
      SFVARN(MSM5205.step, "ad_ref_index"),
      SFEND
   };

   const int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "APCM",
         false);

   if (load)
   {
      const int64_t max = (int64_t)0x7FFFFFFF << 16;

      MSM5205.sample   &= 0xFFF;
      MSM5205.step     %= 49;
      ADPCM.SampleFreq &= 0xF;
      ADPCM.PlayNibble &= 4;

      if (ADPCM.bigdiv < 1)
         ADPCM.bigdiv = 1;
      else if (ADPCM.bigdiv > max)
         ADPCM.bigdiv = max;
   }

   return ret;
}

int PCECD_StateAction(StateMem *sm, int load, int data_only)
{
   static SFORMAT StateRegs[] =
   {
      SFVARB(bBRAMEnabled),
      SFVARB(ACKStatus),
      SFVAR(ClearACKDelay),
      SFVAR(RawPCMVolumeCache),
      SFVAR(_Port),

      SFVAR(Fader.Command),
      SFVAR(Fader.Volume),
      SFVAR(Fader.CycleCounter),
      SFVAR(Fader.CountValue),
      SFVARB(Fader.Clocked),

      SFARRAYN(SubChannelFIFO.data, SUBCHANNEL_FIFO_SIZE,
            "&SubChannelFIFO.data[0]"),
      SFVAR(SubChannelFIFO.read_pos),
      SFVAR(SubChannelFIFO.write_pos),
      SFVAR(SubChannelFIFO.in_count),

      SFVAR(scsicd_ne),
      SFEND
   };

   int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "PECD", false);

   ret &= SCSICD_StateAction(sm, load, data_only, "CDRM");
   ret &= ADPCM_StateAction(sm, load, data_only);

   if (load)
   {
      if (Fader.Clocked)
      {
         Fader.CountValue      = Fader_Period();
         if (Fader.CycleCounter < 1)
            Fader.CycleCounter = 1;
      }

      if (Fader.Volume < 0 || Fader.Volume > 65536)
         Fader.Volume = 65536;

      if (scsicd_ne < 1)
         scsicd_ne = 1;

      SubChannelFIFO.read_pos  %= SUBCHANNEL_FIFO_SIZE;
      SubChannelFIFO.write_pos %= SUBCHANNEL_FIFO_SIZE;
      SubChannelFIFO.in_count  %= SUBCHANNEL_FIFO_SIZE + 1;

      irq_line = -1;
      quiet    = false;
      Fader_SyncWhich();
      SCSICD_SetACK(ACKStatus);
      SCSICD_SetRST(_Port[0x4] & 0x2);
   }

   return ret;
}
