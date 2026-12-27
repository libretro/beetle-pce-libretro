#ifndef __PCFX_SCSICD_H
#define __PCFX_SCSICD_H

#include <stdint.h>

#include <boolean.h>

#include "../sound/mixer.h"
#include "../state.h"
#include "cd_image.h"

typedef struct
{
   uint8_t DB;
   bool settled;        /* Nothing goes on until a signal or the time changes */
   uint32_t signals;
} scsicd_bus_t;

/* Only to be used by way of the macros below */
extern scsicd_bus_t cd_bus;

/* Driven by the drive */
#define SCSICD_IO_mask  0x001
#define SCSICD_CD_mask  0x002
#define SCSICD_MSG_mask 0x004
#define SCSICD_REQ_mask 0x008
#define SCSICD_BSY_mask 0x010

/* Driven by the console */
#define SCSICD_RST_mask 0x020
#define SCSICD_ACK_mask 0x040
#define SCSICD_SEL_mask 0x100

#define SCSICD_GetDB()  (cd_bus.DB)
#define SCSICD_GetIO()  (cd_bus.signals & SCSICD_IO_mask)
#define SCSICD_GetCD()  (cd_bus.signals & SCSICD_CD_mask)
#define SCSICD_GetMSG() (cd_bus.signals & SCSICD_MSG_mask)
#define SCSICD_GetREQ() (cd_bus.signals & SCSICD_REQ_mask)
#define SCSICD_GetBSY() (cd_bus.signals & SCSICD_BSY_mask)
#define SCSICD_GetACK() (cd_bus.signals & SCSICD_ACK_mask)

#define SCSICD_Signal(mask, set) \
   (cd_bus.signals = (cd_bus.signals & ~(uint32_t)(mask)) | ((set) ? (mask) : 0))

#define SCSICD_SetDB(data) (cd_bus.DB = (data))
#define SCSICD_SetRST(set) SCSICD_Signal(SCSICD_RST_mask, set)
#define SCSICD_SetACK(set) SCSICD_Signal(SCSICD_ACK_mask, set)
#define SCSICD_SetSEL(set) SCSICD_Signal(SCSICD_SEL_mask, set)

void SCSICD_Init(mixer_t *sound, uint32_t TransferRate,
      uint32_t SystemClock);
void SCSICD_Power(int32_t system_timestamp);

/* The number of clocks to the next event. Until the drive has settled, it needs
 * more of them. */
int32_t SCSICD_NextEvent(bool settled);

/* The next time that the drive reads a sector, once it is settled. Until then,
 * it only puts out audio and subchannels. */
int32_t SCSICD_NextSector(void);

/* While it transfers data, how much there is after the byte on the bus. As long
 * as there is some, taking a byte only brings the next one. */
uint32_t SCSICD_DataLeft(void);

/* As SCSICD_Run() for a drive that is settled, if nothing is due by then.
 * Otherwise it returns false, and does nothing. */
bool SCSICD_Skip(int32_t clocks);

/* Returns that */
int32_t SCSICD_Run(int32_t system_timestamp);
void SCSICD_ResetTS(uint32_t ts_base);

void SCSICD_GetCDDAValues(int16_t *left, int16_t *right);
void SCSICD_SetTransferRate(uint32_t TransferRate);
void SCSICD_SetCDDAVolume(double volume);

/* Without side effects, the program does not get to know of the new disc */
void SCSICD_SetDisc(bool tray_open, cd_image_t *disc, bool no_emu_side_effects);

int SCSICD_StateAction(StateMem *sm, int load, int data_only,
      const char *sname);

/* For whoever owns the drive to provide. The interrupts are given as they are
 * in the console's register. */
#define SCSICD_IRQ_DATA_TRANSFER_DONE  0x20
#define SCSICD_IRQ_DATA_TRANSFER_READY 0x40

void CDIRQ(uint8_t irq, int set);

/* The first two of the 98 per sector are the sync, at -2 and -1 */
void StuffSubchannel(uint8_t value, int subindex);

#endif
