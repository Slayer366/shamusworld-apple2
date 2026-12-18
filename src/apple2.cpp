//
// Apple 2 SDL Portable Apple Emulator
//
// by James Hammons
// © 2018 Underground Software
//
// Parts loosely inspired by AppleWin by Tom Charlesworth which was based on
// AppleWin by Oliver Schmidt which was based on AppleWin by Michael O'Brien.
// :-)  Some parts (mainly TV rendering) are derived from ApplePC.  Too bad it
// was closed source--it could have been *the* premier Apple II emulator out
// there.
//
// JLH = James Hammons <jlhamm@acm.org>
//
// WHO  WHEN        WHAT
// ---  ----------  -----------------------------------------------------------
// JLH  11/12/2005  Initial port to SDL
// JLH  11/18/2005  Wired up graphic soft switches
// JLH  12/02/2005  Setup timer subsystem for more accurate time keeping
// JLH  12/12/2005  Added preliminary state saving support
// JLH  09/24/2013  Added //e support
//

// STILL TO DO:
//
// - Port to SDL [DONE]
// - Weed out unneeded functions [DONE]
// - Disk I/O [DONE]
// - 128K IIe related stuff [DONE]
// - State loading/saving [DONE]
// - GUI goodies
//
// BUGS:
//
// - Having a directory in the ${disks} directory causes a segfault in floppy
//

#include "apple2.h"

#include <SDL2/SDL.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <time.h>
#include "firmware/apple2-fw.h"
#include "firmware/apple2e-enh.h"
#include "firmware/firmware.h"
#include "floppydrive.h"
#include "harddrive.h"
#include "log.h"
#include "mmu.h"
#include "mockingboard.h"
#include "mousecard.h"
#include "ssi263.h"
#include "settings.h"
#include "sound.h"
#include "timing.h"
#include "video.h"
#include "gui/diskselector.h"
#include "gui/config.h"
#include "gui/gui.h"
#include "custmouse.h"
#include "gamecontroller.h"
#include "osk.h"
#include "archive.h"

// Debug and misc. defines

#define THREADED_65C02
#define CPU_THREAD_OVERFLOW_COMPENSATION
#define DEBUG_LC
//#define CPU_CLOCK_CHECKING
//#define THREAD_DEBUGGING
#define SOFT_SWITCH_DEBUGGING

// Global variables

uint8_t ram[0x10000], rom[0x10000];			// RAM & ROM spaces
uint8_t ram2[0x10000];						// Auxillary RAM
V65C02REGS mainCPU;							// v65C02 execution context
uint8_t appleType = APPLE_TYPE_IIE;
bool powerStateChangeRequested = false;
uint64_t frameCycleStart;

uint64_t frameTicks = 0;
uint64_t frameTime[60];
uint32_t frameTimePtr = 0;

// Exported variables

uint8_t lastKeyPressed = 0;
bool keyDown = false;
bool openAppleDown = false;
bool closedAppleDown = false;

// For OSK-driven Apple/button presses.
enum { OSK_BTN_HOLD_FRAMES = 6, OSK_BTN_GAP_FRAMES = 3 };
static struct {
	int holdFrames;     // frames left with the button held down
	int gapFrames;      // frames left in the forced-release gap
	bool queued;        // another press arrived while held / in the gap
} oskButton[2] = {};
static SDL_atomic_t oskButtonDown[2];

bool store80Mode = false;
bool vbl = false;
bool intCXROM = false;
bool slotC3ROM = false;
bool intC8ROM = false;
bool ramrd = false;
bool ramwrt = false;
bool altzp = false;
bool ioudis = true;
bool dhires = false;
// Language card state (ROM read, no write)
uint8_t lcState = 0x02;
uint8_t blinkTimer = 0;

static bool running = true;					// Machine running state flag...
static bool pendingSaveState = false;
static bool pendingLoadState = false;
static bool loadingRollbackState = false;
static bool autoStateLoadAttempted = false;
static volatile bool resetCpuThreadState = false;
static double cyclesForSample = 0.0;
static const double cyclesPerSample = APPLE2_CPU_CLOCK_HZ / SAMPLE_RATE;
static uint64_t startTicks;

// Emulated-time pacing.  The emulated framerate must come from the Apple's
// clock (59.9227 Hz), NOT from the host's display refresh (which is usually
// exactly 60 Hz and is 0.13% too fast, or 144 Hz and is 2.4x too fast).  We
// keep an absolute deadline in host performance-counter ticks for when the
// next emulated frame is due.
static double emuFrameDue = 0.0;			// Perf counter tick when next emu frame is due
static double emuFrameTicks = 0.0;			// Perf counter ticks in one emulated frame
static bool emuFrameDueValid = false;

static bool pauseMode = false;
static bool fullscreenDebounce = false;
static bool resetKeyDown = false;
static volatile int resetHoldFrames = 0;	// The OSK sends its key-up almost immediately which can clear resetKeyDown before the CPU thread ever sees it
//static int8_t hideMouseTimeout = 60;
static int16_t hideMouseTimeout = 6000;	// In milliseconds of host time (previously 360 frames to get 6 seconds)
static uint32_t lastHideMouseTicks = 0;

// Vars to handle the //e's 2-key rollover
static SDL_Keycode keysHeld[2];
static uint8_t keysHeldAppleCode[2];
static SDL_Scancode keysHeldScancode[2];
static uint8_t keyDownCount = 0;
static uint8_t keyDelay = 0;

// Local functions

static bool SaveApple2State(const char * filename);
static bool LoadApple2State(const char * filename);
static void ProcessPendingStateRequest(void);
static void ResetApple2State(void);
static void AppleTimer(uint16_t);

// Local timer callback functions

static void FrameCallback(void);

// Is the host mouse captured for relative movement?
static bool relativeMouse = false;
static float relativeAccumX = 0.0f, relativeAccumY = 0.0f;

// The sidebar and the GUI windows take the mouse away from the Apple.  Note that
// this is evaluated on the event thread only.
static bool GUIHasMouse(void)
{
	return (GUI::sidebarState == SBS_SHOWN) || (GUI::sidebarState == SBS_SHOWING) || DiskSelector::showWindow || Config::showWindow;
}

// The OSK needs an absolute pointer, so release any guest-requested capture
// while it is visible.  The guest can recapture the mouse after the OSK closes.
static void ReleaseRelativeMouseForOSK(void)
{
	if (relativeMouse) {
		SDL_SetRelativeMouseMode(SDL_FALSE);
		relativeMouse = false;
		relativeAccumX = relativeAccumY = 0.0f;
	}
}

static void BlinkTimer(void);

#ifdef THREADED_65C02
// Test of threaded execution of 6502
static SDL_Thread * cpuThread = NULL;
static SDL_cond * cpuCond = NULL;
static SDL_sem * mainSem = NULL;
static SDL_mutex * cpuMutex = NULL;			// Guards the CPU thread's wait on cpuCond
static volatile bool cpuFinished = false;
static volatile bool cpuExited = false;		// Set by the CPU thread as it leaves
static volatile bool cpuInterrupt = false;	// Main thread asks the CPU thread to leave turbo and park
static bool turboFrame = false;				// CPU thread only: the frame being run is a disk-turbo frame

static CustMouse custMouse;

// NB: Apple //e Manual sez 6502 is running @ 1,022,727 Hz
//     This is a lie. At the end of each 65 cycle line, there is an elongated
//     cycle (the so-called 'long' cycle) that throws the calcs out of whack.
//     So actually, it's supposed to be 1,020,484.32 Hz

// Let's try a thread...
//
// Here's how it works: Execute 1 frame's worth, then sleep. Other stuff wakes
// it up.
//
static uint32_t sampleCount;
static uint64_t sampleClock, lastSampleClock;

// Wake the CPU thread.  Signalling while holding the mutex means the wake-up
// can't slip in between the CPU thread deciding to wait and actually waiting.
static void SignalCPUThread(void)
{
	SDL_mutexP(cpuMutex);
	SDL_CondSignal(cpuCond);
	SDL_mutexV(cpuMutex);
}

// Report whether any key in the Apple keyboard's 2-key rollover buffer is
// still physically held on the host keyboard.
bool IsHostKeyHeld(void)
{
	int numKeys = 0;
	const uint8_t *keyboardState = SDL_GetKeyboardState(&numKeys);

	if (keyboardState == nullptr) {
		return false;
	}

	for (uint8_t i = 0; i < keyDownCount; i++)
	{
		SDL_Scancode scancode = keysHeldScancode[i];
		if ((scancode > SDL_SCANCODE_UNKNOWN) && (scancode < numKeys) && keyboardState[scancode]) {
			return true;
		}
	}

	return false;
}

// Disk turbo ("enhanced disk speed"): while the floppy is being read or
// written, run the emulation faster than real time.  Emulated time is
// unchanged, so the disk timing the software sees is the same; it just
// arrives sooner on the wall clock.  "The drive motor is on" is what
// counts, so the CPU-bound work a loader does between disk reads
// (decompression, relocation...) is sped up too.
enum
{
	TB_NONE = 0,			// Turbo allowed
	TB_DISABLED,			// Turned off in the settings
	TB_MOTOR_OFF,
	TB_NO_DISK,				// Nothing in the drive to speed up
	TB_NOT_ACCESSED,	// Don't start turbo just because a disk was inserted
	TB_SPEAKER,
	TB_MOCKINGBOARD,
	TB_INTERRUPTED,		// main() wants the CPU thread to park
	TB_COUNT
};

static int DiskTurboBlocker(bool turboSessionActive, bool &floppySessionQualified)
{
	floppySessionQualified = false;

	if (!settings.enhancedDiskSpeed) {
		return TB_DISABLED;
	}

	// The hard disk card's firmware times out on every empty SCSI ID when it
	// boots (about 3.5 seconds of pure polling); there's nothing to wait for.
	if (HardDriveIsWaiting()) {
		return TB_NONE;
	}

	if (!floppyDrive[0].IsMotorOn() && !floppyDrive[0].RecentlyAccessed(255121ULL)) {
		return TB_MOTOR_OFF;
	}

	// An empty drive spins forever waiting for a disk; there's nothing to speed up.
	if (!floppyDrive[0].HasDisk()) {
		return TB_NO_DISK;
	}

	// Starting turbo requires an actual disk access with the motor running.
	if (!turboSessionActive) {
		if (!floppyDrive[0].IsMotorOn()) {
			return TB_MOTOR_OFF;
		}
		if (!floppyDrive[0].RecentlyAccessed(255121ULL)) {
			return TB_NOT_ACCESSED;
		}
	}

	// The floppy has satisfied the start/continue conditions.
	floppySessionQualified = true;

	if (SpeakerIsActive()) {
		return TB_SPEAKER;
	}

	if (MBIsActive()) {
		return TB_MOCKINGBOARD;
	}

	return TB_NONE;
}

