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
} StateMem;

#ifdef __cplusplus
extern "C" {
#endif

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

typedef struct
{
   void *v;             /* The variable or array */
   uint32_t size;       /* Bytes to save, but for MDFNSTATE_BOOL the number of
                           elements. 0 is not saved. */
   uint32_t flags;
   const char *name;    /* NULL ends the list */
} SFORMAT;

/* A list of variables that stay where they are can be static, and then costs
 * nothing to put together. From C, bool needs the macros with a B. */
#ifdef __cplusplus
}

INLINE bool SF_IS_BOOL(bool *) { return(1); }
INLINE bool SF_IS_BOOL(void *) { return(0); }

INLINE uint32_t SF_FORCE_AB(bool *) { return(0); }

INLINE uint32_t SF_FORCE_A8(int8_t *) { return(0); }
INLINE uint32_t SF_FORCE_A8(uint8_t *) { return(0); }

INLINE uint32_t SF_FORCE_A16(int16_t *) { return(0); }
INLINE uint32_t SF_FORCE_A16(uint16_t *) { return(0); }

INLINE uint32_t SF_FORCE_A32(int32_t *) { return(0); }
INLINE uint32_t SF_FORCE_A32(uint32_t *) { return(0); }

INLINE uint32_t SF_FORCE_A64(int64_t *) { return(0); }
INLINE uint32_t SF_FORCE_A64(uint64_t *) { return(0); }

INLINE uint32_t SF_FORCE_D(double *) { return(0); }

extern "C" {
#else
#define SF_IS_BOOL(x)   0
#define SF_FORCE_AB(x)  0
#define SF_FORCE_A8(x)  0
#define SF_FORCE_A16(x) 0
#define SF_FORCE_A32(x) 0
#define SF_FORCE_A64(x) 0
#define SF_FORCE_D(x)   0
#endif

#define SFVARN(x, n) { &(x), SF_IS_BOOL(&(x)) ? 1 : (uint32_t)sizeof(x), MDFNSTATE_RLSB | (SF_IS_BOOL(&(x)) ? MDFNSTATE_BOOL : 0), n }
#define SFVAR(x) SFVARN((x), #x)

#define SFVARBN(x, n) { &(x), 1, MDFNSTATE_RLSB | MDFNSTATE_BOOL, n }
#define SFVARB(x) SFVARBN((x), #x)

#define SFARRAYN(x, l, n) { (x), (uint32_t)(l), 0 | SF_FORCE_A8(x), n }
#define SFARRAY(x, l) SFARRAYN((x), (l), #x)

#define SFARRAYBN(x, l, n) { (x), (uint32_t)(l), MDFNSTATE_BOOL | SF_FORCE_AB(x), n }
#define SFARRAYB(x, l) SFARRAYBN((x), (l), #x)

#define SFARRAY16N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint16_t)), MDFNSTATE_RLSB16 | SF_FORCE_A16(x), n }
#define SFARRAY16(x, l) SFARRAY16N((x), (l), #x)

#define SFARRAY32N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint32_t)), MDFNSTATE_RLSB32 | SF_FORCE_A32(x), n }
#define SFARRAY32(x, l) SFARRAY32N((x), (l), #x)

#define SFARRAY64N(x, l, n) { (x), (uint32_t)((l) * sizeof(uint64_t)), MDFNSTATE_RLSB64 | SF_FORCE_A64(x), n }
#define SFARRAY64(x, l) SFARRAY64N((x), (l), #x)

#define SFARRAYDN(x, l, n) { (x), (uint32_t)((l) * 8), MDFNSTATE_RLSB64 | SF_FORCE_D(x), n }
#define SFARRAYD(x, l) SFARRAYDN((x), (l), #x)

#define SFEND { 0, 0, 0, 0 }

/* Returns 0 if the section is damaged, or missing without being optional */
int MDFNSS_StateAction(StateMem *st, int load, int data_only, SFORMAT *sf, const char *name, bool optional);

/* What a field takes up in a state */
size_t MDFNSS_FieldSize(const char *name, size_t size);

#ifdef __cplusplus
}
#endif

#endif
