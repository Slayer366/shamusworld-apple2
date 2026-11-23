//
// Virtual AY-3-8910 Emulator
//
// by James Hammons
// (C) 2018 Underground Software
//
// This was written mainly from the General Instruments datasheet for the 8910
// part, with the quirks of the real chip (period 0 acting as period 1, the
// 17-bit noise LFSR, the 16-step shared envelope generator and the measured
// DAC curve) taken from what's known about the actual silicon.
//
// How the chip is modelled:
//
// The AY divides its input clock (the Apple II's 1.0205 MHz PHI2, on the
// Mockingboard) by 8 to make a "tick".  Everything runs from that tick:
//
//   Tone:     a counter counts ticks and flips the square wave whenever it
//             reaches the 12-bit period (so f = clock / (16 * period)).
//   Noise:    the noise counter flips a prescaler every time it reaches the
//             5-bit period; the LFSR is shifted on every other flip (so the
//             shift rate is clock / (16 * period)).
//   Envelope: the envelope position steps every 2 * EP ticks, so a 16 step
//             ramp takes 256 * EP clocks.
//
// The raw output changes only on tick boundaries, so we integrate it exactly
// across each host sample period (a box filter) rather than point sampling
// it.  That's what kills the harsh aliasing you get from high-pitched square
// waves and from fast envelope "buzzer" bass notes when point sampling at
// 48 kHz.
//

#include "vay8910.h"

#include <string.h>		// for memset()
#include "log.h"
#include "sound.h"


// AY-3-8910 register IDs
enum { AY_AFINE = 0, AY_ACOARSE, AY_BFINE, AY_BCOARSE, AY_CFINE, AY_CCOARSE,
	AY_NOISEPER, AY_ENABLE, AY_AVOL, AY_BVOL, AY_CVOL, AY_EFINE, AY_ECOARSE,
	AY_ESHAPE, AY_PORTA, AY_PORTB };

// Number of CPU clocks per chip tick
#define AY_CLOCKS_PER_TICK 8.0

// Which bits of each register are actually implemented
static const uint8_t regMask[16] = {
	0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF,
	0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF };

// Measured AY-3-8910 DAC output levels (relative to full scale), as used by
// MAME.  The curve is quite a bit steeper at the bottom than a simple 3 dB
// per step ladder.  Define AY_USE_3DB_CURVE to get the old behavior back.
static const float measuredVolume[16] = {
	0.0000f, 0.0137f, 0.0205f, 0.0291f, 0.0423f, 0.0618f, 0.0847f, 0.1369f,
	0.1691f, 0.2647f, 0.3527f, 0.4499f, 0.5704f, 0.6873f, 0.8482f, 1.0000f };

// Class variable instantiation/initialization
float VAY_3_8910::maxVolume = 8192.0f;
float VAY_3_8910::normalizedVolume[16];

bool logAYInternal = false;


VAY_3_8910::VAY_3_8910()
{
#ifdef AY_USE_3DB_CURVE
	float level = 1.0f;

	for(int i=15; i>=0; i--)
	{
		normalizedVolume[i] = level;
		level /= 1.4125375446228;	// 10.0 ^ (3.0 / 20.0) = 3 dB
	}

	// In order to get a scale that goes from 0 to 1 smoothly, we renormalize
	// our volumes so that volume[0] is actually 0, and volume[15] is 1.
	// Basically, we're sliding the curve down the Y-axis so that volume[0]
	// touches the X-axis, then stretching the result so that it fits into the
	// interval (0, 1).
	float vol0 = normalizedVolume[0];
	float vol15 = normalizedVolume[15] - vol0;

	for(int i=0; i<16; i++) {
		normalizedVolume[i] = (normalizedVolume[i] - vol0) / vol15;
	}
#else
	for(int i=0; i<16; i++) {
		normalizedVolume[i] = measuredVolume[i];
	}
#endif

	Reset();
}


