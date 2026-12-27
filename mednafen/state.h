#ifndef _STATE_H
#define _STATE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

typedef struct
{
   uint8_t *data;       /* The caller's buffer; NULL only measures */
   uint32_t loc;
   uint32_t len;
   uint32_t capacity;   /* Bytes that may be written to data */
   bool same_instance;  /* Only this core, as it is running now, loads it */
} StateMem;

int MDFNSS_SaveSM(StateMem *st);
int MDFNSS_LoadSM(StateMem *st);

/* Flag for a single, >= 1 byte native-endian variable */
#define MDFNSTATE_RLSB            0x80000000

/* 32-bit native-endian elements */
#define MDFNSTATE_RLSB32          0x40000000

/* 16-bit native-endian elements */
#define MDFNSTATE_RLSB16          0x20000000

/* 64-bit native-endian elements */
#define MDFNSTATE_RLSB64          0x10000000

#define MDFNSTATE_BOOL		  0x08000000

/* v is a state_lend_t */
#define MDFNSTATE_LEND            0x04000000

/* An array that is not copied when it is loaded, because there is something to
 * do for what changes in it */
typedef struct
{
   void *v;             /* What is saved */
   const uint8_t *lent; /* Loading points this to the array in the state, in
                           little endian and of any alignment. Only valid until
                           the caller's StateAction() returns. */
} state_lend_t;

typedef struct
{
   void *v;             /* The variable or array */
   uint32_t size;       /* Bytes to save, but for MDFNSTATE_BOOL the number of
                           elements. 0 is not saved. */
   uint32_t flags;
   const char *name;    /* NULL ends the list */
} SFORMAT;

/* A list of variables that stay where they are can be static, and then costs
 * nothing to put together. bool needs the macros with a B. */
#define SFVARN(x, n) { &(x), (uint32_t)sizeof(x), MDFNSTATE_RLSB, n }
#define SFVAR(x) SFVARN((x), #x)

#define SFVARBN(x, n) { &(x), 1, MDFNSTATE_RLSB | MDFNSTATE_BOOL, n }
#define SFVARB(x) SFVARBN((x), #x)

#define SFARRAYN(x, l, n) { (x), (uint32_t)(l), 0, n }
#define SFARRAY(x, l) SFARRAYN((x), (l), #x)

#define SFARRAYBN(x, l, n) { (x), (uint32_t)(l), MDFNSTATE_BOOL, n }
#define SFARRAYB(x, l) SFARRAYBN((x), (l), #x)

#define SFARRAY16N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint16_t)), MDFNSTATE_RLSB16, n }
#define SFARRAY16(x, l) SFARRAY16N((x), (l), #x)

/* The same for a state_lend_t */
#define SFLENDN(x, l, n) { &(x), (uint32_t)(l), MDFNSTATE_LEND, n }
#define SFLEND16N(x, l, n) { &(x), (uint32_t)((l) * sizeof(uint16_t)), MDFNSTATE_RLSB16 | MDFNSTATE_LEND, n }

#define SFARRAY32N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint32_t)), MDFNSTATE_RLSB32, n }
#define SFARRAY32(x, l) SFARRAY32N((x), (l), #x)

#define SFARRAY64N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint64_t)), MDFNSTATE_RLSB64, n }
#define SFARRAY64(x, l) SFARRAY64N((x), (l), #x)

#define SFARRAYDN(x, l, n) { (x), (uint32_t)((l) * 8), MDFNSTATE_RLSB64, n }
#define SFARRAYD(x, l) SFARRAYDN((x), (l), #x)

#define SFEND { 0, 0, 0, 0 }

/* Returns 0 if the section is damaged, or missing without being optional */
int MDFNSS_StateAction(StateMem *st, int load, int data_only, SFORMAT *sf, const char *name, bool optional);

/* If the state that is being loaded has this section */
bool MDFNSS_HasSection(const StateMem *st, const char *name);

/* What a field takes up in a state */
size_t MDFNSS_FieldSize(const char *name, size_t size);

#endif