int CPUThreadFunc(void * data)
{
	bool haveToken = false;				// True while we hold mainSem across turbo frames
	bool turboSessionActive = false;	// Set by real floppy access; survives temporary blockers

#ifdef CPU_THREAD_OVERFLOW_COMPENSATION
//	float overflow = 0.0;
#endif

	do
	{
		if (resetCpuThreadState) {
			turboSessionActive = false;
			turboFrame = false;
			resetCpuThreadState = false;
		}
//uint64_t cpuFrameTickStart = SDL_GetPerformanceCounter();
//uint64_t oldClock = mainCPU.clock;
sampleCount = 0;
sampleClock = lastSampleClock = mainCPU.clock;
// decrement mainSem...
#ifdef THREAD_DEBUGGING
WriteLog("CPU: SDL_SemWait(mainSem);\n");
#endif
		// During turbo we keep holding the token from frame to frame, so main()
		// can't think we're parked when we aren't.
		if (!haveToken)
		{
			SDL_SemWait(mainSem);
			haveToken = true;
		}

		// There are exactly 800 slices of 21.333 cycles per frame, so it works
		// out evenly.
		// [Actually, seems it's 786 slices of 21.666 cycles per frame]

		// Own the floppy drive state for the whole frame (one lock instead of one
		// per disk access).  GUI-side inserts/ejects wait for the frame to end.
		floppyDrive[0].BeginCPUFrame();

		// Set our frame cycle counter to the correct # of cycles at the start
		// of this frame
		frameCycleStart = mainCPU.clock - mainCPU.overflow;
#ifdef THREAD_DEBUGGING
WriteLog("CPU: Execute65C02(&mainCPU, cycles);\n");
#endif
		for(int i=0; i<262; i++)
		{
			// If the CTRL+Reset key combo is being held, make sure the RESET
			// line stays asserted:
			//if (resetKeyDown) {
			if (resetKeyDown || resetHoldFrames > 0) {
				mainCPU.cpuFlags |= V65C02_ASSERT_LINE_RESET;
			}

			Execute65C02(&mainCPU, 65);

			// According to "Understanding The Apple IIe", VBL asserted after
			// the last byte of the screen is read and let go on the first read
			// of the first byte of the screen. We now know that the screen
			// starts on line #6 and ends on line #197 (of the vertical
			// counter--actual VBLANK proper happens on lines 230 thru 233).
			vbl = ((i >= 6) && (i <= 197) ? true : false);

			// Vertical blanking starts after the last visible line
			if (i == 197) {
				MouseCardVBlank();
			}
		}

//WriteLog("*** Frame ran for %d cycles (%.3lf µs, %d samples).\n", mainCPU.clock - oldClock, ((double)(SDL_GetPerformanceCounter() - cpuFrameTickStart) * 1000000.0) / (double)SDL_GetPerformanceFrequency(), sampleCount);
//	frameTicks = ((SDL_GetPerformanceCounter() - startTicks) * 1000) / SDL_GetPerformanceFrequency();
/*
Other timings from UTA2E:
Power-up reset				32.6 msec / 512 horizontal scans
Flash cycle					1.87 Hz / Vertical freq./32
Delay before auto repeat	534-801 msec / 32-48 vertical scans
Auto repeat frequency		15 Hz / Vertical freq./4
Vertical frequency			59.94 Hz (actually, 59.92 Hz [59.92274339401])
Horizontal frequency		15,734 Hz (actually, 15700 Hz)
1 NTSC frame = 17030 cycles (N.B.: this works out to 1021800 cycles per sec.)
NTSC clock frequency ("composite" freq.) is 1.02048432 MHz, which is 14.31818 x (65 / (65 x 14 + 2)) MHz.
1 line = 65 cycles
70 blank lines for top margin, 192 lines for screen, (35 & 35?)
VA-C,V0-5 is upcounter starting at 011111010 ($FA) to 111111111 ($1FF)
Horizontal counter is upcounter resets to 0000000, then jumps to 1000000 &
counts up to 1111111 (bit 7 is Horizontal Preset Enable, which resets the counter when it goes low, the rest are H0-5)

pg. 3-24 says one cycle before VBL the counters will be at
010111111/1111111 (that doesn't look right to me...)

Video address bits:

A0 <- H0
A1 <- H1
A2 <- H2
A3 <- SUM-A3
A4 <- SUM-A4
A5 <- SUM-A5
A6 <- SUM-A6
A7 <- V0
A8 <- V1
A9 <- V2

SUMS are calculated like so:

  1        1       0       1
          H5      H4      H3
  V4      V3      V4      V3
------------------------------
SUM-A6  SUM-A5  SUM-A4  SUM-A3

In TEXT mode, A10 == (80STORE' * PAGE2)', A11 == 80STORE' * PAGE2
A12-A15 == 0

In HIRES mode, A13 == (PAGE2 * 80STORE')', A14 == PAGE2 * 80STORE'
A10 == VA, A11 == VB, A12 == VC, A15 == 0

N.B.: VA-C are lower bits than V5-0

HC, from 00, 0 to 23 is the HBL interval, with horizontal retrace occuring between cycles 8 and 11.
VC, from line 0-5 and 198-261 is the VBL interval, with vertical retrace occuring between lines 230-233

*/

		// Decide whether the NEXT frame runs in disk turbo.  main() can force us
		// out of it (cpuInterrupt) before it freezes or stops the CPU thread.
		bool floppySessionQualified = false;
		int blocker = DiskTurboBlocker(turboSessionActive, floppySessionQualified);

		// A qualified floppy session survives temporary audio blockers and
		// CPU-thread interruptions.
		if (floppySessionQualified) {
			turboSessionActive = true;
		} else if (blocker == TB_DISABLED || blocker == TB_MOTOR_OFF || blocker == TB_NO_DISK) {
			turboSessionActive = false;
		}

		if ((blocker == TB_NONE) && (cpuInterrupt || cpuFinished)) {
			blocker = TB_INTERRUPTED;
		}

		bool turboNext = (blocker == TB_NONE);

		// Done with the drive for this frame (the turbo decision above was the
		// last thing that needed it)
		floppyDrive[0].EndCPUFrame();

		turboFrame = turboNext;

		if (turboNext) {
			continue;				// Straight into the next frame, still holding the token
		}

		// Normal path: hand the token back and sleep until the next frame tick.
		// (The mutex is locked before the post so main()'s signal, which is also
		// sent under the mutex, can't be lost between the post and the wait.)

#ifdef THREAD_DEBUGGING
WriteLog("CPU: SDL_mutexP(cpuMutex);\n");
#endif
		SDL_mutexP(cpuMutex);
		haveToken = false;
		SDL_SemPost(mainSem);
#ifdef THREAD_DEBUGGING
WriteLog("CPU: SDL_CondWait(cpuCond, cpuMutex);\n");
#endif
		SDL_CondWait(cpuCond, cpuMutex);

#ifdef THREAD_DEBUGGING
WriteLog("CPU: SDL_mutexV(cpuMutex);\n");
#endif
		SDL_mutexV(cpuMutex);
	}
	while (!cpuFinished);

	// If we were asked to quit in the middle of a turbo run we're still holding
	// the token; give it back so nothing is left waiting on it.
	if (haveToken) {
		SDL_SemPost(mainSem);
	}

	cpuExited = true;

	return 0;
}
#endif

//
// Request a change in the power state of the emulated Apple
//
void SetPowerState(void)
{
	powerStateChangeRequested = true;
}

//
// Load a file into RAM/ROM image space
//
bool LoadImg(char * filename, uint8_t * ram, int size)
{
	FILE * fp = fopen(filename, "rb");

	if (fp == NULL)
		return false;

	if (fread(ram, 1, size, fp));
	fclose(fp);

	return true;
}

static const uint8_t stateHeader[19] = "APPLE2SAVESTATE2.1";

static bool WriteBytes(FILE *file, const void *data, size_t size)
{
	return fwrite(data, 1, size, file) == size;
}

static bool ReadBytes(FILE *file, void *data, size_t size)
{
	return fread(data, 1, size, file) == size;
}

static bool SaveApple2State(const char * filename)
{
	if (!filename || !filename[0]) return false;

	std::string temporaryName(filename);
	temporaryName += ".tmp";
	WriteLog("Main: Saving Apple2 state to '%s'...\n", filename);
	FILE *file = fopen(temporaryName.c_str(), "wb");

	if (!file) {
		WriteLog("Could not open temp state file '%s' for writing!\n", temporaryName.c_str());
		return false;
	}

	// Never persist process-local function pointers from V65C02REGS.
	V65C02REGS cpuState = mainCPU;
	cpuState.RdMem = NULL;
	cpuState.WrMem = NULL;
	cpuState.Timer = NULL;

	bool ok = WriteBytes(file, stateHeader, sizeof(stateHeader) - 1) &&
		WriteBytes(file, &cpuState, sizeof(cpuState)) &&
		WriteBytes(file, ram, sizeof(ram)) &&
		WriteBytes(file, ram2, sizeof(ram2));

	const uint8_t machineFlags[] = {
		(uint8_t)keyDown,
		(uint8_t)openAppleDown,
		(uint8_t)closedAppleDown,
		(uint8_t)store80Mode,
		(uint8_t)vbl,
		(uint8_t)intCXROM,
		(uint8_t)slotC3ROM,
		(uint8_t)intC8ROM,
		(uint8_t)ramrd,
		(uint8_t)ramwrt,
		(uint8_t)altzp,
		(uint8_t)ioudis,
		(uint8_t)dhires,
		(uint8_t)flash,
		(uint8_t)textMode,
		(uint8_t)mixedMode,
		(uint8_t)displayPage2,
		(uint8_t)hiRes,
		(uint8_t)alternateCharset,
		(uint8_t)col80Mode,
		lcState,
		lastKeyPressed,
		blinkTimer
	};
	if (ok) ok = WriteBytes(file, machineFlags, sizeof(machineFlags));

	if (ok) ok = WriteBytes(file, &cyclesForSample, sizeof(cyclesForSample));
	if (ok) ok = MMUSaveState(file);
	if (ok) ok = floppyDrive[0].SaveState(file);
	if (ok) ok = HardDriveSaveState(file);
	if (ok) ok = MBSaveState(file);
	if (ok) ok = MouseCardSaveState(file);
	if (ok) ok = SoundSaveState(file);

	if (ok && fflush(file) != 0) ok = false;
	if (fclose(file) != 0) ok = false;

	if (!ok) {
		WriteLog("State save failed while writing '%s'; the previous save was left untouched.\n", filename);
		remove(temporaryName.c_str());
		return false;
	}

	// rename() replaces an existing target atomically on POSIX filesystems.
	// Keep the temporary file in the same directory.
	if (rename(temporaryName.c_str(), filename) != 0) {
		WriteLog("Could not replace state file '%s' (errno %d).\n", filename, errno);
		remove(temporaryName.c_str());
		return false;
	}

	WriteLog("Main: Apple2 state saved.\n");
	return true;
}