void VAY_3_8910::Reset(void)
{
	// The data bus and chip ID belong to whatever is attached to the chip,
	// not the chip itself, so they survive a RESET
	uint8_t savedData = data;
	uint8_t savedID = id;

	memset(this, 0, sizeof(struct VAY_3_8910));
	data = savedData;
	id = savedID;
	prng = 1;							// Set correct PRNG seed
	noiseOut = false;
	cyclesToTick = AY_CLOCKS_PER_TICK;
	envRising = false;
	// Tone outputs idle high would give a DC step on the very first note; the
	// real chip powers up with them in an undefined state.  Low is fine.
}


void VAY_3_8910::WriteControl(uint8_t value)
{
	// Bit 2 is RESET (active low), bit 1 is BDIR, bit 0 is BC1.  BC2 is tied
	// high on the Mockingboard, so the modes are:
	//   BDIR BC1
	//    0    0   inactive
	//    0    1   read from PSG
	//    1    0   write to PSG
	//    1    1   latch address
	if ((value & 0x04) == 0)
	{
		Reset();
		return;
	}

	switch (value & 0x03)
	{
	case 0x03:
		regLatch = data;
		break;
	case 0x02:
		SetRegister();
		break;
	default:
		break;
	}
}


void VAY_3_8910::WriteData(uint8_t value)
{
	data = value;
}


uint8_t VAY_3_8910::ReadRegister(void)
{
	if (regLatch > 0x0F) {
		return 0x00;
	}

	// The I/O ports aren't connected to anything on the Mockingboard (they
	// read back as inputs, i.e., pulled high).
	if (regLatch >= AY_PORTA) {
		return 0xFF;
	}

	return regs[regLatch];
}


void VAY_3_8910::SetRegister(void)
{
	// Selecting a register above $0F means writes go nowhere
	if (regLatch > 0x0F) {
		return;
	}

	uint8_t value = data & regMask[regLatch];
	regs[regLatch] = value;

	if (regLatch == AY_ESHAPE)
	{
		// Writing the shape register (re)starts the envelope.  It does *not*
		// happen when a volume register is written, even if that register's
		// envelope bit is set; that was the cause of a lot of buzzing when
		// a player re-wrote its volume registers every frame.
		envCount = 0;
		envPos = 0;
		envRising = (value & 0x04) != 0;
		envHolding = false;
		envHoldLevel = 0;
	}

	UpdateLevel();
}


//
// Recalculate the instantaneous output level of all three voices
//
void VAY_3_8910::UpdateLevel(void)
{
	uint8_t envVol;

	if (envHolding) {
		envVol = envHoldLevel;
	} else {
		envVol = (envRising ? envPos : 15 - envPos);
	}

	int32_t level = 0;

	for(int i=0; i<3; i++)
	{
		bool toneDisabled  = (regs[AY_ENABLE] & (1 << i)) != 0;
		bool noiseDisabled = (regs[AY_ENABLE] & (8 << i)) != 0;

		// Real chip: output = (tone OR tone-disable) AND (noise OR noise-
		// disable).  With both disabled the output is just held high, which
		// is how "digital" samples are played through the volume registers.
		bool bit = (toneState[i] || toneDisabled) && (noiseOut || noiseDisabled);

		uint8_t v = regs[AY_AVOL + i];
		uint8_t vol = (v & 0x10 ? envVol : (v & 0x0F));
		int32_t amp = (int32_t)(normalizedVolume[vol] * maxVolume);

		// Each voice swings around zero (+/- half its level) rather than
		// between zero and its level.  The Mockingboard's output is AC
		// coupled, so the average level of a voice never reaches the speakers.
		// Treating it as unipolar made every volume change shift the DC level
		// of the whole mix, which turned each decaying drum hit into a big
		// sub-audio swell (heard as the sound drifting away and coming back).
		level += (bit ? amp : -amp) / 2;
	}

	curLevel = level;
}


