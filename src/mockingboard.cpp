//
// Mockingboard support
//
// by James Hammons
// (C) 2018 Underground Software
//
// NOTES:
// bit 7 of the address = chip select (VIA/AY chip 1 versus VIA/AY chip 2)
//         0 = Left, 1 = Right
//
// Reg. B is connected to BC1, BDIR, RST' (bits 0, 1, 2)
//
// Address map (offsets within the slot's $Cn00 page):
//   $00-$0F  6522 #1 (drives the left AY)
//   $40-$47  SSI-263 speech chip (its A/!R goes to CA1 of 6522 #2)
//   $80-$8F  6522 #2 (drives the right AY, and the SC-01 on its port B)
//
// Both 6522s' IRQ lines are wired to the 6502's IRQ line (the board never
// touches NMI).  The SSI-263's interrupt comes through the second 6522 and
// must generate an IRQ, so the second 6522 can't be an NMI source.
//

#include "mockingboard.h"
#include <string.h>
#include "apple2.h"
#include "mmu.h"
#include "ssi263.h"
#include "log.h"
#include "mousecard.h"


MOCKINGBOARD mb[MB_MAX_BOARDS];
static bool boardInstalled[MB_MAX_BOARDS] = { false, false };

// Recent Mockingboard register activity keeps disk turbo off (so music keeps
// its tempo).  An idle board does not hold turbo back.
static uint64_t lastMBActivityCycle = 0;
static bool mbActivitySeen = false;
static const uint64_t MB_ACTIVITY_TIMEOUT = 102048;	// 0.1 seconds at 1.0204832 MHz

// A Mockingboard can keep producing music for a long time without another
// VIA write. Recent-write detection alone therefore cannot decide whether
// disk turbo is safe: it would discard audio while the AY oscillators keep
// running from their previously programmed registers.
static bool AYHasAudibleOutput(const VAY_3_8910 &ay)
{
	const uint8_t mixer = ay.regs[7];

	for (int channel = 0; channel < 3; channel++)
	{
		const uint8_t volume = ay.regs[8 + channel] & 0x1F;
		if (volume == 0) {
			continue;
		}

		const bool toneEnabled = (mixer & (1 << channel)) == 0;
		const bool noiseEnabled = (mixer & (1 << (channel + 3))) == 0;
		if (toneEnabled || noiseEnabled) {
			return true;
		}
	}

	return false;
}

// Tags the Mockingboard section of a save state so that an older save state
// (which has a different layout) gets ignored instead of being misread.
static const char mbStateTag[4] = { 'M', 'B', '0', '5' };

static void NoteMBActivity(void)
{
	lastMBActivityCycle = mainCPU.clock;
	mbActivitySeen = true;
}

bool MBIsActive(void)
{
	// Speech that's in progress counts as well.
	if (SpeechIsActive()) {
		return true;
	}

	// AY tone/noise generators continue running between register writes.
	// Treat an enabled voice with non-zero volume as active even if the music
	// player has not touched the VIA in the last 100 ms. Otherwise disk turbo
	// discards the generated samples and the music (and speaker mix) repeatedly
	// fades out and returns when the next register write happens.
	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
		if (boardInstalled[board] && (AYHasAudibleOutput(mb[board].ay[0]) || AYHasAudibleOutput(mb[board].ay[1]))) {
			return true;
		}
	}

	return mbActivitySeen && ((mainCPU.clock - lastMBActivityCycle) < MB_ACTIVITY_TIMEOUT);
}


//
// Drive the CPU's IRQ line from the 6522s.  This is a level: if a chip is
// still asking for service after the handler has run, the 6502 will be
// interrupted again.
//
static uint32_t mbPending = 0;		// CPU cycles not yet applied to the 6522s
static uint32_t mbHorizon = 32768;	// Flush when mbPending reaches this
static bool mbIrqLevel = false;		// Last computed 6522 IRQ level (all boards)
static const uint32_t MB_MAX_BATCH = 32768;	// Keeps a batch inside Run()'s uint16_t

