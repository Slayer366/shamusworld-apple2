//
// Apple Mouse Interface Card support
//
// See mousecard.h for an overview of how this works.
//
// Firmware interface references: the AppleMouse II card documentation and Apple
// Technical Note "Apple IIe #7"-style slot conventions; i.e., the documented
// $Cn05/$Cn07/$Cn0B/$Cn0C/$CnFB signature, the entry point table at $Cn12-$Cn1A,
// and the "screen holes" at $0478+n/$04F8+n/$0578+n/$05F8+n/$06F8+n/$0778+n.
//

#include "mousecard.h"

#include <atomic>
#include <stdio.h>
#include <string.h>
#include "apple2.h"
#include "log.h"
#include "mmu.h"

// Mode byte bits (SETMOUSE)
#define MODE_MOUSE_ON		0x01
#define MODE_MOVE_IRQ		0x02
#define MODE_BUTTON_IRQ		0x04
#define MODE_VBL_IRQ		0x08
#define MODE_VALID_MASK		0x0F

// Status byte bits (READMOUSE/SERVEMOUSE)
#define STATUS_BUTTON_DOWN	0x80
#define STATUS_WAS_DOWN		0x40
#define STATUS_MOVED		0x20
#define STATUS_IRQ_VBL		0x08
#define STATUS_IRQ_BUTTON	0x04
#define STATUS_IRQ_MOVE		0x02

// The trap registers the firmware stubs write to (offsets into $C0n0-$C0nF)
enum
{
	TRAP_SETMOUSE = 0,
	TRAP_SERVEMOUSE,
	TRAP_READMOUSE,
	TRAP_CLEARMOUSE,
	TRAP_POSMOUSE,
	TRAP_CLAMPMOUSE,
	TRAP_HOMEMOUSE,
	TRAP_INITMOUSE,
	TRAP_TIMEDATEMOUSE,
	TRAP_BASICIO,				// $Cn00 PR#/IN# character I/O
	TRAP_RESTORECSW,			// End of an input line: give CSW back
	TRAP_RESULT = 0x0F			// Reading this returns the carry result of the last call
};

#define DEFAULT_CLAMP_MAX	1023

// Per-card state.  Plain old data so that it can be written to a save state.
struct CardState
{
	uint8_t installed;
	uint8_t mode;
	uint8_t result;				// 0 = carry clear, 1 = carry set
	uint8_t prevButton;			// Button state at the last read/serve
	uint8_t lastButtonIRQ;		// Button state at the last frame check
	uint8_t pendVBL, pendButton, pendMove;
	uint8_t latched;			// Position is tracking relative movement
	uint8_t inPos, inLen;		// BASIC input line being handed out
	uint8_t cswSaved;			// Nonzero while CSW is pointing at our silent output routine
	uint8_t savedCSW[2];
	char inBuf[24];
	int32_t minX, maxX, minY, maxY;
	int32_t lastX, lastY;		// Position at the last read/serve
	int32_t lastIRQX, lastIRQY;	// Position at the last frame check
	int32_t latchX, latchY;		// The card's current position
	int32_t lastHostX, lastHostY;	// Host pointer position when we last looked
	uint32_t anchorAge;			// Frames since the software last set the position
};

static CardState cards[8];
static uint8_t firmware[8][256];		// One page per slot (the slot is baked in)
static uint8_t installedSlots = 0;			// Bit mask
static bool irqActive = false;

// Host side input.  Written by the event thread, read by the CPU thread.
static std::atomic<int> hostX(0), hostY(0);
static std::atomic<int> hostMaxX(1), hostMaxY(1);
static std::atomic<bool> hostButton(false);
static std::atomic<bool> mouseOn(false);
static std::atomic<bool> relativeWanted(false);

static const char stateTag[4] = { 'M', 'C', 'R', '3' };