static bool LoadApple2State(const char * filename)
{
	if (!filename || !filename[0]) return false;
	WriteLog("Main: Loading Apple2 state from '%s'...\n", filename);
	FILE *file = fopen(filename, "rb");

	if (!file) {
		WriteLog("Could not open file '%s' for reading!\n", filename);
		return false;
	}

	std::string rollbackName;
	bool haveRollback = false;
	if (!loadingRollbackState) {
		rollbackName = filename;
		rollbackName += ".rollback";
		if (!SaveApple2State(rollbackName.c_str())) {
			fclose(file);
			WriteLog("Could not create a rollback snapshot; refusing to risk a partial load.\n");
			return false;
		}
		haveRollback = true;
	}
	auto finishFailedLoad = [&]() {
		if (haveRollback) {
			loadingRollbackState = true;
			bool restored = LoadApple2State(rollbackName.c_str());
			loadingRollbackState = false;
			remove(rollbackName.c_str());
			if (!restored)
				WriteLog("CRITICAL: Could not restore the pre-load machine after a failed state load.\n");
		}
		return false;
	};

	uint8_t header[sizeof(stateHeader) - 1];
	V65C02REGS cpuState;
	uint8_t loadedRAM[sizeof(ram)];
	uint8_t loadedRAM2[sizeof(ram2)];
	uint8_t machineFlags[23];
	double loadedCyclesForSample = 0.0;
	bool ok = ReadBytes(file, header, sizeof(header)) &&
		memcmp(header, stateHeader, sizeof(header)) == 0 &&
		ReadBytes(file, &cpuState, sizeof(cpuState)) &&
		ReadBytes(file, loadedRAM, sizeof(loadedRAM)) &&
		ReadBytes(file, loadedRAM2, sizeof(loadedRAM2)) &&
		ReadBytes(file, machineFlags, sizeof(machineFlags)) &&
		ReadBytes(file, &loadedCyclesForSample, sizeof(loadedCyclesForSample)) &&
		loadedCyclesForSample >= 0.0 && loadedCyclesForSample < cyclesPerSample;

	// Reject malformed boolean fields before changing any live machine state.
	if (ok) {
		for (unsigned i = 0; i < 20; ++i) {
			if (machineFlags[i] > 1) { ok = false; break; }
		}
	}
	if (!ok) {
		fclose(file);
		WriteLog("File '%s' is truncated, corrupt, or an unsupported save-state version.\n", filename);
		return finishFailedLoad();
	}

	// The fixed-size core record is valid and staged. Only now create the
	// rollback snapshot; malformed or truncated files do not needlessly write
	// the current machine state to storage.
	if (!loadingRollbackState) {
		rollbackName = filename;
		rollbackName += ".rollback";
		if (!SaveApple2State(rollbackName.c_str())) {
			fclose(file);
			WriteLog("Could not create a rollback snapshot; refusing to risk a partial load.\n");
			return false;
		}
		haveRollback = true;
	}

	// Core state is staged above.  Subsystem loaders validate their own records
	// before committing their internal state.
	if (!MMULoadState(file) || !floppyDrive[0].LoadState(file) || !HardDriveLoadState(file) ||
		!MBLoadState(file) || !MouseCardLoadState(file) || !SoundLoadState(file) ||
		fgetc(file) != EOF || ferror(file)) {
		fclose(file);
		WriteLog("A hardware record in '%s' could not be restored, or the file has unexpected trailing data.\n", filename);
		return finishFailedLoad();
	}
	fclose(file);
	if (haveRollback) remove(rollbackName.c_str());

	mainCPU = cpuState;
	cyclesForSample = loadedCyclesForSample;
	frameCycleStart = mainCPU.clock - mainCPU.overflow;
	memcpy(ram, loadedRAM, sizeof(ram));
	memcpy(ram2, loadedRAM2, sizeof(ram2));
	keyDown = machineFlags[0] != 0;
	openAppleDown = machineFlags[1] != 0;
	closedAppleDown = machineFlags[2] != 0;
	store80Mode = machineFlags[3] != 0;
	vbl = machineFlags[4] != 0;
	intCXROM = machineFlags[5] != 0;
	slotC3ROM = machineFlags[6] != 0;
	intC8ROM = machineFlags[7] != 0;
	ramrd = machineFlags[8] != 0;
	ramwrt = machineFlags[9] != 0;
	altzp = machineFlags[10] != 0;
	ioudis = machineFlags[11] != 0;
	dhires = machineFlags[12] != 0;
	flash = machineFlags[13] != 0;
	textMode = machineFlags[14] != 0;
	mixedMode = machineFlags[15] != 0;
	displayPage2 = machineFlags[16] != 0;
	hiRes = machineFlags[17] != 0;
	alternateCharset = machineFlags[18] != 0;
	col80Mode = machineFlags[19] != 0;
	lcState = machineFlags[20];
	lastKeyPressed = machineFlags[21];
	blinkTimer = machineFlags[22];

	// Make sure things are in a sane state before execution :-P
	mainCPU.RdMem = AppleReadMem;
	mainCPU.WrMem = AppleWriteMem;
	mainCPU.Timer = AppleTimer;
	ResetMMUPointers();
	MBRecomputeIRQ();
	resetCpuThreadState = true;
	resetKeyDown = false;
	resetHoldFrames = 0;
	// Host keyboard rollover and physical controller state are intentionally
	// not restored.  Drop stale host key bookkeeping so a held key is not
	// synthesized from the pre-load session.
	keyDownCount = 0;
	keyDelay = 0;
	openAppleDown = false;
	closedAppleDown = false;
	memset(oskButton, 0, sizeof(oskButton));
	SDL_AtomicSet(&oskButtonDown[0], 0);
	SDL_AtomicSet(&oskButtonDown[1], 0);
	return true;
}

static std::string ResolveStatePath(void)
{
	if (settings.autoStatePath[0]) return settings.autoStatePath;

	// Drive 1 determines the savestate name whenever it contains
	// a disk, even when a hard drive is mounted as well.
	const char *image = floppyDrive[0].ImagePath(0);
	if (!image || !image[0]) image = HardDriveGetImagePath();
	if (image && image[0]) {
		std::string path(image);
		size_t slash = path.find_last_of("/\\");
		size_t dot = path.find_last_of('.');
		if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
			path.erase(dot);
		path += ".sws";
		return path;
	}
	return "SaveState.sws";
}

static void ProcessPendingStateRequest(void)
{
	if (!pendingSaveState && !pendingLoadState) return;

	bool doSave = pendingSaveState;
	pendingSaveState = pendingLoadState = false;
	std::string path = ResolveStatePath();

#ifdef THREADED_65C02
	// cpuInterrupt forces disk-turbo execution to finish its current frame.
	// Acquiring mainSem confirms that the CPU no longer owns the machine.
	// While paused, the main thread already owns the token and the CPU sleeps.
	bool resumeCPU = false;
	if (cpuThread && !cpuExited && !pauseMode) {
		cpuInterrupt = true;
		if (SDL_SemWait(mainSem) != 0) {
			cpuInterrupt = false;
			SpawnMessage("State operation could not pause the CPU safely.");
			return;
		}
		resumeCPU = true;
	}
#endif

	SoundPause();
	bool ok = doSave ? SaveApple2State(path.c_str()) : LoadApple2State(path.c_str());
	SoundResume();
	SpawnMessage("*** %s STATE %s ***", doSave ? "SAVE" : "LOAD",
		ok ? "OK" : "FAILED");

#ifdef THREADED_65C02
	if (resumeCPU) {
		cpuInterrupt = false;
		SDL_SemPost(mainSem);
		SignalCPUThread();
	}
#endif
}

void RequestSaveApple2State(void)
{
	pendingSaveState = true;
	pendingLoadState = false;
}

void RequestLoadApple2State(void)
{
	pendingLoadState = true;
	pendingSaveState = false;
}

void NotifyFloppyImageLoaded(uint8_t driveNum)
{
	if (!settings.autoStateSaving || autoStateLoadAttempted || driveNum != 0) {
		return;
	}

	std::string path = ResolveStatePath();
	FILE *probe = fopen(path.c_str(), "rb");
	if (probe) {
		fclose(probe);
		autoStateLoadAttempted = true;
		RequestLoadApple2State();
	}
}

static void ResetApple2State(void)
{
	keyDown = false;
	openAppleDown = false;
	closedAppleDown = false;
	memset(oskButton, 0, sizeof(oskButton));
	SDL_AtomicSet(&oskButtonDown[0], 0);
	SDL_AtomicSet(&oskButtonDown[1], 0);
	store80Mode = false;
	vbl = false;
	intCXROM = false;
	slotC3ROM = false;
	intC8ROM = false;
	ramrd = false;
	ramwrt = false;
	altzp = false;
	ioudis = true;
	dhires = false;
	lcState = 0x02;
	ResetMMUPointers();
	MBReset();
	MouseCardReset();

	// Without this, you can wedge the system :-/
	memset(ram, 0, 0x10000);
	memset(ram2, 0, 0x10000);
	mainCPU.cpuFlags |= V65C02_ASSERT_LINE_RESET;
}

static void AppleTimer(uint16_t cycles)
{
	// Handle PHI2 clocked stuff here...
	MBRun(cycles);

	// The RESET line goes to the Mouse Card too
	if (mainCPU.cpuFlags & V65C02_ASSERT_LINE_RESET) {
		MouseCardReset();
	}

	floppyDrive[0].RunSequencer(cycles);

#if 1
	// Handle sound
	// Samples are clocked from emulated Apple II CPU cycles, not host time.
	// 16.688154500083 ms = 1 frame at 1,020,484.32 CPU cycles/sec.
	cyclesForSample += (double)cycles;

//	if (cyclesForSample >= 21.26009)
	if (cyclesForSample >= cyclesPerSample)
	{
        #if 0
        sampleClock = mainCPU.clock;
        WriteLog("    cyclesForSample = %lf (%d samples, cycles=%d)\n", cyclesForSample, sampleClock - lastSampleClock, cycles);
        sampleCount++;
        lastSampleClock = sampleClock;
        #endif
			WriteSampleToBuffer(turboFrame);
//			cyclesForSample -= 21.26009;
			cyclesForSample -= cyclesPerSample;
	}
#endif
}

