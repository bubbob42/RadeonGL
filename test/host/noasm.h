/* noasm.h -- lib/card.c and cardwait.c on the host (test_ssflip.c, included
 * ahead of them): their 68k assembler, a serial port's character and the
 * vertical-blank server's entries, is not there */
#define __asm(x)
#define __asm__(...)
#define __volatile__(...) ("")