//
// Build the card's 256 byte firmware page for a slot.
//
// Software finds the card by its signature bytes and calls the documented entry
// points, which are tiny 65C02 stubs that poke the card's I/O space ($C0n0-$C0nF)
// so that the emulator can do the work.  Each slot gets its own copy of the page
// with the slot's I/O addresses baked in, so the stubs don't depend on what the
// caller left in X and Y.  (Real firmware works out where it lives for itself,
// and software does count on that: GEOS calls SERVEMOUSE from its interrupt
// handler with X and Y set to unrelated values.)  A, X and Y all come back
// unchanged except for the carry result.
//
static void BuildFirmware(uint8_t slot)
{
	uint8_t * fw = firmware[slot];
	const uint16_t io = 0xC080 + (slot * 16);
	memset(fw, 0, 256);

	// $Cn00: BASIC character I/O entry (PR#n and IN#n end up here).  This is
	// written so that it doesn't depend on the V flag or on the 65C02:
	//   CLV / BVC $Cn80
	fw[0x00] = 0xB8;
	fw[0x01] = 0x50;
	fw[0x02] = 0x7D;

	// Generic firmware signature bytes
	fw[0x05] = 0x38;
	fw[0x07] = 0x18;
	fw[0x0B] = 0x01;
	fw[0x0C] = 0x20;			// Mouse device signature

	// Pascal 1.1 entry points (init/read/write/status) all go to "not supported"
	fw[0x0D] = fw[0x0E] = fw[0x0F] = fw[0x10] = 0x7C;

	// Documented entry point table
	for(int i=0; i<=TRAP_TIMEDATEMOUSE; i++)
		fw[0x12 + i] = 0x20 + (i * 10);

	// The stubs, 10 bytes apiece:
	//   STA $C0n0+f     ; poke the trap register for this call (A = the call's A)
	//   PHA
	//   LDA $C0nF       ; fetch the carry result
	//   LSR A           ; ...into the carry flag
	//   PLA             ; (doesn't touch carry)
	//   RTS
	for(int i=0; i<=TRAP_TIMEDATEMOUSE; i++)
	{
		uint8_t * p = &fw[0x20 + (i * 10)];
		*p++ = 0x8D; *p++ = (io + i) & 0xFF; *p++ = (io + i) >> 8;
		*p++ = 0x48;
		*p++ = 0xAD; *p++ = (io + TRAP_RESULT) & 0xFF; *p++ = (io + TRAP_RESULT) >> 8;
		*p++ = 0x4A;
		*p++ = 0x68;
		*p++ = 0x60;
	}

	// $Cn7C: Pascal "not supported": LDX #$03 / SEC / RTS
	fw[0x7C] = 0xA2;
	fw[0x7D] = 0x03;
	fw[0x7E] = 0x38;
	fw[0x7F] = 0x60;

	// $Cn80: BASIC I/O.  Save A/X/Y on the stack, trap into the emulator (which
	// looks at/changes the saved A to take the output character/return the input
	// character), then restore everything.
	uint8_t * p = &fw[0x80];
	*p++ = 0x48;				// PHA
	*p++ = 0x8A; *p++ = 0x48;	// TXA / PHA
	*p++ = 0x98; *p++ = 0x48;	// TYA / PHA
	*p++ = 0x8D; *p++ = (io + TRAP_BASICIO) & 0xFF; *p++ = (io + TRAP_BASICIO) >> 8;	// STA $C0n9
	*p++ = 0x68; *p++ = 0xA8;	// PLA / TAY
	*p++ = 0x68; *p++ = 0xAA;	// PLA / TAX
	*p++ = 0x68;				// PLA
	*p++ = 0x60;				// RTS

	// $Cn90: silent output routine.  While the card is handing a line of input to
	// GETLN, CSW points here so that GETLN's echo of the line doesn't end up on
	// the screen.  The carriage return that ends the line gives CSW back.
	//   CMP #$8D / BNE done / PHA / STA $C0nA / PLA / done: RTS
	p = &fw[0x90];
	*p++ = 0xC9; *p++ = 0x8D;
	*p++ = 0xD0; *p++ = 0x05;
	*p++ = 0x48;
	*p++ = 0x8D; *p++ = (io + TRAP_RESTORECSW) & 0xFF; *p++ = (io + TRAP_RESTORECSW) >> 8;
	*p++ = 0x68;
	*p++ = 0x60;

	// Mouse card ID byte
	fw[0xFB] = 0xD6;
}


//
// Screen hole access.  Real firmware reads/writes these with ordinary memory
// cycles, so we do the same.
//
static void PutHole(uint16_t base, uint8_t slot, uint8_t value)
{
	AppleWriteMem(base + slot, value);
}

static uint8_t GetHole(uint16_t base, uint8_t slot)
{
	return AppleReadMem(base + slot);
}