#ifdef CPU_CLOCK_CHECKING
uint8_t counter = 0;
uint32_t totalCPU = 0;
uint64_t lastClock = 0;
#endif

// The extension alone cannot distinguish .po/.2mg/.2img floppy images from hard disks.
static bool ClassifyCommandLineImage(const char *filename, bool &isHardDisk)
{
	isHardDisk = false;
	const char *dot = strrchr(filename, '.');
	if (!dot) {
		return false;
	}

	char extension[16];
	size_t extLength = strlen(dot);
	if (extLength >= sizeof(extension)) {
		return false;
	}
	for (size_t i = 0; i <= extLength; ++i)
		extension[i] = (char)tolower((unsigned char)dot[i]);

	if (!strcmp(extension, ".hdv")) {
		isHardDisk = true;
		return true;
	}

	if (strcmp(extension, ".po") && strcmp(extension, ".2mg") &&
		strcmp(extension, ".2img")) {
		return false;
	}

	// A 2MG header gives us a format ID and block count.
	// Raw .po images are classified by their file size.
	FILE *image = fopen(filename, "rb");
	isHardDisk = true; // default for an unrecognized/missing image
	if (!image) {
		return true;
	}

	uint8_t header[32];
	size_t bytesRead = fread(header, 1, sizeof(header), image);
	long fileSize = -1;
	if (fseek(image, 0, SEEK_END) == 0) {
		fileSize = ftell(image);
	}
	fclose(image);
	if (bytesRead >= sizeof(header) && !memcmp(header, "2IMG", 4)) {
		uint32_t imageFormat = (uint32_t)header[12] | ((uint32_t)header[13] << 8) | ((uint32_t)header[14] << 16) | ((uint32_t)header[15] << 24);
		uint32_t blockCount = (uint32_t)header[20] | ((uint32_t)header[21] << 8) | ((uint32_t)header[22] << 16) | ((uint32_t)header[23] << 24);

		if (imageFormat == 0 || imageFormat == 2) {
			isHardDisk = false;
		}
		else if (imageFormat == 1) {
			isHardDisk = (blockCount >= 1600);
		}
	} else if (fileSize >= 0) {
		isHardDisk = (fileSize > 143400);
	}

	return true;
}


static void ReportBadImage(const char * path)
{
	const char * name = path;

	for(const char * p = path; *p; p++)
		if ((*p == '/') || (*p == '\\'))
			name = p + 1;

	SpawnErrorMessage("Could not load: %s", name);
}

static void PrintCommandLineHelp(void)
{
	printf(
		"\n"
		"ShamusWorld Apple2 Emulator\n"
		"\n"
		"Usage: apple2 [options] [disk image(s)]\n"
		"\n"
		"Options:\n"
		"  -h, --help            Display this help text\n"
		"  -c, --cfg <FILE>      Use an alternate config file\n"
		"  -d, --disk-dir <DIR>  Set directory used by GUI disk browser\n"
		"  -f, --fullscreen      Start in fullscreen mode\n"
		"  --mouse               Enable Mouse Card (disables Mockingboard)\n"
		"\n"
		"Command-line options override config settings for the current session.\n"
		"Using these will not modify any configuration files.\n"
		"\n"
		"Supported formats: dsk, do, bin, nib, nb2, woz, po, hdv, 2mg, 2img, zip, gz\n"
		"\n"
		"Pass disk image(s) directly to load them at startup.\n"
		"Up to 2 floppy disks and 1 hard disk can be mounted.\n"
		"  Example: apple2 disk1.dsk disk2.dsk harddisk.hdv\n"
		"\n"
		"ZIP and GZ files can be used and can be passed directly to load one.\n"
		"When an archive contains multiple images, the first 2 floppy images\n"
		"and 1st hard disk image are loaded.  Any additional images are ignored.\n"
		"It is recommended to extract an archive that contains many disk images.\n"
		"\n"
	);
}

static bool HasCfgExtension(const char *path)
{
	const char *dot = strrchr(path, '.');
	return dot && strlen(dot) == 4 &&
	       tolower((unsigned char)dot[1]) == 'c' &&
	       tolower((unsigned char)dot[2]) == 'f' &&
	       tolower((unsigned char)dot[3]) == 'g';
}