// Cycles until the earliest event that could set an IFR bit on its own
static uint32_t ViaCyclesToEvent(const V6522VIA & via)
{
//	if (mb[0].via[0].IrqActive() || mb[0].via[1].IrqActive())
//	bool irq = false;
	uint32_t h = MB_MAX_BATCH;

	// Timer 1 flags on underflow when free running, or when armed (one shot)
	if ((via.acr & 0x40) || via.t1Armed)
	{
		int32_t c = via.timer1counter + 1;
		h = (c < 1 ? 1 : ((uint32_t)c < h ? (uint32_t)c : h));
	}

	if (via.t2Armed)
	{
		int32_t c = via.timer2counter + 1;
		h = (c < 1 ? 1 : ((uint32_t)c < h ? (uint32_t)c : h));
	}

	return h;
}

static void MBRecalcHorizon(void)
{
	uint32_t h = MB_MAX_BATCH;

	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
//		if (boardInstalled[board] && (mb[board].via[0].IrqActive() || mb[board].via[1].IrqActive()))
//			irq = true;
		if (!boardInstalled[board]) {
			continue;
		}

		for (int chip = 0; chip < 2; chip++)
		{
			uint32_t e = ViaCyclesToEvent(mb[board].via[chip]);
			if (e < h) {
				h = e;
			}
		}
	}
mbHorizon = h;
}

// Bring the 6522s up to date with the CPU
static void MBSync(void)
{
	if (mbPending == 0) {
		return;
 	}

	uint16_t cycles = (uint16_t)mbPending;
	mbPending = 0;

	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
		if (!boardInstalled[board]) {
			continue;
		}

		mb[board].via[0].Run(cycles);
		mb[board].via[1].Run(cycles);
	}
}

//
// Drive the CPU's IRQ line from the 6522s.  This is a level: if a chip is
// still asking for service after the handler has run, the 6502 will be
// interrupted again.
//
static void ApplyIRQ(bool mbIrq)
{
	// The Mouse Card shares the IRQ line
	bool irq = mbIrq || MouseCardIRQActive();

	if (irq) {
		mainCPU.cpuFlags |= V65C02_ASSERT_LINE_IRQ;
	} else {
		mainCPU.cpuFlags &= ~V65C02_ASSERT_LINE_IRQ;
	}
}

// Recompute the 6522 IRQ level from the chips' flags, then drive the line
static void UpdateIRQ(void)
{
	bool irq = false;

	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
		if (boardInstalled[board] && (mb[board].via[0].IrqActive() || mb[board].via[1].IrqActive())) {
			irq = true;
		}
	}

	mbIrqLevel = irq;
	ApplyIRQ(irq);
}

void MBRecomputeIRQ(void)
{
	UpdateIRQ();
}

void MBReset(void)
{
	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
		// (The chip ids are only used for logging: 0/1 = first board's chips,
		// 2/3 = second board's)
		mb[board].via[0].id = (board * 2) + 0;
		mb[board].via[1].id = (board * 2) + 1;
		mb[board].ay[0].id = (board * 2) + 0;
		mb[board].ay[1].id = (board * 2) + 1;
		mb[board].via[0].Reset();
		mb[board].via[1].Reset();
		mb[board].ay[0].Reset();
		mb[board].ay[1].Reset();
	}
	SpeechReset();
	mbPending = 0;

	// This activity timestamp only suppresses disk turbo; it belongs to the
	// host execution session, not the emulated VIA/AY state.
	lastMBActivityCycle = 0;
	mbActivitySeen = false;
	MBRecalcHorizon();
	UpdateIRQ();
}


//
// Push the state of a 6522's port lines to its AY-3-8910
//
static void UpdateAY(int board, int chipNum)
{
	V6522VIA & via = mb[board].via[chipNum];
	VAY_3_8910 & ay = mb[board].ay[chipNum];
	uint8_t control = via.orb & via.ddrb;

	ay.WriteData(via.ora & via.ddra);

	// If the AY is being read, it drives the bus and the 6522 sees it
	if ((control & 0x07) == 0x05)
		via.ina = ay.ReadRegister();
	else
		via.ina = 0xFF;

	ay.WriteControl(control);
}