static void PutWord(uint16_t baseLo, uint16_t baseHi, uint8_t slot, int32_t value)
{
	PutHole(baseLo, slot, value & 0xFF);
	PutHole(baseHi, slot, (value >> 8) & 0xFF);
}

static int32_t GetWord(uint16_t baseLo, uint16_t baseHi, uint8_t slot)
{
	return GetHole(baseLo, slot) | (GetHole(baseHi, slot) << 8);
}

static int32_t Clamp(int32_t v, int32_t lo, int32_t hi)
{
	return (v < lo ? lo : (v > hi ? hi : v));
}


//
// Work out where the mouse is, in the card's coordinate system.
//
// A real mouse is a relative device, but software comes in two flavors.  Some
// (Mouse Paint, 8/16 Paint, Apple II Desktop...) just read the position and
// expect it to be where the pointer is, so by default the host pointer position
// is mapped (absolutely) onto the card's current clamp window and the Apple
// cursor lands under the host pointer whatever range the software asked for.
//
// Others (GEOS) read the position and then put it back with POSMOUSE/HOMEMOUSE
// every time, so that what they read is how far the mouse moved since.  For
// those, the position has to behave like a real mouse's counters: after
// POSMOUSE/HOMEMOUSE/CLEARMOUSE the position is what the software set, plus the
// distance the host pointer moves from then on (REL_COUNTS_PER_PIXEL counts for
// every pixel of host movement, clamped to the clamp window).  Software that asks
// for a huge clamp window (REL_BIG_RANGE or more) is always treated this way
// (and gets the host mouse captured, so that it never runs out of room to move).
// Snapping to the absolute pointer position after a POSMOUSE is what makes such
// software see wild jumps.  If the software stops repositioning the mouse for a
// while, we go back to the absolute mapping (so the cursor ends up under the
// pointer again).
//
#define REL_COUNTS_PER_PIXEL		1
#define REL_TIMEOUT_FRAMES			30
#define REL_BIG_RANGE				4096

static void GetPosition(CardState & c, int32_t & x, int32_t & y)
{
	int mx = hostMaxX.load(), my = hostMaxY.load();
//	int hx = Clamp(hostX.load(), 0, mx), hy = Clamp(hostY.load(), 0, my);
	int hx = hostX.load(), hy = hostY.load();

	// A clamp window far bigger than any screen means the software is using the
	// mouse as a relative device (GEOS asks for 0-32767 and works out the movement
	// from successive readings).  Mapping the pointer onto a range like that would
	// make every pixel of movement a jump of dozens of counts, so always track
	// movement for those.
	bool bigRange = ((c.maxX - c.minX) >= REL_BIG_RANGE) || ((c.maxY - c.minY) >= REL_BIG_RANGE);

	if (c.latched || bigRange)
	{
		if (!bigRange)
		{
			hx = Clamp(hx, 0, mx);
			hy = Clamp(hy, 0, my);
		}

		// Relative: add what the host pointer has moved since last time
		c.latchX = Clamp(c.latchX + ((hx - c.lastHostX) * REL_COUNTS_PER_PIXEL), c.minX, c.maxX);
		c.latchY = Clamp(c.latchY + ((hy - c.lastHostY) * REL_COUNTS_PER_PIXEL), c.minY, c.maxY);
	}
	else
	{
		// Absolute: scale the pointer position onto the clamp window
		hx = Clamp(hx, 0, mx);
		hy = Clamp(hy, 0, my);

		if (mx < 1) mx = 1;
		if (my < 1) my = 1;

		int64_t rangeX = c.maxX - c.minX, rangeY = c.maxY - c.minY;
		c.latchX = Clamp(c.minX + (int32_t)(((int64_t)hx * rangeX + (mx / 2)) / mx), c.minX, c.maxX);
		c.latchY = Clamp(c.minY + (int32_t)(((int64_t)hy * rangeY + (my / 2)) / my), c.minY, c.maxY);
	}

	c.lastHostX = hx;
	c.lastHostY = hy;
	x = c.latchX;
	y = c.latchY;
}

// Software set the position (POSMOUSE and friends): from here on, track the
// movement of the host pointer relative to it.  Movement since the last time
// we looked is kept, as a real mouse's counters would.
static void LatchPosition(CardState & c, int32_t x, int32_t y)
{
	if (!(c.mode & MODE_MOUSE_ON))
	{
		// Nobody's been keeping track of the pointer, don't count stale movement
		c.lastHostX = Clamp(hostX.load(), 0, hostMaxX.load());
		c.lastHostY = Clamp(hostY.load(), 0, hostMaxY.load());
	}

	c.latchX = Clamp(x, c.minX, c.maxX);
	c.latchY = Clamp(y, c.minY, c.maxY);
	c.latched = 1;
	//latchMoveCount = hostMoveCount.load();
	c.anchorAge = 0;
}