//
// Main loop
//
int main(int argc, char *argv[])
{
	std::string altConfig;
	std::string diskDirectory;
	std::vector<std::string> diskArguments;
	bool optionsEnded = false;
	bool fullscreenCLI = false;
	bool mouseCLI = false;

	for (int i = 1; i < argc; ++i) {
		const char *arg = argv[i];

		if (!optionsEnded && (!strcmp(arg, "--help") || !strcmp(arg, "-h"))) {
			PrintCommandLineHelp();
			return 0;
		}

		if (!optionsEnded && !strcmp(arg, "--")) {
			optionsEnded = true;
			continue;
		}

		if (!optionsEnded && (!strcmp(arg, "--fullscreen") || !strcmp(arg, "-f"))) {
			fullscreenCLI = true;
			continue;
		}

		if (!optionsEnded && !strcmp(arg, "--mouse")) {
			mouseCLI = true;
			continue;
		}

		if (!optionsEnded && (!strcmp(arg, "--cfg") || !strcmp(arg, "-c") ||
													!strcmp(arg, "--disk-dir") || !strcmp(arg, "-d")))
		{
			bool isConfig = (!strcmp(arg, "--cfg") || !strcmp(arg, "-c"));

			if (++i >= argc || argv[i][0] == '\0') {
				fprintf(stderr, "Error: %s requires a %s argument.\n", arg, isConfig ? "file" : "directory");
				return 1;
			}

			if (isConfig) {
				if (!altConfig.empty()) {
					fprintf(stderr, "Error: configuration file specified more than once.\n");
					return 1;
				}
				altConfig = argv[i];
			} else {
				if (!diskDirectory.empty()) {
					fprintf(stderr, "Error: disk directory specified more than once.\n");
					return 1;
				}
				diskDirectory = argv[i];
			}

			continue;
		}

		if (!optionsEnded && arg[0] == '-') {
			fprintf(stderr, "Error: unknown option '%s'. Use --help for more info.\n", arg);
			return 1;
		}

		diskArguments.push_back(arg);
	}

	if (!altConfig.empty() && !HasCfgExtension(altConfig.c_str())) {
		fprintf(stderr, "Error: '%s' is not a valid .cfg file.\n", altConfig.c_str());
		return 1;
	}

	InitLog("./apple2.log");
//	LoadSettings();
	if (!LoadSettings(altConfig.empty() ? NULL : altConfig.c_str())) {
		if (!altConfig.empty()) {
			fprintf(stderr, "Error: could not read configuration file '%s'.\n", altConfig.c_str());
		} else {
			fprintf(stderr, "Error: could not read the configuration file.\n");
		}
		return 1;
	}

	if (fullscreenCLI) {
		settings.fullscreen = true;
	}

	if (mouseCLI) {
		settings.mockingboardEnabled = false;
		settings.mouseCardEnabled = true;
		settings.mouseCardModeCLI = true;
	}

	if (!diskDirectory.empty()) {
		if (diskDirectory.size() > MAX_PATH) {
			fprintf(stderr, "Error: disk directory path is too long.\n");
			return 1;
		}
		strcpy(settings.disksPath, diskDirectory.c_str());
		size_t pathLength = strlen(settings.disksPath);
		if (pathLength && settings.disksPath[pathLength - 1] != '/' && pathLength < MAX_PATH) {
			settings.disksPath[pathLength] = '/';
			settings.disksPath[pathLength + 1] = '\0';
		}
		settings.disksPathCLI = true;
	}


	SetVolumePercent(settings.speakerVolume);
	VAY_3_8910::maxVolume = 8192.0f * (settings.mockingboardVolume / 100.0f);
	SpeechSetEnabled(settings.speechEnabled);
	SpeechSetVolume(settings.speechVolume);

	std::vector<std::string> commandLineHDImages;
	std::vector<std::string> commandLineFloppyImages;
//	bool commandLineTooManyImages = (argc > 4);
	bool commandLineTooManyImages = (diskArguments.size() > 3);
	bool zipContainsTooManyImages = false;

	// Three images command-line argument limit. An archive can
	// contribute multiple image paths after extraction.
//	for (int arg = 1; arg < argc && arg <= 3; ++arg) {
//		if (IsArchiveFile(argv[arg])) {
	for (size_t arg = 0; arg < diskArguments.size() && arg < 3; ++arg) {
		const char *diskArgument = diskArguments[arg].c_str();
		if (IsArchiveFile(diskArgument)) {
			std::vector<std::string> extractedImages;
//			if (!ExtractArchiveImages(argv[arg], extractedImages)) {
			if (!ExtractArchiveImages(diskArgument, extractedImages)) {
				continue;
			}
			unsigned int archiveHDCount = 0;
			unsigned int archiveFloppyCount = 0;
			for (size_t i = 0; i < extractedImages.size(); ++i) {
				bool isHardDisk = false;
				if (ClassifyCommandLineImage(extractedImages[i].c_str(), isHardDisk) && isHardDisk) {
					commandLineHDImages.push_back(extractedImages[i]);
					++archiveHDCount;
				} else {
					commandLineFloppyImages.push_back(extractedImages[i]);
					++archiveFloppyCount;
				}
			}
			if (archiveHDCount > 1 || archiveFloppyCount > 2) {
				zipContainsTooManyImages = true;
			}
		} else {
			bool isHardDisk = false;
//			if (ClassifyCommandLineImage(argv[arg], isHardDisk) && isHardDisk) {
//				commandLineHDImages.push_back(argv[arg]);
			if (ClassifyCommandLineImage(diskArgument, isHardDisk) && isHardDisk) {
				commandLineHDImages.push_back(diskArgument);
			} else {
//				commandLineFloppyImages.push_back(argv[arg]);
				commandLineFloppyImages.push_back(diskArgument);
			}
		}
	}

	unsigned int commandLineHDImageCount = (unsigned int)commandLineHDImages.size();
	unsigned int commandLineFloppyImageCount = (unsigned int)commandLineFloppyImages.size();

	srand(time(NULL));			// Initialize RNG

#if 0
// Make some timing/address tables

	for(uint32_t line=0; line<262; line++)
	{
		WriteLog("LINE %03i: ", line);

		for(uint32_t col=0; col<65; col++)
		{
			// Convert these to H/V counters
			uint32_t hcount = col - 1;

			// HC sees zero twice:
			if (hcount == 0xFFFFFFFF)
				hcount = 0;

			uint32_t vcount = line + 0xFA;

			// Now do the address calculations
			uint32_t sum = 0xD + ((hcount & 0x38) >> 3)
				+ (((vcount & 0xC0) >> 6) | ((vcount & 0xC0) >> 4));
			uint32_t address = ((vcount & 0x38) << 4) | ((sum & 0x0F) << 3) | (hcount & 0x07);

			// Add in particulars for the gfx mode we're in...
			if (false)
				// non hires
				address |= (!(!store80Mode && displayPage2) ? 0x400 : 0)
					| (!store80Mode && displayPage2 ? 0x800 : 0);
			else
				// hires
				address |= (!(!store80Mode && displayPage2) ? 0x2000: 0)
					| (!store80Mode && displayPage2 ? 0x4000 : 0)
					| ((vcount & 0x07) << 10);

			WriteLog("$%04X ", address);
		}

		WriteLog("\n");
	}

#endif

	// Zero out memory
	memset(ram, 0, 0x10000);
	memset(rom, 0, 0x10000);
	memset(ram2, 0, 0x10000);

	// Set up MMU
	SetupAddressMap();
	ResetMMUPointers();

	// Install devices in slots
	InstallFloppy(SLOT6);

	// The Mouse Card and first Mockingboard share slot 4, so they are mutually
	// exclusive.  The Mouse Card uses its conventional fixed slot; otherwise
	// the two Mockingboards occupy slots 4 and 5.
	if (settings.mouseCardEnabled)
	{
		InstallMouseCard();
	}
	else if (settings.mockingboardEnabled)
	{
		InstallMockingboard(SLOT4, 0);
		InstallMockingboard(SLOT5, 1);
	}

//	InstallHardDrive(SLOT7);
//	bool hdImageOK = InstallHardDrive(SLOT7, commandLineHDImage, commandLineFloppyImage != NULL);
	const char *commandLineHDError = NULL;
	const char *commandLineExtraHDImage = NULL;
	bool hdImageOK = true;
	if (commandLineHDImageCount) {
		hdImageOK = false;
		for (unsigned int i = 0; i < commandLineHDImageCount; ++i) {
			if (HardDriveIsMounted()) {
				if (!commandLineExtraHDImage) {
					commandLineExtraHDImage = commandLineHDImages[i].c_str();
				}
				continue;
			}
			if (InstallHardDrive(SLOT7, commandLineHDImages[i].c_str(), false)) {
				hdImageOK = true;
			} else if (!commandLineHDError) {
				commandLineHDError = commandLineHDImages[i].c_str();
			}
		}
	} else {
		// Preserve the existing behavior of suppressing the configured hard drive
		// when a floppy image was explicitly supplied on the command line.
		hdImageOK = InstallHardDrive(SLOT7, NULL, commandLineFloppyImageCount != 0);
	}

	// Set up V65C02 execution context
	memset(&mainCPU, 0, sizeof(V65C02REGS));
	mainCPU.RdMem = AppleReadMem;
	mainCPU.WrMem = AppleWriteMem;
	mainCPU.Timer = AppleTimer;
	mainCPU.cpuFlags |= V65C02_ASSERT_LINE_RESET;

#if 0
	if (!LoadImg(settings.BIOSPath, rom + 0xC000, 0x4000))
	{
		WriteLog("Could not open file '%s'!\n", settings.BIOSPath);
		return -1;
	}
#else
	memcpy(rom + 0xC000, apple2eEnhROM, 0x4000);
#endif

	WriteLog("About to initialize video...\n");

	if (!InitVideo())
	{
		printf("Could not init screen: aborting!\n");
		return -1;
	}

	GameControllerInit();
	GUI::Init(sdlRenderer);

	WriteLog("About to initialize audio...\n");
	SoundInit();


/*
So, how to run this then?  Right now, we have two separate threads, one for the CPU and one for audio.  The screen refresh is tied to the CPU thread.

To do this properly, however, we need to execute approximately 1,020,484.32 cycles per second, and we need to tie the AY/regular sound to this rate.  Video should happen still approximately 60 times a second, even though the real thing has a frame rate of 59.92 Hz.

Right now, the speed of the CPU is tied to the host system's refresh rate (which seems to be somewhere around 59.9 Hz).  Under this regime, the sound thread is starved much of the time, which means there's a timing mismatch somewhere between the sound thread and the CPU thread and the video (main) thread.

Other considerations: Even though we know the exact amount of cycles for one frame (17030 cycles to be exact), because the video frame rate is slightly under 60 (~59.92) the amount of time those cycles take can't be tied to the host system refresh rate, as they won't be the same (it will have about 8,000 or so more cycles in one second than it should have using 60 frames per second as the base frequency).  However, we do know that the system clock is 14.318180 MHz, and we do know that 1 out of every 65 cycles will take 2 extra ticks of the system clock (cycles are normally 14 ticks of the system clock).  So, by virtue of this, we know how long one frame is in seconds exactly (which would be (((65 * 14) + 2) * 262) / 14318180 = 16.688154500083 milliseconds).

So we need to decouple the CPU thread from the host video thread, and have the CPU frame run at its rate so that it will complete its running in its alloted time.  We also need to have a little bit of cushion for the sound thread, so that its buffer doesn't starve.  Assuming we get the timing correct, it will pull ahead and fall behind and all average out in the end.


*/

// Load disk image if provided at CLI
// Load command-line floppy images in the order supplied.  Failed images do
// not consume a drive, so the next valid floppy still gets the first free slot.
//	if(commandLineFloppyImage)
//	{
//		if (!floppyDrive[0].LoadImage(commandLineFloppyImage))
//		{
//			printf( "Could not load floppy disk image: %s \n", commandLineFloppyImage);
//			ReportBadImage(commandLineFloppyImage);
//		}
//	}
	uint8_t nextFloppyDrive = 0;
	const char *commandLineExtraFloppyImage = NULL;
	for (unsigned int i = 0; i < commandLineFloppyImageCount; ++i) {
		if (nextFloppyDrive >= 2) {
			if (!commandLineExtraFloppyImage) {
				commandLineExtraFloppyImage = commandLineFloppyImages[i].c_str();
			}
			continue;
		}
		if (floppyDrive[0].LoadImage(commandLineFloppyImages[i].c_str(), nextFloppyDrive)) {
			++nextFloppyDrive;
		} else {
			printf("Could not load floppy disk image: %s \n", commandLineFloppyImages[i].c_str());
			ReportBadImage(commandLineFloppyImages[i].c_str());
		}
	}

	if (settings.autoStateSaving)
	{
		// Try the resolved path when a floppy, hard drive, or explicit filename
		// is available.  Otherwise use the no-media fallback filename.
		if (floppyDrive[0].ImagePath(0)[0] || HardDriveIsMounted() || settings.autoStatePath[0]) {
			autoStateLoadAttempted = true;
			std::string autoStatePath = ResolveStatePath();
			FILE *probe = fopen(autoStatePath.c_str(), "rb");
			if (probe) {
				fclose(probe);
				if (!LoadApple2State(autoStatePath.c_str()))
					WriteLog("Unable to use Apple2 state file '%s'!\n", autoStatePath.c_str());
			}
		} else {
			// Retain the no-disk fallback for sessions that explicitly used it.
			FILE *probe = fopen("SaveState.sws", "rb");
			if (probe) {
				fclose(probe);
				autoStateLoadAttempted = true;
				LoadApple2State("SaveState.sws");
			}
		}
	}

//	if (!hdImageOK)
//	{
//		const char * hdName = (commandLineHDImage ? commandLineHDImage : settings.hd[0]);
//		printf("Could not load hard disk image: %s \n", hdName);
//		ReportBadImage(hdName);
//	}
	if (commandLineHDError) {
		printf("Could not load hard disk image: %s \n", commandLineHDError);
		ReportBadImage(commandLineHDError);
	}
	if (commandLineExtraHDImage) {
		WriteLog("HD: A second hard drive image was supplied ('%s'); only one hard drive is supported.\n", commandLineExtraHDImage);
		SpawnErrorMessage("Only one hard drive is supported");
	}
	if (!commandLineHDImageCount && !hdImageOK)
	{
		//const char * hdName = settings.hd[0];
		printf("Could not load hard disk image: %s \n", commandLineHDError);
		ReportBadImage(commandLineHDError);
	}
	if (commandLineExtraFloppyImage) {
		WriteLog("FLOPPY: A third floppy image was supplied ('%s'); only two floppy drives are available.\n", commandLineExtraFloppyImage);
		SpawnErrorMessage("Only two floppy drives are supported");
	}
	if (commandLineTooManyImages) {
		WriteLog("CLI: More than three image arguments supplied; arguments after the third were ignored.\n");
		SpawnErrorMessage("Only three command-line images are supported");
	}
	if (zipContainsTooManyImages) {
		SpawnErrorMessage("ZIP contains too many disks; extract it manually");
	}

	running = true;
	InitializeEventList();
	// Set frame to fire at 1/60 s interval
//	SetCallbackTime(FrameCallback, 16666.66666667);
	// Set up blinking at 1/4 s intervals
//	SetCallbackTime(BlinkTimer, 250000);
	// (262 lines, 17,030 CPU cycles).
	SetCallbackTime(FrameCallback, 16688.154500083);
	startTicks = SDL_GetTicks();

#ifdef THREADED_65C02
	// Kick off the CPU...
	cpuCond = SDL_CreateCond();
	cpuMutex = SDL_CreateMutex();
	mainSem = SDL_CreateSemaphore(1);
	cpuThread = SDL_CreateThread(CPUThreadFunc, NULL, NULL);
//Hmm... CPU does POST (+1), wait, then WAIT (-1)
//	SDL_sem * mainMutex = SDL_CreateMutex();
#endif

	WriteLog("Entering main loop...\n");

	while (running)
	{
#ifdef CPU_CLOCK_CHECKING
		double timeToNextEvent = GetTimeToNextEvent();
#endif
#ifndef THREADED_65C02
		Execute65C02(&mainCPU, USEC_TO_M6502_CYCLES(timeToNextEvent));

	#ifdef CPU_CLOCK_CHECKING
totalCPU += USEC_TO_M6502_CYCLES(timeToNextEvent);
	#endif
#endif
		HandleNextEvent();
	}

#ifdef THREADED_65C02
WriteLog("Main: cpuFinished = true;\n");
	cpuFinished = true;

	// The CPU thread may be waiting for the frame tick, for the semaphore token
	// (if we're powered off), or be in the middle of a frame/turbo run.  A
	// single signal can be missed if it isn't waiting yet, so keep releasing
	// both until it has really left.
WriteLog("Main: releasing CPU thread...\n");
	while (!cpuExited)
	{
		SDL_SemPost(mainSem);
		SignalCPUThread();
		SDL_Delay(1);
	}
#endif

WriteLog("Main: SDL_WaitThread(cpuThread, NULL);\n");
	SDL_WaitThread(cpuThread, NULL);
WriteLog("Main: SDL_DestroyCond(cpuCond);\n");
	SDL_DestroyCond(cpuCond);
	SDL_DestroyMutex(cpuMutex);
	SDL_DestroySemaphore(mainSem);

	// Autosave state here, if requested...
	if (settings.autoStateSaving) {
		std::string autoStatePath = ResolveStatePath();
		SaveApple2State(autoStatePath.c_str());
	}

	floppyDrive[0].SaveImage(0);
	floppyDrive[0].SaveImage(1);

#if 0
#include "dis65c02.h"
static char disbuf[80];
uint16_t pc=0xA000;
while (pc < 0xA3FF)
{
	pc += Decode65C02(&mainCPU, disbuf, pc);
	WriteLog("%s\n", disbuf);
}
#endif

	SaveSettings();
	OSK_Cleanup();
	SoundDone();
	GameControllerDone();
	VideoDone();
	LogDone();

	return 0;
}