//
// Advance the chip by one tick (CPU clock / 8)
//
void VAY_3_8910::Tick(void)
{
	// Tone generators.  Period 0 acts like period 1.
	for(int i=0; i<3; i++)
	{
		uint16_t period = regs[i * 2] | (regs[(i * 2) + 1] << 8);

		if (period == 0) {
			period = 1;
		}

		toneCount[i]++;

		if (toneCount[i] >= period)
		{
			toneCount[i] = 0;
			toneState[i] = !toneState[i];
		}
	}

	// Noise generator.  The LFSR is shifted every other time the counter
	// rolls over, which makes the shift rate clock / (16 * period).
	uint8_t noisePeriod = regs[AY_NOISEPER];

	if (noisePeriod == 0) {
		noisePeriod = 1;
	}

	noiseCount++;

	if (noiseCount >= noisePeriod)
	{
		noiseCount = 0;
		noisePrescale = !noisePrescale;

		if (!noisePrescale)
		{
			// From MAME's AY-3-8910: a 17-bit LFSR with taps on bits 0 and 3
			// (Galois form); the output is bit 0 *after* the shift.
			if (prng & 0x00001)
				prng ^= 0x24000;

			prng >>= 1;
			noiseOut = (prng & 1) != 0;
		}
	}

	// Envelope generator.  One step every 2 * EP ticks (EP of 0 acts as 1).
	if (!envHolding)
	{
		uint32_t envPeriod = regs[AY_EFINE] | (regs[AY_ECOARSE] << 8);

		// Unlike tone/noise periods, envelope period zero is half of period
		// one on the AY-3-8910: one chip tick per envelope step, not two.
		uint32_t envStepTicks = envPeriod ? (envPeriod * 2) : 1;

		envCount++;

		if (envCount >= envStepTicks)
		{
			envCount = 0;
			envPos++;

			if (envPos >= 16)
			{
				uint8_t shape = regs[AY_ESHAPE];
				envPos = 0;

				if (!(shape & 0x08))
				{
					// Continue = 0: one ramp, then silence
					envHolding = true;
					envHoldLevel = 0;
				}
				else if (shape & 0x01)
				{
					// Hold: stay at the end value of the ramp or, if
					// Alternate is set, at its start value
					bool endHigh = envRising;

					if (shape & 0x02) {
						endHigh = !endHigh;
					}

					envHolding = true;
					envHoldLevel = (endHigh ? 15 : 0);
				}
				else if (shape & 0x02)
				{
					// Alternate: reverse the direction of the ramp.  The
					// level at the boundary is repeated for one step, just
					// like the real chip.
					envRising = !envRising;
				}
				// else: simply repeat the same ramp
			}
		}
	}

	UpdateLevel();
}


//
// Generate one sample and quit.  The return value is the average of the
// chip's output over the sample period (so it's band-limited).
//
int32_t VAY_3_8910::GetSample(void)
{
	// Number of CPU cycles each host sample covers
	const double window = APPLE2_CPU_CLOCK_HZ / (double)SAMPLE_RATE;

	double remaining = window;
	double sum = 0.0;

	while (remaining > 0.0)
	{
		if (cyclesToTick <= remaining)
		{
			sum += cyclesToTick * (double)curLevel;
			remaining -= cyclesToTick;
			cyclesToTick = AY_CLOCKS_PER_TICK;
			Tick();
		}
		else
		{
			sum += remaining * (double)curLevel;
			cyclesToTick -= remaining;
			remaining = 0.0;
		}
	}

	int32_t sample = (int32_t)((sum / window) + 0.5);

	if (logAYInternal)
	{
		WriteLog("    (%d) State A,B,C: %s %s %s, Sample: %d, P: $%X, $%X, $%X\n", id,
			(toneState[0] ? "1" : "0"), (toneState[1] ? "1" : "0"), (toneState[2] ? "1" : "0"),
			sample, regs[0] | (regs[1] << 8), regs[2] | (regs[3] << 8), regs[4] | (regs[5] << 8));
	}

	return sample;
}