static void RecomputeActive(void)
{
	bool on = false;

	for(int s=1; s<8; s++)
	{
		if (cards[s].installed && (cards[s].mode & MODE_MOUSE_ON))
			on = true;
	}

	mouseOn.store(on);

	// Software using a huge clamp window wants a captured (relative) host mouse
	bool relative = false;

	for(int s=1; s<8; s++)
	{
		if (cards[s].installed && (cards[s].mode & MODE_MOUSE_ON) &&
			(((cards[s].maxX - cards[s].minX) >= REL_BIG_RANGE) || ((cards[s].maxY - cards[s].minY) >= REL_BIG_RANGE)))
			relative = true;
	}

	relativeWanted.store(relative);
}

static void ClearPending(CardState & c)
{
	c.pendVBL = c.pendButton = c.pendMove = 0;
}

static void UpdateIRQLine(void)
{
	irqActive = false;

	for(int s=1; s<8; s++)
	{
		if (cards[s].installed && (cards[s].pendVBL || cards[s].pendButton || cards[s].pendMove))
			irqActive = true;
	}

	if (irqActive)
		mainCPU.cpuFlags |= V65C02_ASSERT_LINE_IRQ;
}

static void ResetCard(CardState & c)
{
	c.mode = 0;
	c.result = 0;
	c.prevButton = 0;
	c.lastButtonIRQ = 0;
	ClearPending(c);
	c.latched = 0;
	c.minX = c.minY = 0;
	c.maxX = c.maxY = DEFAULT_CLAMP_MAX;
	c.lastX = c.lastY = c.lastIRQX = c.lastIRQY = 0;
	c.latchX = c.latchY = 0;
	c.lastHostX = c.lastHostY = 0;
	c.anchorAge = 0;
	c.inPos = c.inLen = 0;
	c.cswSaved = 0;
}

//
// Refresh the screen holes with the current position and button state.  This is
// what READMOUSE and SERVEMOUSE both boil down to; SERVEMOUSE also reports which
// kinds of interrupt were pending.
//
static void UpdateHoles(uint8_t slot, uint8_t irqBits)
{
	CardState & c = cards[slot];
	int32_t x, y;
	GetPosition(c, x, y);
	bool button = hostButton.load();

	uint8_t status = irqBits;

	if (button)
		status |= STATUS_BUTTON_DOWN;

	if (c.prevButton)
		status |= STATUS_WAS_DOWN;

	if ((x != c.lastX) || (y != c.lastY))
		status |= STATUS_MOVED;

	PutWord(0x0478, 0x0578, slot, x);
	PutWord(0x04F8, 0x05F8, slot, y);
	PutHole(0x0778, slot, status);

	c.prevButton = button ? 1 : 0;
	c.lastX = x;
	c.lastY = y;
}


//
// The firmware calls
//
static void DoSetMouse(uint8_t slot, uint8_t mode)
{
	CardState & c = cards[slot];

	// Legal modes: $00, or $01 with any combination of the three interrupt bits
	if ((mode & ~MODE_VALID_MASK) || ((mode & MODE_MOUSE_ON) == 0 && mode != 0))
	{
		c.result = 1;
		return;
	}

	bool turningOn = !(c.mode & MODE_MOUSE_ON) && (mode & MODE_MOUSE_ON);
	c.mode = mode;
	PutHole(0x07F8, slot, mode);

	if (turningOn)
	{
		// Start the interrupt tracking from what the pointer is doing right now, so
		// that there's no spurious movement/button interrupt right away.  The
		// READMOUSE state (the position and button the next read is compared with
		// for the "moved" and "was down" status bits) is deliberately left alone:
		// some software (Dazzle Draw) switches the mouse off and back on around
		// every single poll, and the change since its previous read has to survive
		// that or it never sees a button press or a drag.
		int32_t x, y;
		GetPosition(c, x, y);
		c.lastIRQX = x;
		c.lastIRQY = y;
		c.lastButtonIRQ = hostButton.load() ? 1 : 0;
	}

	if (!(mode & MODE_MOUSE_ON))
		ClearPending(c);

	c.result = 0;
	RecomputeActive();
}

