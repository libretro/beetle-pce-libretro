#ifndef __MDFN_PCE_HUC6280_H
#define __MDFN_PCE_HUC6280_H

#include "../mednafen-types.h"
#include "../state.h"

typedef void (MDFN_FASTCALL *huc6280_write_t)(uint32_t A, uint8_t V);
typedef uint8_t (MDFN_FASTCALL *huc6280_read_t)(uint32_t A);
typedef int32_t (MDFN_FASTCALL *huc6280_event_t)(const int32_t timestamp);

/* In IRQlow */
#define HUC6280_IRQ2  0x001
#define HUC6280_IRQ1  0x002
#define HUC6280_TIMER 0x004
#define HUC6280_RESET 0x020
#define HUC6280_EXIT  0x100     /* To leave HuC6280_Run() */

typedef struct
{
   /* What nearly every instruction looks at */
   uintptr_t FastPageR[9];      /* For the 8 KiB from there on in the logical
                                   address space, less where it starts there, or
                                   0. The last is for PC beyond $FFFF. */
   uint32_t fine_ts;            /* In master clocks times overclock_rate */
   uint32_t fine_event_ts;      /* As above, next_event_ts */
   uint32_t cycle_cost;         /* As above, 3 or 12 */
   uint32_t fine_end;           /* As above, the end of the last cycle before
                                   or in which the next event is due */
   uint32_t IRQlow;
   uint32_t IRQLook;            /* What there is to look at in IRQlow */
   uint32_t IRQMask;

   uint32_t timestamp;          /* In master clocks */
   uint32_t next_event_ts;      /* The timer's or the user's */
   uint32_t next_user_event_ts;
   uint32_t timestamp_frac;
   uint32_t overclock_rate;
   huc6280_event_t EventHandler;

   int32_t timer_lastts;
   int32_t timer_value;
   int32_t timer_load;
   int32_t timer_div;

   /* Only right while the CPU is not running */
   uint32_t PC;
   int32_t IRQSample;
   int32_t IFlagSample;

   uint32_t in_block_move;
   uint32_t bmt_alternate;
   uint16_t bmt_src;
   uint16_t bmt_dest;
   uint16_t bmt_length;

   uint8_t A, X, Y, S, P;
   uint8_t latch;               /* The last read of what is not memory */
   uint8_t fetched[8];          /* An instruction that is not all in one page */
   uint8_t speed;
   uint8_t IODataBuffer;
   uint8_t timer_status;
   uint8_t MPR[9];
   bool timer_inreload;

   uintptr_t FastPageW[9];

   uint8_t *FastMap[0x100];     /* Memory that can be read directly, or NULL */
   uint8_t *FastMapW[0x100];    /* And written, without any other effect */
   huc6280_read_t ReadMap[0x100];
   huc6280_write_t WriteMap[0x100];

   /* What $FC does in bank $00, which is no instruction, or NULL. It gets all
    * registers in here, with PC at the byte behind it, and may change them. It
    * returns how many cycles that took, of 1 or more. */
   int (*Trap)(void);
} HuC6280_t;

/* While it runs, timestamp is up to date in all handlers */
extern HuC6280_t HuCPU;

void HuC6280_Init(void);
void HuC6280_Power(void);
void HuC6280_Run(void);

void HuC6280_StealCycles(int count);

/* How many of these it takes until that many clocks have gone by */
int32_t HuC6280_CyclesFor(int32_t clocks);
void HuC6280_SetEvent(int32_t cycles);
void HuC6280_SetOverclock(uint32_t rate);
void HuC6280_SyncAndResetTimestamp(uint32_t ts_base);

/* After changing how a bank that may be mapped is read or written */
void HuC6280_FlushMPRCache(void);

/* The same, for a handler that the CPU has called */
void HuC6280_Remapped(void);

uint8_t HuC6280_TimerRead(void);
void HuC6280_TimerWrite(uint32_t A, uint8_t V);
uint8_t HuC6280_IRQStatusRead(uint32_t A);
void HuC6280_IRQStatusWrite(uint32_t A, uint8_t V);

int HuC6280_StateAction(StateMem *sm, int load, int data_only);

#endif
