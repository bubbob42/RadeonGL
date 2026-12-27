/* fogside.h -- the fog's group, the module and the one before it (fogside.c) */
#ifndef FOGSIDE_H
#define FOGSIDE_H

#define FOGSIDE_BOTH 0
#define FOGSIDE_REF  1
#define FOGSIDE_NEW  2

extern ULONG fogside_mode;
extern ULONG fogside_calls;     /* into the module */
extern ULONG fogside_sent;      /* BOTH: dwords compared */
extern ULONG fogside_near;      /* BOTH: calls not compared, too near the buffer's end */

#endif