static void DoServeMouse(uint8_t slot)
{
	CardState & c = cards[slot];

	if (!(c.pendVBL || c.pendButton || c.pendMove))
	{
		c.result = 1;			// Not us
		return;
	}

	uint8_t bits = (c.pendVBL ? STATUS_IRQ_VBL : 0) | (c.pendButton ? STATUS_IRQ_BUTTON : 0)
		| (c.pendMove ? STATUS_IRQ_MOVE : 0);
	ClearPending(c);

	// SERVEMOUSE reports why the interrupt happened and brings the position and
	// the current button state up to date, but the "was down at the last read" and
	// "moved since the last read" bits belong to READMOUSE: they describe what
	// changed between READMOUSE calls.  Interrupt handlers call SERVEMOUSE and then
	// READMOUSE, so if SERVEMOUSE used those up, READMOUSE would never see a press
	// or a movement (Dazzle Draw then can't draw or pick tools).
	int32_t x, y;
	GetPosition(c, x, y);
	uint8_t status = bits | (AppleReadMem(0x0778 + slot) & (STATUS_WAS_DOWN | STATUS_MOVED));

	if (hostButton.load())
		status |= STATUS_BUTTON_DOWN;

	PutWord(0x0478, 0x0578, slot, x);
	PutWord(0x04F8, 0x05F8, slot, y);
	PutHole(0x0778, slot, status);
	c.result = 0;
}

static void DoReadMouse(uint8_t slot)
{
	CardState & c = cards[slot];

	// Polling also satisfies whatever interrupt was waiting
	ClearPending(c);

	if (c.mode & MODE_MOUSE_ON)
		UpdateHoles(slot, 0);

	c.result = 0;
}

static void DoClearMouse(uint8_t slot)
{
	CardState & c = cards[slot];
	ClearPending(c);
	LatchPosition(c, 0, 0);
	c.lastX = c.latchX;
	c.lastY = c.latchY;
	c.prevButton = hostButton.load() ? 1 : 0;
	PutWord(0x0478, 0x0578, slot, c.latchX);
	PutWord(0x04F8, 0x05F8, slot, c.latchY);
	PutHole(0x0778, slot, 0);
	c.result = 0;
}

static void DoPosMouse(uint8_t slot)
{
	CardState & c = cards[slot];
	LatchPosition(c, GetWord(0x0478, 0x0578, slot), GetWord(0x04F8, 0x05F8, slot));
	c.lastX = c.latchX;
	c.lastY = c.latchY;
	c.result = 0;
}

static void DoHomeMouse(uint8_t slot)
{
	CardState & c = cards[slot];
	LatchPosition(c, c.minX, c.minY);
	c.lastX = c.latchX;
	c.lastY = c.latchY;
	PutWord(0x0478, 0x0578, slot, c.latchX);
	PutWord(0x04F8, 0x05F8, slot, c.latchY);
	c.result = 0;
}

static void DoClampMouse(uint8_t slot, uint8_t axis)
{
	CardState & c = cards[slot];
	int32_t lo = GetWord(0x0478, 0x0578, 0);
	int32_t hi = GetWord(0x04F8, 0x05F8, 0);

	if (lo > hi)
	{
		int32_t t = lo;
		lo = hi;
		hi = t;
	}

	if (axis & 1)
	{
		c.minY = lo;
		c.maxY = hi;
	}
	else
	{
		c.minX = lo;
		c.maxX = hi;
	}

	c.result = 0;
	RecomputeActive();
}

static void DoInitMouse(uint8_t slot)
{
	CardState & c = cards[slot];
	ResetCard(c);
	LatchPosition(c, 0, 0);
	PutHole(0x07F8, slot, 0);
	PutWord(0x0478, 0x0578, slot, 0);
	PutWord(0x04F8, 0x05F8, slot, 0);
	PutHole(0x0778, slot, 0);
	RecomputeActive();
}