// The SC-01 is on a 6522 whose PCR is set up for the Votrax handshake ($B0) and
// whose port B phoneme lines (bits 0-5) are outputs.  Programs differ on the
// other two bits (e.g. ZooMaster sets DDRB to $FF, Ape Escape to $BF), so only the
// phoneme bits are required.  The AY-3-8910 only needs DDRB bits 0-2, and never
// uses a PCR of $B0, so there's no confusing the two.
static bool IsSC01Mode(const V6522VIA & via)
{
	return (via.pcr == 0xB0) && ((via.ddrb & 0x3F) == 0x3F);
}


static void MBWrite(int board, int chipNum, uint8_t reg, uint8_t byte)
{
	NoteMBActivity();
	MBSync();
	V6522VIA & via = mb[board].via[chipNum];
	via.Write(reg, byte);

	switch (reg & 0x0F)
	{
	case 0x00:
		// A 6522 with all of port B as outputs and PCR set up for handshake
		// is feeding an SC-01 rather than an AY-3-8910
		if (IsSC01Mode(via))
		{
			SC01Write(board, chipNum, via.orb);
			break;
		}

		UpdateAY(board, chipNum);
		break;
	case 0x01:
	case 0x02:
		// DDRB changes whether the AY control pins are inputs or outputs.
		// In SC-01 mode, DDRB is part of the interface-detection condition;
		// do not accidentally send the same write to the AY.
		if (!IsSC01Mode(via)) {
			UpdateAY(board, chipNum);
		}
		break;
	case 0x0F:
	case 0x03:
		// Port A is the AY's data bus
		mb[board].ay[chipNum].WriteData(via.ora & via.ddra);
		break;
	}

	MBRecalcHorizon();
	UpdateIRQ();
}


static uint8_t MBRead(int board, int chipNum, uint8_t reg)
{
	NoteMBActivity();
	MBSync();
	uint8_t value = mb[board].via[chipNum].Read(reg);

	// Reading registers can clear interrupt flags and restart timers
	MBRecalcHorizon();
	UpdateIRQ();
	return value;
}


void MBRun(uint16_t cycles)
{
	// The Apple's RESET line goes to every card in the slots
	if (mainCPU.cpuFlags & V65C02_ASSERT_LINE_RESET) {
		MBReset();
	}

	if (!boardInstalled[0] && !boardInstalled[1])
	{
		// Nothing to run, but the Mouse Card still shares the IRQ line
		ApplyIRQ(false);
		return;
	}

	// The speech chips only need attention while a phoneme is playing.  When
	// one finishes it raises a flag on a 6522, so the IRQ level is recomputed
	if (SpeechIsActive())
	{
		SpeechRun(cycles);
		UpdateIRQ();
	}

	mbPending += cycles;

	if (mbPending >= mbHorizon)
	{
		MBSync();
		MBRecalcHorizon();
		UpdateIRQ();
		return;
	}

	// The 6522 IRQ level wouldn't have changed since it was last computed, but
	// the Mouse Card's can, so that's still re-evaluated.
	ApplyIRQ(mbIrqLevel);
}


bool MBSaveState(FILE * file)
{
	MBSync();
	fwrite(mbStateTag, 1, sizeof(mbStateTag), file);
	fwrite(&mb[0], 1, sizeof(struct MOCKINGBOARD), file);
	fwrite(&mb[1], 1, sizeof(struct MOCKINGBOARD), file);
//	fwrite(&speech, 1, sizeof(speech), file);
	fwrite(speech, 1, sizeof(speech), file);
	return !ferror(file);
}


