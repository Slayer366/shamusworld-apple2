//
// Virtual 6522 Versatile Interface Adapter
//
// by James Hammons
// (C) 2018 Underground Software
//

#include "v6522via.h"

#include <string.h>		// for memset()
#include "log.h"


/*
Register  Function
--------  -------------------------
0         Output Register B
1         Output Register A
2         Data Direction Register B
3         Data Direction Register A
4         Timer 1 Low byte counter (& latch)
5         Timer 1 Hgh byte counter (& latch)
6         Timer 1 Low byte latch
7         Timer 1 Hgh byte latch (& reset IRQ flag)
8         Timer 2 Low byte counter (& latch)
9         Timer 2 Hgh byte counter
A         Shift Register
B         Aux Control Register
C         Peripheral Control Register
D         Interrupt Flag Register
E         Interrupt Enable Register
F         Output Register A (no handshake)

bit 6 of ACR:
0: Timed interrupt each time Timer 1 is loaded (one shot)
1: Continuous interrupts (free running)

bit 7 enables PB7 (bit 6 controls output type); we don't drive PB7.

Timing:  Writing the T1 high byte loads the counter from the latch.  The
counter then decrements once per PHI2 clock; the flag is set when it rolls
over from 0 to $FFFF (N + 1 clocks after the load).  In free running mode the
counter reloads from the latch on the next clock, which makes the period
N + 2 clocks.
*/


V6522VIA::V6522VIA()
{
	Reset();
}


void V6522VIA::Reset(void)
{
	uint8_t savedID = id;
	memset(this, 0, sizeof(V6522VIA));
	id = savedID;

	// Port pins nothing is driving read as high (pulled up)
	inb = 0xFF;
	ina = 0xFF;
	timer1counter = 0xFFFF;
	timer2counter = 0xFFFF;
}


void V6522VIA::SetFlag(uint8_t mask)
{
	ifr |= (mask & 0x7F);
}


void V6522VIA::ClearFlag(uint8_t mask)
{
	ifr &= ~(mask & 0x7F);
}


uint8_t V6522VIA::Read(uint8_t regNum)
{
	switch (regNum & 0x0F)
	{
	case 0x00:
		// N.B.: A real 6522 also clears CB1/CB2 here, but the speech chips'
		// flags live in these bits and the AY music code hammers the ports,
		// so doing that would eat speech interrupts.  The flags are cleared by
		// the speech chip writes and by writing to the IFR instead.
		// Output pins read back what we wrote; input pins what's out there.
		return (orb & ddrb) | (inb & ~ddrb);

	case 0x01:
		return (ora & ddra) | (ina & ~ddra);

	case 0x02:
		return ddrb;

	case 0x03:
		return ddra;

	case 0x04:
		ifr &= ~VIA_IRQ_T1;
		return (uint8_t)(timer1counter & 0xFF);

	case 0x05:
		return (uint8_t)((timer1counter >> 8) & 0xFF);

	case 0x06:
		return timer1latch & 0xFF;

	case 0x07:
		return (timer1latch >> 8) & 0xFF;

	case 0x08:
		ifr &= ~VIA_IRQ_T2;
		return (uint8_t)(timer2counter & 0xFF);

	case 0x09:
		return (uint8_t)((timer2counter >> 8) & 0xFF);

	case 0x0A:
		return sr;

	case 0x0B:
		return acr;

	case 0x0C:
		return pcr;

	case 0x0D:
		return (ifr & 0x7F) | (ifr & ier & 0x7F ? 0x80 : 0);

	case 0x0E:
		return ier | 0x80;

	case 0x0F:
		return (ora & ddra) | (ina & ~ddra);
	}

	return 0;
}


void V6522VIA::Write(uint8_t regNum, uint8_t byte)
{
	switch (regNum & 0x0F)
	{
	case 0x00:
		orb = byte;
		break;

	case 0x01:
		ora = byte;
		break;

	case 0x02:
		ddrb = byte;
		break;

	case 0x03:
		ddra = byte;
		break;

	case 0x04:
	case 0x06:
		// Only the latch is written; the counter isn't affected
		timer1latch = (timer1latch & 0xFF00) | byte;
		break;

	case 0x05:
		timer1latch = (timer1latch & 0x00FF) | (((uint16_t)byte) << 8);
		timer1counter = timer1latch;
		ifr &= ~VIA_IRQ_T1;
		t1Armed = true;
		break;

	case 0x07:
		timer1latch = (timer1latch & 0x00FF) | (((uint16_t)byte) << 8);
		ifr &= ~VIA_IRQ_T1;
		break;

	case 0x08:
		timer2latchLow = byte;
		break;

	case 0x09:
		timer2counter = (((uint16_t)byte) << 8) | timer2latchLow;
		ifr &= ~VIA_IRQ_T2;
		t2Armed = true;
		break;

	case 0x0A:
		sr = byte;
		break;

	case 0x0B:
		acr = byte;
		break;

	case 0x0C:
		pcr = byte;
		break;

	case 0x0D:
		// Writing a 1 to a bit clears that flag
		ifr &= ~(byte & 0x7F);
		break;

	case 0x0E:
		if (byte & 0x80)
			// Setting bits in the IER
			ier |= (byte & 0x7F);
		else
			// Clearing bits in the IER
			ier &= ~(byte & 0x7F);

		break;

	case 0x0F:
		ora = byte;
		break;
	}
}


bool V6522VIA::Run(uint16_t cycles)
{
	// Timer 1
	timer1counter -= cycles;

	if (timer1counter < 0)
	{
		if (acr & 0x40)
		{
			// Free running: flag every N + 2 clocks, reloading from the latch
			// (loop in case we ran for more than one whole period)
			while (timer1counter < 0)
			{
				ifr |= VIA_IRQ_T1;
				timer1counter += (int32_t)timer1latch + 2;
			}
		}
		else
		{
			if (t1Armed)
			{
				ifr |= VIA_IRQ_T1;
				t1Armed = false;
			}

			// The counter keeps running, wrapping around from $0000 to $FFFF
			timer1counter &= 0xFFFF;
		}
	}

	// Timer 2 (one shot "timed interrupt" mode only; pulse counting isn't
	// used by anything on a Mockingboard)
	timer2counter -= cycles;

	if (timer2counter < 0)
	{
		if (t2Armed)
		{
			ifr |= VIA_IRQ_T2;
			t2Armed = false;
		}

		timer2counter &= 0xFFFF;
	}

	return IrqActive();
}