//
// BASIC support (PR#n / IN#n).  Output: a character $00-$0F sets the mouse mode
// (like SETMOUSE); anything else, and the carriage return that PRINT adds, is
// ignored.  Input: every read hands back the next character of a line of the form
// "X,Y,S" + CR, which INPUT X,Y,S can parse.  S is the button state: 1 = down and
// was down, 2 = down and was up, 3 = up and was down, 4 = up and was up, and the
// value is negative if a key has been pressed (so a program can tell that the
// keyboard wants attention without going through the card).
//
static bool HookPointsHere(uint16_t hook, uint8_t slot)
{
	return (AppleReadMem(hook) == 0x00) && (AppleReadMem(hook + 1) == (0xC0 + slot));
}

static void BuildInputLine(uint8_t slot)
{
	CardState & c = cards[slot];
	int32_t x, y;
	GetPosition(c, x, y);
	bool button = hostButton.load();

	int status = (button ? (c.prevButton ? 1 : 2) : (c.prevButton ? 3 : 4));

	if (AppleReadMem(0xC000) & 0x80)
		status = -status;

	c.prevButton = button ? 1 : 0;
	c.lastX = x;
	c.lastY = y;
	c.inLen = snprintf(c.inBuf, sizeof(c.inBuf), "%d,%d,%d\r", x, y, status);
	c.inPos = 0;
}

static void DoRestoreCSW(uint8_t slot)
{
	CardState & c = cards[slot];

	if (c.cswSaved)
	{
		// Only if nobody has re-pointed CSW since we did
		if (AppleReadMem(0x36) == 0x90 && AppleReadMem(0x37) == (0xC0 + slot))
		{
			AppleWriteMem(0x36, c.savedCSW[0]);
			AppleWriteMem(0x37, c.savedCSW[1]);
		}

		c.cswSaved = 0;
	}

	c.result = 0;
}

static void DoBasicIO(uint8_t slot)
{
	CardState & c = cards[slot];
	// A, X and Y were pushed by the firmware; A went first, so it's the deepest
	uint16_t savedA = 0x0100 + ((mainCPU.sp + 3) & 0xFF);
	bool isOutput = HookPointsHere(0x36, slot);
	bool isInput = HookPointsHere(0x38, slot);

	if (isInput && !isOutput)
	{
		if (c.inPos >= c.inLen)
		{
			BuildInputLine(slot);

			// Hide GETLN's echo of the line (see the $Cn90 routine)
			uint8_t lo = AppleReadMem(0x36), hi = AppleReadMem(0x37);

			if (!c.cswSaved)
			{
				c.savedCSW[0] = lo;
				c.savedCSW[1] = hi;
				c.cswSaved = 1;
			}

			AppleWriteMem(0x36, 0x90);
			AppleWriteMem(0x37, 0xC0 + slot);
		}

		AppleWriteMem(savedA, c.inBuf[c.inPos++] | 0x80);
	}
	else
	{
		uint8_t ch = AppleReadMem(savedA) & 0x7F;

		// PRINT follows the mode character with a carriage return ($0D), which
		// must *not* be taken for mode 13 (that would turn on interrupts that a
		// BASIC program can't possibly service)
		if (ch < 0x10 && ch != 0x0D)
			DoSetMouse(slot, ch);
	}

	c.result = 0;
}


//
// Card I/O.  The firmware stubs write to $C0n0+function with the call's A
// register as the data; the X/Y registers are as the caller left them.
//
static uint8_t SlotIOR(uint16_t address)
{
	if ((address & 0x0F) == TRAP_RESULT)
	{
		uint8_t slot = ((address >> 4) & 0x0F) - 8;
		return cards[slot & 7].result;
	}

	return 0x00;
}

static void SlotIOW(uint16_t address, uint8_t byte)
{
	uint8_t slot = ((address >> 4) & 0x0F) - 8;

	if (slot < 1 || slot > 7 || !cards[slot].installed)
		return;

	switch (address & 0x0F)
	{
	case TRAP_SETMOUSE:			DoSetMouse(slot, byte); break;
	case TRAP_SERVEMOUSE:		DoServeMouse(slot); break;
	case TRAP_READMOUSE:		DoReadMouse(slot); break;
	case TRAP_CLEARMOUSE:		DoClearMouse(slot); break;
	case TRAP_POSMOUSE:			DoPosMouse(slot); break;
	case TRAP_CLAMPMOUSE:		DoClampMouse(slot, byte); break;
	case TRAP_HOMEMOUSE:		DoHomeMouse(slot); break;
	case TRAP_INITMOUSE:		DoInitMouse(slot); break;
	case TRAP_TIMEDATEMOUSE:	cards[slot].result = 0; break;
	case TRAP_BASICIO:			DoBasicIO(slot); break;
	case TRAP_RESTORECSW:		DoRestoreCSW(slot); break;
	}

	// An interrupt that the call satisfied must not stay asserted
	UpdateIRQLine();
}