bool MBLoadState(FILE * file)
{
	char tag[4] = { 0, 0, 0, 0 };

	if ((fread(tag, 1, sizeof(tag), file) != sizeof(tag)) || (memcmp(tag, mbStateTag, sizeof(tag)) != 0))
	{
		// Reject old, truncated, or incompatible state data without changing the live board.
		WriteLog("MB: Save state has no compatible Mockingboard data.\n");
//		MBReset();
		return false;
	}

//	if (fread(&mb[0], 1, sizeof(struct MOCKINGBOARD), file));
//	if (fread(&mb[1], 1, sizeof(struct MOCKINGBOARD), file));
////if (fread(&speech, 1, sizeof(speech), file));
//	if (fread(speech, 1, sizeof(speech), file));
	MOCKINGBOARD loaded[MB_MAX_BOARDS];
	decltype(speech) loadedSpeech;
	if (fread(&loaded[0], 1, sizeof(loaded[0]), file) != sizeof(loaded[0]) ||
		fread(&loaded[1], 1, sizeof(loaded[1]), file) != sizeof(loaded[1]) ||
		fread(loadedSpeech, 1, sizeof(speech), file) != sizeof(speech))
	{
		return false;
	}
	memcpy(mb, loaded, sizeof(mb));
	memcpy(speech, loadedSpeech, sizeof(speech));
	mbPending = 0;
	MBRecalcHorizon();
	UpdateIRQ();
	return true;
}


static bool IsSpeechAddress(uint16_t address)
{
	uint8_t offset = address & 0xFF;
	return (offset >= 0x40) && (offset <= 0x47);
}


// Each board needs its own pair of slot handlers (the MMU's handler interface
// doesn't pass a context along), so they're templates on the board number.
template <int BOARD> static uint8_t SlotPageR(uint16_t address)
{
	if (IsSpeechAddress(address))
	{
		NoteMBActivity();
//		return SSI263Read(address & 0x07);
//		return SSI263Read(BOARD, address & 0x07);
		MBSync();
		uint8_t value = SSI263Read(BOARD, address & 0x07);
		UpdateIRQ();	// A read can clear the 6522 flag it raised
		return value;
	}

	uint8_t regNum = address & 0x0F;
	uint8_t chipNum = (address & 0x80) >> 7;

//	return MBRead(chipNum, regNum);
	return MBRead(BOARD, chipNum, regNum);
}


template <int BOARD> static void SlotPageW(uint16_t address, uint8_t byte)
{
	if (IsSpeechAddress(address))
	{
		NoteMBActivity();
		MBSync();
//		SSI263Write(address & 0x07, byte);
		SSI263Write(BOARD, address & 0x07, byte);
		MBRecalcHorizon();
		UpdateIRQ();
		return;
	}

	uint8_t regNum = address & 0x0F;
	uint8_t chipNum = (address & 0x80) >> 7;

//	MBWrite(chipNum, regNum, byte);
	MBWrite(BOARD, chipNum, regNum, byte);
}


//
// Get one sample from every AY chip of every installed board.  The first AY
// chip of each board goes to the left channel and the second to the right.
// (Uninstalled boards cost nothing.)
//
void MBGetSamples(int32_t * left, int32_t * right)
{
	int32_t l = 0, r = 0;

	for (int board = 0; board < MB_MAX_BOARDS; board++)
	{
		if (!boardInstalled[board]) {
			continue;
		}

		l += mb[board].ay[0].GetSample();
		r += mb[board].ay[1].GetSample();
	}

	*left = l;
	*right = r;
}


bool MBInstalled(void)
{
	return boardInstalled[0] || boardInstalled[1];
}

void InstallMockingboard(uint8_t slot, int board)
{
//	SlotData mbDevice = { 0, 0, SlotPageR, SlotPageW, 0, 0 };
	if ((board < 0) || (board >= MB_MAX_BOARDS)) {
		return;
	}

	SlotData mbDevice = { 0, 0, (board == 0 ? SlotPageR<0> : SlotPageR<1>), (board == 0 ? SlotPageW<0> : SlotPageW<1>), 0, 0 };
	InstallSlotHandler(slot, &mbDevice);
	boardInstalled[board] = true;
	MBReset();
}
