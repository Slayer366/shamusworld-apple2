//
// Virtual 6522 Versatile Interface Adapter
//
// by James Hammons
// (C) 2018 Underground Software
//
// Rewritten so that the interrupt logic behaves like the real part: IFR bits
// are set whether or not they're enabled in IER, reads/writes of the timer
// registers clear the right flags, Timer 2 exists, one-shot Timer 1 doesn't
// touch IER, and the IRQ output is a *level* (IFR & IER) rather than a one
// shot pulse.
//

#ifndef __V6522VIA_H__
#define __V6522VIA_H__

#include <stdint.h>

// IFR/IER bits
enum
{
	VIA_IRQ_CA2 = 0x01,
	VIA_IRQ_CA1 = 0x02,		// SSI-263 A/!R ends up here
	VIA_IRQ_SR  = 0x04,
	VIA_IRQ_CB2 = 0x08,
	VIA_IRQ_CB1 = 0x10,		// SC-01 A/!R ends up here
	VIA_IRQ_T2  = 0x20,
	VIA_IRQ_T1  = 0x40
};

struct V6522VIA
{
	uint8_t orb, ora;		// Output Register B, A
	uint8_t ddrb, ddra;		// Data Direction Register B, A
	uint8_t inb, ina;		// Levels presented to the port pins from outside
	uint8_t sr;				// Shift register (not functional)
	uint8_t acr;			// Auxillary Control Register
	uint8_t pcr;			// Peripheral Control Register
	uint8_t ifr;			// Interrupt Flags Register (bits 0-6)
	uint8_t ier;			// Interrupt Enable Register (bits 0-6)
	uint8_t id;				// Chip ID # (optional)
	bool t1Armed;			// Timer 1 will set its flag on the next underflow
	bool t2Armed;			// Timer 2 will set its flag on the next underflow
	uint16_t timer1latch;	// Timer 1 Latch
	uint8_t timer2latchLow;	// Timer 2 low byte latch
	int32_t timer1counter;	// Timer 1 Counter (negative = underflowed)
	int32_t timer2counter;	// Timer 2 Counter

	V6522VIA();
	void Reset(void);
	uint8_t Read(uint8_t);
	void Write(uint8_t, uint8_t);

	// Run the chip for 'cycles' PHI2 clocks; returns the state of IRQ line
	bool Run(uint16_t);

	// External hooks (for the speech chips, which are wired to CA1/CB1)
	void SetFlag(uint8_t mask);
	void ClearFlag(uint8_t mask);

	// The IRQ output (active, i.e. the CPU should see an interrupt)
	bool IrqActive(void) const { return (ifr & ier & 0x7F) != 0; }
};

#endif	// __V6522VIA_H__