template<uint8_t SLOT> static uint8_t SlotPageR(uint16_t address)
{
	return firmware[SLOT][address & 0xFF];
}

static uint8_t (* const pageReaders[8])(uint16_t) = {
	NULL, SlotPageR<1>, SlotPageR<2>, SlotPageR<3>, SlotPageR<4>, SlotPageR<5>, SlotPageR<6>, SlotPageR<7>
};


//
// Exported functions
//
void InstallMouseCard(void)
{
	const uint8_t slot = MOUSECARD_SLOT;

	BuildFirmware(slot);
	memset(&cards[slot], 0, sizeof(CardState));
	ResetCard(cards[slot]);
	cards[slot].installed = 1;
	installedSlots |= (1 << slot);

	SlotData mouse = { SlotIOR, SlotIOW, pageReaders[slot], 0, 0, 0 };
	InstallSlotHandler(slot, &mouse);
	WriteLog("Mouse: Mouse Card installed in slot %u.\n", slot);
}

bool MouseCardInstalled(void)
{
	return installedSlots != 0;
}

bool MouseCardIsActive(void)
{
	return mouseOn.load();
}

void MouseCardReset(void)
{
	for(int s=1; s<8; s++)
	{
		if (cards[s].installed)
			ResetCard(cards[s]);
	}

	irqActive = false;
	RecomputeActive();
}

void MouseCardVBlank(void)
{
	if (!installedSlots)
		return;

	for(int s=1; s<8; s++)
	{
		CardState & c = cards[s];

		if (!c.installed || !(c.mode & MODE_MOUSE_ON))
			continue;

		int32_t x, y;
		GetPosition(c, x, y);
		uint8_t button = hostButton.load() ? 1 : 0;

		// Software that has stopped repositioning the mouse gets absolute tracking again
		if (c.latched && (++c.anchorAge > REL_TIMEOUT_FRAMES))
			c.latched = 0;

		if (c.mode & MODE_VBL_IRQ)
			c.pendVBL = 1;

		if ((c.mode & MODE_MOVE_IRQ) && ((x != c.lastIRQX) || (y != c.lastIRQY)))
			c.pendMove = 1;

		if ((c.mode & MODE_BUTTON_IRQ) && (button != c.lastButtonIRQ))
			c.pendButton = 1;

		c.lastIRQX = x;
		c.lastIRQY = y;
		c.lastButtonIRQ = button;
	}

	UpdateIRQLine();
}

bool MouseCardIRQActive(void)
{
	return irqActive;
}

bool MouseCardSaveState(FILE * file)
{
	fwrite(stateTag, 1, sizeof(stateTag), file);
	fwrite(cards, 1, sizeof(cards), file);
	return !ferror(file);
}

bool MouseCardLoadState(FILE * file)
{
	char tag[sizeof(stateTag)];

	// The versioned state file must contain a complete Mouse Card record.
	if (fread(tag, 1, sizeof(tag), file) != sizeof(tag) || memcmp(tag, stateTag, sizeof(tag)) != 0)
	{
//		MouseCardReset();
		return false;
	}

	CardState loaded[8];

	if (fread(loaded, 1, sizeof(loaded), file) != sizeof(loaded))
	{
//		MouseCardReset();
		return false;
	}

	// What's installed is up to the configuration, not the state file
	for(int s=1; s<8; s++)
	{
		if (cards[s].installed)
		{
			uint8_t installed = cards[s].installed;
			cards[s] = loaded[s];
			cards[s].installed = installed;
		}
	}

	irqActive = false;
	RecomputeActive();
	UpdateIRQLine();
	return true;
}

void MouseCardHostMove(int x, int y, int maxX, int maxY)
{
	hostMaxX.store(maxX);
	hostMaxY.store(maxY);
	hostX.store(x);
	hostY.store(y);
//	hostMoveCount.fetch_add(1);
}

void MouseCardHostRelative(int dx, int dy)
{
	hostX.fetch_add(dx);
	hostY.fetch_add(dy);
}

bool MouseCardWantsRelative(void)
{
	return relativeWanted.load();
}

void MouseCardHostButton(bool down)
{
	hostButton.store(down);
}