//
// Apple //e scancodes. Tables are normal (0), +CTRL (1), +SHIFT (2),
// +CTRL+SHIFT (3). Order of keys is:
// Delete, left, tab, down, up, return, right, escape
// Space, single quote, comma, minus, period, slash
// Numbers 0-9
// Semicolon, equals, left bracket, backslash, right bracket, backquote
// Letters a-z (lowercase)
//
// N.B.: The Apple //e keyboard maps its shift characters like most modern US
//       keyboards, so this table should suffice for the shifted keys just
//       fine.
//
uint8_t apple2e_keycode[4][56] = {
	{	// Normal
		0x7F, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x15, 0x1B,
		0x20, 0x27, 0x2C, 0x2D, 0x2E, 0x2F,
		0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
		0x3B, 0x3D, 0x5B, 0x5C, 0x5D, 0x60,
		0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A,
		0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x74,
		0x75, 0x76, 0x77, 0x78, 0x79, 0x7A
	},
	{	// With CTRL held
		0x7F, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x15, 0x1B,
		0x20, 0x27, 0x2C, 0x1F, 0x2E, 0x2F,
		0x30, 0x31, 0x00, 0x33, 0x34, 0x35, 0x1E, 0x37, 0x38, 0x39,
		0x3B, 0x3D, 0x1B, 0x1C, 0x1D, 0x60,
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
		0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14,
		0x15, 0x16, 0x17, 0x18, 0x19, 0x1A
	},
	{	// With Shift held
		0x7F, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x15, 0x1B,
		0x20, 0x22, 0x3C, 0x5F, 0x3E, 0x3F,
		0x29, 0x21, 0x40, 0x23, 0x24, 0x25, 0x5E, 0x26, 0x2A, 0x28,
		0x3A, 0x2B, 0x7B, 0x7C, 0x7D, 0x7E,
		0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A,
		0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x53, 0x54,
		0x55, 0x56, 0x57, 0x58, 0x59, 0x5A
	},
	{	// With CTRL+Shift held
		0x7F, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x15, 0x1B,
		0x20, 0x22, 0x3C, 0x1F, 0x3E, 0x3F,
		0x29, 0x21, 0x00, 0x23, 0x24, 0x25, 0x1E, 0x26, 0x2A, 0x28,
		0x3A, 0x2B, 0x1B, 0x1C, 0x1D, 0x7E,
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
		0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14,
		0x15, 0x16, 0x17, 0x18, 0x19, 0x1A
	}
};

static bool capsLockOn = true;

/* CapsLock track & toggle for OSK */
bool Apple2CapsLockIsOn(void) {
	return capsLockOn;
}
void Apple2ToggleCapsLock(void) {
	capsLockOn = !capsLockOn;
	SpawnMessage("Caps Lock: %s", capsLockOn ? "ON" : "OFF");
}

// Called by the OSK (Apple II button 0 = Open Apple, 1 = Closed Apple)
void Apple2OSKPressButton(int button)
{
	if ((button < 0) || (button > 1)) {
		return;
	}

	if ((oskButton[button].holdFrames > 0) || (oskButton[button].gapFrames > 0))
	{
		oskButton[button].queued = true;
		return;
	}

	oskButton[button].holdFrames = OSK_BTN_HOLD_FRAMES;
	SDL_AtomicSet(&oskButtonDown[button], 1);
}

// Used by the MMU's button reads
bool Apple2OSKButtonIsDown(int button)
{
	return (button >= 0) && (button <= 1) && (SDL_AtomicGet(&oskButtonDown[button]) != 0);
}

// Advance the OSK button state machines once per emulated frame
static void OSKButtonsTick(void)
{
	for (int b = 0; b < 2; b++)
	{
		if (oskButton[b].holdFrames > 0)
		{
			if (--oskButton[b].holdFrames == 0)
			{
				SDL_AtomicSet(&oskButtonDown[b], 0);
				oskButton[b].gapFrames = OSK_BTN_GAP_FRAMES;
			}
		}
		else if (oskButton[b].gapFrames > 0)
		{
			if (--oskButton[b].gapFrames == 0 && oskButton[b].queued)
			{
				oskButton[b].queued = false;
				oskButton[b].holdFrames = OSK_BTN_HOLD_FRAMES;
				SDL_AtomicSet(&oskButtonDown[b], 1);
			}
		}
	}
}

