//
// TIMING.H: System timing support functionality
//
// by James L. Hammons
// (C) 2005 Underground Software
//

#ifndef __TIMING_H__
#define __TIMING_H__

#include <stdint.h>

// Note that these are NTSC timings:

//#define RISC_CYCLE_IN_USEC     0.03760684198
//#define M68K_CYCLE_IN_USEC     (RISC_CYCLE_IN_USEC * 2)
//#define HORIZ_PERIOD_IN_USEC   63.5555

// One authoritative Apple II CPU clock lives in sound.h (APPLE2_CPU_CLOCK_HZ,
// 1,020,484.32 Hz = 14.31818 MHz * 65 / 912; every 65th cycle is stretched).
// Everything else derives from it.  (The old value here, 0.9765625 us, was
// 1.024 MHz, 0.34% too fast.)
#include "sound.h"
//#define M6502_CYCLE_IN_USEC      0.9765625
#define M6502_CYCLE_IN_USEC      (1000000.0 / APPLE2_CPU_CLOCK_HZ)

// One NTSC frame: 262 lines * 65 cycles = 17030 cycles = 16688.1545 us
#define APPLE2_FRAME_USEC        (17030.0 * M6502_CYCLE_IN_USEC)

//#define USEC_TO_RISC_CYCLES(u) (uint32_t)(((u) / RISC_CYCLE_IN_USEC) + 0.5)
//#define USEC_TO_M68K_CYCLES(u) (uint32_t)(((u) / M68K_CYCLE_IN_USEC) + 0.5)
#define USEC_TO_M6502_CYCLES(u)  ((uint32_t)(((u) / M6502_CYCLE_IN_USEC) + 0.5))

void InitializeEventList(void);
void SetCallbackTime(void (* callback)(void), double time);
void RemoveCallback(void (* callback)(void));
void AdjustCallbackTime(void (* callback)(void), double time);
double GetTimeToNextEvent(void);
void HandleNextEvent(void);

#endif	// __TIMING_H__