static uint32_t frameCount = 0;
static void FrameCallback(void)
{
	SDL_Event event;
	uint8_t keyIndex;

	// Decide whether the emulated machine is due for a new frame.  The host
	// may call at its own refresh rate (vsync); when we're early we just
	// redraw/present the last frame, and when it's time we run one more.
	const uint64_t nowTicks = SDL_GetPerformanceCounter();

	if (!emuFrameDueValid)
	{
		emuFrameTicks = (double)SDL_GetPerformanceFrequency() * (APPLE2_FRAME_USEC / 1000000.0);
		emuFrameDue = (double)nowTicks;
		emuFrameDueValid = true;
	}

	bool runEmuFrame = ((double)nowTicks >= emuFrameDue);

	if (runEmuFrame)
	{
		emuFrameDue += emuFrameTicks;

		// If we've fallen way behind (window drag, suspend, breakpoint, etc.)
		// don't try to catch up, just resynchronize.
		if ((double)nowTicks - emuFrameDue > emuFrameTicks * 4.0) {
			emuFrameDue = (double)nowTicks + emuFrameTicks;
		}

		frameTimePtr = (frameTimePtr + 1) % 60;
		frameTime[frameTimePtr] = startTicks;
	}

	// Software that uses the mouse as a relative device gets the host mouse
	// captured, so it never runs out of room to move.  Holding Ctrl lets go
	// of it (for getting at the sidebar, or leaving the window).
	bool wantRelative = MouseCardWantsRelative() && !GUIHasMouse() && !(SDL_GetModState() & KMOD_CTRL) && !OSK_IsVisible();

	if (wantRelative != relativeMouse) {
		SDL_SetRelativeMouseMode(wantRelative ? SDL_TRUE : SDL_FALSE);
		relativeMouse = wantRelative;
		relativeAccumX = relativeAccumY = 0.0f;
	}

	while (SDL_PollEvent(&event))
	{
		// Keep the custom cursor in sync even when the OSK consumes mouse motion.
		if (event.type == SDL_MOUSEMOTION && !relativeMouse) {
			custMouse.setPosition(event.motion.x, event.motion.y);
		}

		// Right-click is reserved for toggling the OSK.
		if ((event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) &&
			event.button.button == SDL_BUTTON_RIGHT) {
			if (event.type == SDL_MOUSEBUTTONDOWN) {
				OSK_Toggle();
				if (OSK_IsVisible()) {
					ReleaseRelativeMouseForOSK();
				}
			}
			continue;
		}

		if (OSK_HandleEvent(&event)) {
			if (OSK_IsVisible()) {
				ReleaseRelativeMouseForOSK();
			}
			continue;
		}

		GameControllerHandleEvent(event);

		switch (event.type)
		{
		case SDL_KEYDOWN:
			// We do our own repeat handling thank you very much! :-)
			if (event.key.repeat != 0) {
				break;
			}

			// Start with caps lock on by default
			if (event.key.keysym.sym == SDLK_CAPSLOCK)
			{
				capsLockOn = !capsLockOn;
				SpawnMessage("Caps Lock: %s", capsLockOn ? "ON" : "OFF");
				break;
			}

			// This breaks IMEs and the like, but we'll do simple for now
			if (GUI::KeyDown(event.key.keysym.sym)) {
				break;
			}

			// Use CTRL+SHIFT+Q to exit, as well as the usual window decoration
			// method
			if ((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.mod & KMOD_SHIFT)
				&& (event.key.keysym.sym == SDLK_q))
			{
				running = false;
				// We return here, because we don't want to pick up any
				// spurious keypresses with our exit sequence.
				return;
			}

			// CTRL+RESET key emulation (mapped to CTRL+HOME)
			if (((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.sym == SDLK_HOME)) ||
			/* Alternatively mapped to CTRL+SHIFT+R */
				((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.mod & KMOD_SHIFT)
				&& (event.key.keysym.sym == SDLK_r)) ||
			/* and to CTRL+KEYPAD_7 */
				((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.sym == SDLK_KP_7)))
			{
//seems to leave the machine in an inconsistent state vis-a-vis the language card... [does it anymore?]
				resetKeyDown = true;
				resetHoldFrames = 2;	// Guarantees one full CPU frame, even if key-up is instant
				// Need to reset the MMU switches as well on RESET
				intCXROM = false;
				slotC3ROM = false;
				intC8ROM = false;
				break;
			}

			// There has GOT to be a better way of mapping SDLKs to our
			// keyindex. But for now, this should suffice.
			keyIndex = 0xFF;

			switch (event.key.keysym.sym)
			{
			case SDLK_BACKSPACE:    keyIndex =  0; break;
			case SDLK_LEFT:         keyIndex =  1; break;
			case SDLK_TAB:          keyIndex =  2; break;
			case SDLK_DOWN:         keyIndex =  3; break;
			case SDLK_UP:           keyIndex =  4; break;
			case SDLK_RETURN:       keyIndex =  5; break;
			case SDLK_RIGHT:        keyIndex =  6; break;
			case SDLK_ESCAPE:       keyIndex =  7; break;
			case SDLK_SPACE:        keyIndex =  8; break;
			case SDLK_QUOTE:        keyIndex =  9; break;
			case SDLK_COMMA:        keyIndex = 10; break;
			case SDLK_MINUS:        keyIndex = 11; break;
			case SDLK_PERIOD:       keyIndex = 12; break;
			case SDLK_SLASH:        keyIndex = 13; break;
			case SDLK_0:            keyIndex = 14; break;
			case SDLK_1:            keyIndex = 15; break;
			case SDLK_2:            keyIndex = 16; break;
			case SDLK_3:            keyIndex = 17; break;
			case SDLK_4:            keyIndex = 18; break;
			case SDLK_5:            keyIndex = 19; break;
			case SDLK_6:            keyIndex = 20; break;
			case SDLK_7:            keyIndex = 21; break;
			case SDLK_8:            keyIndex = 22; break;
			case SDLK_9:            keyIndex = 23; break;
			case SDLK_SEMICOLON:    keyIndex = 24; break;
			case SDLK_EQUALS:       keyIndex = 25; break;
			case SDLK_LEFTBRACKET:  keyIndex = 26; break;
			case SDLK_BACKSLASH:    keyIndex = 27; break;
			case SDLK_RIGHTBRACKET: keyIndex = 28; break;
			case SDLK_BACKQUOTE:    keyIndex = 29; break;
			case SDLK_a:            keyIndex = 30; break;
			case SDLK_b:            keyIndex = 31; break;
			case SDLK_c:            keyIndex = 32; break;
			case SDLK_d:            keyIndex = 33; break;
			case SDLK_e:            keyIndex = 34; break;
			case SDLK_f:            keyIndex = 35; break;
			case SDLK_g:            keyIndex = 36; break;
			case SDLK_h:            keyIndex = 37; break;
			case SDLK_i:            keyIndex = 38; break;
			case SDLK_j:            keyIndex = 39; break;
			case SDLK_k:            keyIndex = 40; break;
			case SDLK_l:            keyIndex = 41; break;
			case SDLK_m:            keyIndex = 42; break;
			case SDLK_n:            keyIndex = 43; break;
			case SDLK_o:            keyIndex = 44; break;
			case SDLK_p:            keyIndex = 45; break;
			case SDLK_q:            keyIndex = 46; break;
			case SDLK_r:            keyIndex = 47; break;
			case SDLK_s:            keyIndex = 48; break;
			case SDLK_t:            keyIndex = 49; break;
			case SDLK_u:            keyIndex = 50; break;
			case SDLK_v:            keyIndex = 51; break;
			case SDLK_w:            keyIndex = 52; break;
			case SDLK_x:            keyIndex = 53; break;
			case SDLK_y:            keyIndex = 54; break;
			case SDLK_z:            keyIndex = 55; break;
			}

			// Stuff the key in if we have a valid one...
			if (keyIndex != 0xFF)
			{
				// Ignore a second key-down for a key already in the held-key
				// buffer. Identify physical keys by scancode, not keycode.
				if (keyDownCount > 0)
				{
					bool alreadyHeld = false;
					for (uint8_t i = 0; i < keyDownCount; i++)
					{
						if ((event.key.keysym.scancode != SDL_SCANCODE_UNKNOWN &&
							 event.key.keysym.scancode == keysHeldScancode[i]) ||
							(event.key.keysym.scancode == SDL_SCANCODE_UNKNOWN &&
							 event.key.keysym.sym == keysHeld[i]))
						{
							alreadyHeld = true;
							break;
						}
					}
					if (alreadyHeld) {
						break;
					}
				}

				// Handle Shift, CTRL, & Shift+CTRL combos
				uint8_t table = 0;

				if (event.key.keysym.mod & KMOD_CTRL) {
					table |= 1;
				}

				if (event.key.keysym.mod & KMOD_SHIFT) {
					table |= 2;
				}

				lastKeyPressed = apple2e_keycode[table][keyIndex];
				keyDown = true;

				// Handle Caps Lock
//				if ((SDL_GetModState() & KMOD_CAPS)
//					&& (lastKeyPressed >= 0x61) && (lastKeyPressed <= 0x7A))
//					lastKeyPressed -= 0x20;
				if (capsLockOn)
				{
					if ((lastKeyPressed >= 0x61) && (lastKeyPressed <= 0x7A)) {
						lastKeyPressed -= 0x20;
					}
					else if ((lastKeyPressed >= 0x41) && (lastKeyPressed <= 0x5A)) {
						lastKeyPressed += 0x20;
					}
				}

				// Handle key repeat if the key hasn't been held
				keyDelay = 15;
				keyDownCount++;

				// Buffer the key held. Note that the last key is always
				// stuffed into keysHeld[0].
				if (keyDownCount >= 2)
				{
					keysHeld[1] = keysHeld[0];
					keysHeldScancode[1] = keysHeldScancode[0];
					keysHeldAppleCode[1] = keysHeldAppleCode[0];

					if (keyDownCount > 2) {
						keyDownCount = 2;
					}
				}

				keysHeld[0] = event.key.keysym.sym;
				keysHeldScancode[0] = event.key.keysym.scancode;
				keysHeldAppleCode[0] = lastKeyPressed;
				break;
			}

			if (event.key.keysym.sym == SDLK_PAUSE)
			{
				pauseMode = !pauseMode;

				if (pauseMode)
				{
					SoundPause();
					SpawnMessage("*** PAUSED ***");
				}
				else
				{
					SoundResume();
					SpawnMessage("*** RESUME ***");
				}
			}
			// Buttons 0 & 1
			else if (event.key.keysym.sym == SDLK_LALT) {
				openAppleDown = true;
			}
			else if (event.key.keysym.sym == SDLK_RALT) {
				closedAppleDown = true;
			}
			else if (event.key.keysym.sym == SDLK_F2) {
				TogglePalette();
			}
			else if (event.key.keysym.sym == SDLK_F3) {
				CycleScreenTypes();
			}
			else if (event.key.keysym.sym == SDLK_F4) {
				ToggleTickDisplay();
			}
			else if (event.key.keysym.sym == SDLK_F5)
			{
				VolumeDown();
				settings.speakerVolume = (GetVolume() * 100 + 8) / 16;
				char volStr[19] = "[****************]";

				for(int i=GetVolume(); i<16; i++) {
					volStr[1 + i] = '-';
				}

				SpawnMessage("Volume: %s", volStr);
			}
			else if (event.key.keysym.sym == SDLK_F6)
			{
				VolumeUp();
				settings.speakerVolume = (GetVolume() * 100 + 8) / 16;
				char volStr[19] = "[****************]";

				for(int i=GetVolume(); i<16; i++) {
					volStr[1 + i] = '-';
				}

				SpawnMessage("Volume: %s", volStr);
			}
			else if (event.key.keysym.sym == SDLK_F7)
			{
				// 4th root of 2 is ~1.18920711500272 (~1.5 dB)
				// This attenuates by ~3 dB
			//	VAY_3_8910::maxVolume /= 1.4142135f;
			//	SpawnMessage("MB Volume: %d", (int)VAY_3_8910::maxVolume);
				settings.mockingboardVolume -= 10;
				if (settings.mockingboardVolume < 0) settings.mockingboardVolume = 0;
				VAY_3_8910::maxVolume = 8192.0f * (settings.mockingboardVolume / 100.0f);
				SpawnMessage("MB Volume: %d%%", settings.mockingboardVolume);
			}
			else if (event.key.keysym.sym == SDLK_F8)
			{
			//	VAY_3_8910::maxVolume *= 1.4142135f;
			//	SpawnMessage("MB Volume: %d", (int)VAY_3_8910::maxVolume);
				settings.mockingboardVolume += 10;
				if (settings.mockingboardVolume > MAX_MOCKINGBOARD_VOLUME) {
					settings.mockingboardVolume = MAX_MOCKINGBOARD_VOLUME;
				}
				VAY_3_8910::maxVolume = 8192.0f * (settings.mockingboardVolume / 100.0f);
				SpawnMessage("MB Volume: %d%%", settings.mockingboardVolume);
			}
			else if (event.key.keysym.sym == SDLK_F9)
			{
				floppyDrive[0].CreateBlankImage(1);
			//	SpawnMessage("Image cleared...");
			}
			else if (event.key.keysym.sym == SDLK_F10)
			{
				floppyDrive[0].SwapImages();
			//	SpawnMessage("Image swapped...");
			}
			// Toggle the disassembly process
			else if (event.key.keysym.sym == SDLK_F11)
			{
				dumpDis = !dumpDis;
				SpawnMessage("Trace: %s", (dumpDis ? "ON" : "OFF"));
			}
			else if (event.key.keysym.sym == SDLK_F12)
			{
				if (!fullscreenDebounce)
				{
					ToggleFullScreen();
					fullscreenDebounce = true;
				}
			}

			break;

		case SDL_KEYUP:
			if (event.key.keysym.sym == SDLK_F12) {
				fullscreenDebounce = false;
			}
			// Paddle buttons 0 & 1
			else if (event.key.keysym.sym == SDLK_LALT) {
				openAppleDown = false;
			}
			else if (event.key.keysym.sym == SDLK_RALT) {
				closedAppleDown = false;
			}
			// Soft Reset (Ctrl+Reset on real Apple II)
			else if ((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.sym == SDLK_HOME)) {
				resetKeyDown = false;
			}
			else if ((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.sym == SDLK_r)) {
				resetKeyDown = false;
			}
			else if ((event.key.keysym.mod & KMOD_CTRL)
				&& (event.key.keysym.sym == SDLK_KP_7)) {
				resetKeyDown = false;
			}
			else
			{
				// Handle key buffering 'key up' event (2 key rollover).
				// Match the physical key by scancode so consecutive keys (or
				// keys with similar layout-dependent keycodes) cannot release
				// the wrong entry. Fall back to keycode if SDL has no scancode.
//				if ((keyDownCount == 1) && (event.key.keysym.sym == keysHeld[0]))
				const bool releasedKey0 = keyDownCount > 0 &&
					((event.key.keysym.scancode != SDL_SCANCODE_UNKNOWN &&
					  event.key.keysym.scancode == keysHeldScancode[0]) ||
					 (event.key.keysym.scancode == SDL_SCANCODE_UNKNOWN &&
					  event.key.keysym.sym == keysHeld[0]));
				const bool releasedKey1 = keyDownCount > 1 &&
					((event.key.keysym.scancode != SDL_SCANCODE_UNKNOWN &&
					  event.key.keysym.scancode == keysHeldScancode[1]) ||
					 (event.key.keysym.scancode == SDL_SCANCODE_UNKNOWN &&
					  event.key.keysym.sym == keysHeld[1]));

				if (releasedKey0)
				{
					keyDownCount--;
//					keyDelay = 0;	// Reset key delay
//				}
//				else if (keyDownCount == 2)
//				{
//					if (event.key.keysym.sym == keysHeld[0])
					if (keyDownCount == 1)
					{
//						keyDownCount--;
						keysHeld[0] = keysHeld[1];
						keysHeldScancode[0] = keysHeldScancode[1];
						keysHeldAppleCode[0] = keysHeldAppleCode[1];
					}
//					else if (event.key.keysym.sym == keysHeld[1])
//					{
//						keyDownCount--;
//					}
					else
						keyDelay = 0;	// Reset key delay when no keys remain
				}
				else if (releasedKey1)
				{
					keyDownCount--;
				}
			}

			break;

		case SDL_MOUSEBUTTONDOWN:
			if (event.button.button == SDL_BUTTON_LEFT) {
				GUI::MouseDown(event.button.x, event.button.y, event.motion.state);
			}

			if (event.button.button == SDL_BUTTON_LEFT && !GUIHasMouse()) {
				MouseCardHostButton(true);
			}

			break;

		case SDL_MOUSEBUTTONUP:
			if (event.button.button == SDL_BUTTON_LEFT) {
				GUI::MouseUp(event.button.x, event.button.y, event.motion.state);
			}

			// Always let go, even if the GUI grabbed the mouse in the meantime
			if (event.button.button == SDL_BUTTON_LEFT) {
				MouseCardHostButton(false);
			}

			break;

		case SDL_MOUSEMOTION:
			if (relativeMouse) {
				// Captured host mouse.  Convert it from window pixels to
				// the logical pixels that the card works in and keep the
				// fractions so slow movement isn't lost.
				float scaleX = 1.0f, scaleY = 1.0f;
				SDL_RenderGetScale(sdlRenderer, &scaleX, &scaleY);
				relativeAccumX += event.motion.xrel / (scaleX > 0.0f ? scaleX : 1.0f);
				relativeAccumY += event.motion.yrel / (scaleY > 0.0f ? scaleY : 1.0f);
				int dx = (int)relativeAccumX, dy = (int)relativeAccumY;
				relativeAccumX -= dx;
				relativeAccumY -= dy;
				MouseCardHostRelative(dx, dy);
				break;
			}

			GUI::MouseMove(event.motion.x, event.motion.y, event.motion.state);
			custMouse.setPosition(event.motion.x, event.motion.y);

			// Hand the position to the Mouse Card unless the GUI has the mouse
			if (!GUIHasMouse()) {
				MouseCardHostButton((event.motion.state & SDL_BUTTON_LMASK) != 0);

				MouseCardHostMove(event.motion.x, event.motion.y,
					VIRTUAL_SCREEN_WIDTH - 1 - MOUSE_EDGE_MARGIN, VIRTUAL_SCREEN_HEIGHT - 1);
			}

			// Handle mouse showing when the mouse is hidden...
//			if (hideMouseTimeout == -1) {
				SDL_ShowCursor(0);
//			}

//			hideMouseTimeout = 60;
//			hideMouseTimeout = 360;
			hideMouseTimeout = 6000;
			break;

		case SDL_WINDOWEVENT:
			if (event.window.event == SDL_WINDOWEVENT_LEAVE) {
				GUI::MouseMove(0, 0, 0);
			}
			break;

		case SDL_QUIT:
			running = false;
		}
	}

	GameControllerUpdate();

	// Host milliseconds since the last callback (clamped so a stall can't wrap)
	const uint32_t nowMs = SDL_GetTicks();
	uint32_t hideDeltaMs = nowMs - lastHideMouseTicks;
	lastHideMouseTicks = nowMs;
	if (hideDeltaMs > 1000) {
		hideDeltaMs = 1000;
	}

	// Hide the mouse if it's been 6s since the last time it was moved
	// N.B.: Should disable mouse hiding if it's over the GUI...
	if ((hideMouseTimeout > 0) && !(GUI::sidebarState == SBS_SHOWN || DiskSelector::showWindow == true || Config::showWindow == true)) {
		// Count down in real time, so it doesn't depend on the host refresh
		hideMouseTimeout = (hideMouseTimeout > (int16_t)hideDeltaMs ? hideMouseTimeout - (int16_t)hideDeltaMs : 0);
	}
//	else if (hideMouseTimeout == 0)
//	{
//		hideMouseTimeout--;
//		SDL_ShowCursor(0);
//	}

	// Stuff the Apple keyboard buffer, if any keys are pending
	// N.B.: May have to simulate the key repeat delay too [yup, sure do]
	//       According to "Understanding the Apple IIe", the initial delay is
	//       between 32 & 48 jiffies and the repeat is every 4 jiffies.
	//if (keyDownCount > 0)
	if (runEmuFrame && (keyDownCount > 0))
	{
		keyDelay--;

		if (keyDelay == 0)
		{
			keyDelay = 3;
			lastKeyPressed = keysHeldAppleCode[0];
			keyDown = true;
		}
	}

	ProcessPendingStateRequest();

	// Handle power request from the GUI
	if (powerStateChangeRequested)
	{
		if (GUI::powerOnState)
		{
			pauseMode = false;
			// Unlock the CPU thread...
			SDL_SemPost(mainSem);
		}
		else
		{
			pauseMode = true;
			// Make the CPU thread leave disk turbo and park at the end of its
			// frame; the semaphore is only handed back once it's really stopped.
			cpuInterrupt = true;
			// Should lock until CPU thread is waiting...
			SDL_SemWait(mainSem);
			cpuInterrupt = false;
			ResetApple2State();
		}

		powerStateChangeRequested = false;
	}

	if (runEmuFrame)
	{
		blinkTimer = (blinkTimer + 1) & 0x1F;

		if (blinkTimer == 0) {
			flash = !flash;
		}
	}

	// Render the Apple screen + GUI overlay
	RenderAppleScreen(sdlRenderer);
	RenderDiskActivity(sdlRenderer);
	RenderHardDriveActivity(sdlRenderer);
	GUI::Render(sdlRenderer);
	OSK_Draw(sdlRenderer);
	// While the Apple software has the mouse on, it draws its own pointer
	if (OSK_IsVisible() || ((hideMouseTimeout > 0) && !(MouseCardIsActive() && !GUIHasMouse()))) {
		custMouse.draw(sdlRenderer);
	}
	SDL_RenderPresent(sdlRenderer);
	OSK_EndFrame();
	// These are counted in emulated frames, so only advance on those
	if (runEmuFrame) {
		OSKButtonsTick();
	}
//	SetCallbackTime(FrameCallback, 16666.66666667);
	SetCallbackTime(FrameCallback, 16688.154500083);

#ifdef CPU_CLOCK_CHECKING
//We know it's stopped, so we can get away with this...
counter++;
if (counter == 60)
{
	uint64_t clock = GetCurrentV65C02Clock();
//totalCPU += (uint32_t)(clock - lastClock);

	printf("Executed %u cycles...\n", (uint32_t)(clock - lastClock));
	lastClock = clock;
//	totalCPU = 0;
	counter = 0;
}
#endif

// This is the problem: If you set the interval to 16, it runs faster than
// 1/60s per frame.  If you set it to 17, it runs slower.  What we need is to
// have it do 16 for one frame, then 17 for two others.  Then it should average
// out to 1/60s per frame every 3 frames.  [And now it does!]
// Maybe we need a higher resolution timer, as the SDL_GetTicks() (in ms) seems
// to jitter all over the place...
	frameCount = (frameCount + 1) % 3;
//	uint32_t waitFrameTime = 17 - (frameCount == 0 ? 1 : 0);
	// Get number of ticks burned in this frame, for displaying elsewhere
#if 0
	frameTicks = SDL_GetTicks() - startTicks;
#else
	frameTicks = ((SDL_GetPerformanceCounter() - startTicks) * 1000) / SDL_GetPerformanceFrequency();
#endif

	// Wait for next frame...
//	while (SDL_GetTicks() - startTicks < waitFrameTime)
//		SDL_Delay(1);

//	startTicks = SDL_GetTicks();
	startTicks = SDL_GetPerformanceCounter();

//let's wait, then signal...
//works longer, but then still falls behind... [FIXED, see above]
#ifdef THREADED_65C02
	if (runEmuFrame && !pauseMode) {
		SignalCPUThread();//OK, let the CPU go another frame...
	}
#endif

	// The latched RESET press only counts down on emulated frames
	if (runEmuFrame && (resetHoldFrames > 0)) {
		resetHoldFrames--;
	}

	// If vsync isn't actually throttling (compositor/driver ignoring it, or
	// a very high refresh rate), don't spin the host CPU waiting for the next
	// emulated frame.
	if (!runEmuFrame)
	{
		double remainingMs = (emuFrameDue - (double)SDL_GetPerformanceCounter()) * 1000.0 / (double)SDL_GetPerformanceFrequency();

		if (remainingMs > 2.0) {
			SDL_Delay(1);
		}
	}
}

static void BlinkTimer(void)
{
	// Set up blinking at 1/4 sec intervals
	flash = !flash;
	SetCallbackTime(BlinkTimer, 250000);
}

/*
Next problem is this: How to have events occur and synchronize with the rest
of the threads?

  o Have the CPU thread manage the timer mechanism? (need to have a method of carrying
    remainder CPU cycles over...)

One way would be to use a fractional accumulator, then subtract 1 every
time it overflows. Like so:

double overflow = 0;
uint32_t time = 20;
while (!done)
{
	Execute6808(&soundCPU, time);
	overflow += 0.289115646;
	if (overflow > 1.0)
	{
		overflow -= 1.0;
		time = 21;
	}
	else
		time = 20;
}
*/
