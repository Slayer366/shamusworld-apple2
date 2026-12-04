//
// Apple 2 floppy disk support
//
// by James Hammons
// (c) 2005-2019 Underground Software
//
// JLH = James Hammons <jlhamm@acm.org>
//
// WHO  WHEN        WHAT
// ---  ----------  -----------------------------------------------------------
// JLH  12/03/2005  Created this file
// JLH  12/15/2005  Fixed nybblization functions to work properly
// JLH  12/27/2005  Added blank disk creation, fixed saving to work properly
//

#include "floppydrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple2.h"
#include "crc32.h"
#include "fileio.h"
#include "firmware/firmware.h"
#include "log.h"
#include "mmu.h"
#include "video.h"		// For message spawning


enum { IO_MODE_READ, IO_MODE_WRITE };

// Misc. arrays (read only) that are needed

static const uint8_t bitMask[8] = { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 };

// How long (in sequencer clocks, 2 per CPU cycle) a finished-but-unread NIB
// byte stays deliverable after the LSS has cleared the data register.  Some
// loaders read their first data nibble a few cycles after the LSS's ~8
// cycle window has closed.  32 clocks = 16 cycles.
#define NIB_GRACE_CLOCKS	32

static const uint8_t sequencerROM[256] = {
	0x18, 0x18, 0x18, 0x18, 0x0A, 0x0A, 0x0A, 0x0A,
	0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, // $00
	0x2D, 0x38, 0x2D, 0x38, 0x0A, 0x0A, 0x0A, 0x0A,
	0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, // $10
	0x38, 0x28, 0xD8, 0x08, 0x0A, 0x0A, 0x0A, 0x0A,
	0x39, 0x39, 0x39, 0x39, 0x3B, 0x3B, 0x3B, 0x3B, // $20
	0x48, 0x48, 0xD8, 0x48, 0x0A, 0x0A, 0x0A, 0x0A,
	0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, // $30
	0x58, 0x58, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, // $40
	0x68, 0x68, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, // $50
	0x78, 0x78, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, // $60
	0x88, 0x88, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88, // $70
	0x98, 0x98, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, // $80
	0x29, 0xA8, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, // $90
	0xBD, 0xB8, 0xCD, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xB9, 0xB9, 0xB9, 0xB9, 0xBB, 0xBB, 0xBB, 0xBB, // $A0
	0x59, 0xC8, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, // $B0
	0xD9, 0xA0, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, // $C0
	0x08, 0xE8, 0xD8, 0xE8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, // $D0
	0xFD, 0xF8, 0xFD, 0xF8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, // $E0
	0x4D, 0xE0, 0xDD, 0xE0, 0x0A, 0x0A, 0x0A, 0x0A,
	0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08  // $F0
};

#if 1 // From UTA2E, but need to double check...
static const uint8_t sequencerROM13[256] = {
//                    vvvv (2, 4, 1, 3)
	0x18, 0x08, 0xD8, 0x18, 0x0A, 0x0A, 0x0A, 0x0A,
	0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, // $00
	0x28, 0x28, 0xD8, 0x28, 0x0A, 0x0A, 0x0A, 0x0A,
	0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, // $10
	0x38, 0x38, 0xD8, 0x38, 0x0A, 0x0A, 0x0A, 0x0A,
	0x39, 0x39, 0x39, 0x39, 0x3B, 0x3B, 0x3B, 0x3B, // $20
	0x48, 0x48, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, // $30
	0x58, 0x58, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, // $40
	0x68, 0x68, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, // $50
	0x78, 0x78, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, // $60
	0x88, 0x88, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88, // $70
	0x98, 0x98, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, // $80
	0x09, 0xA8, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, // $90
	0xBD, 0xB8, 0xCD, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xB9, 0xB9, 0xB9, 0xB9, 0xBB, 0xBB, 0xBB, 0xBB, // $A0
	0x39, 0xC8, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, // $B0
	0xD9, 0xA0, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, // $C0
	0x0D, 0xE8, 0x1D, 0xE8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, // $D0
	0xFD, 0xF8, 0xFD, 0xF8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, // $E0
	0x4D, 0xE0, 0xDD, 0xE0, 0x0A, 0x0A, 0x0A, 0x0A,
	0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08  // $F0
};
#endif
#if 0
static const uint8_t sequencerROM13[256] = {
	0x18, 0x08, 0xD8, 0x18, 0x0A, 0x0A, 0x0A, 0x0A,
	0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
	0x98, 0x98, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98,
	0x38, 0x38, 0xD8, 0x38, 0x0A, 0x0A, 0x0A, 0x0A,
	0x39, 0x39, 0x39, 0x39, 0x3B, 0x3B, 0x3B, 0x3B,
	0xBD, 0xB8, 0xCD, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xB9, 0xB9, 0xB9, 0xB9, 0xBB, 0xBB, 0xBB, 0xBB,
	0x58, 0x58, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58,
	0xD9, 0xA0, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8,
	0x78, 0x78, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78,
	0xFD, 0xF8, 0xFD, 0xF8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8,
	0x28, 0x28, 0xD8, 0x28, 0x0A, 0x0A, 0x0A, 0x0A,
	0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28,
	0x09, 0xA8, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8,
	0x48, 0x48, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48,
	0x39, 0xC8, 0xD9, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8, 0xC8,
	0x68, 0x68, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68,
	0x0D, 0xE8, 0x1D, 0xE8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8,
	0x88, 0x88, 0xD8, 0xD8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88,
	0x4D, 0xE0, 0xDD, 0xE0, 0x0A, 0x0A, 0x0A, 0x0A,
	0x88, 0x08, 0x88, 0x08, 0x88, 0x08, 0x88, 0x08
};
#endif
#if 0
static const uint8_t sequencerROM13[256] = {
	0x88, 0x08, 0xB8, 0x88, 0x0A, 0x0A, 0x0A, 0x0A,
	0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, // $00
	0x98, 0x98, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, // $10
	0xC8, 0xC8, 0xB8, 0xC8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xC9, 0xC9, 0xC9, 0xC9, 0xCB, 0xCB, 0xCB, 0xCB, // $20
	0xDD, 0xD8, 0x3D, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xD9, 0xD9, 0xD9, 0xD9, 0xDB, 0xDB, 0xDB, 0xDB, // $30
	0xA8, 0xA8, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, // $40
	0xB9, 0x50, 0xB9, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xB8, 0xB8, 0xB8, 0xB8, 0xB8, 0xB8, 0xB8, 0xB8, // $50
	0xE8, 0xE8, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, 0xE8, // $60
	0xFD, 0xF8, 0xFD, 0xF8, 0x0A, 0x0A, 0x0A, 0x0A,
	0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, 0xF8, // $70
	0x48, 0x48, 0xB8, 0x48, 0x0A, 0x0A, 0x0A, 0x0A,
	0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48, // $80
	0x09, 0x58, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, 0x58, // $90
	0x28, 0x28, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, // $A0
	0xC9, 0x38, 0xB9, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, // $B0
	0x68, 0x68, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, 0x68, // $C0
	0x0D, 0x78, 0x8D, 0x78, 0x0A, 0x0A, 0x0A, 0x0A,
	0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, // $D0
	0x18, 0x18, 0xB8, 0xB8, 0x0A, 0x0A, 0x0A, 0x0A,
	0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, // $E0
	0x2D, 0x70, 0xBD, 0x70, 0x0A, 0x0A, 0x0A, 0x0A,
	0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08  // $F0
};
#endif
static char nameBuf[MAX_PATH];

// Synthetic images (NIB/NB2 and the sector formats we nibblize ourselves) have
// no sub-nibble timing at all, so nothing on them can legitimately depend on
// the exact moment the LSS clears the data register.  Real WOZ images may.
static inline bool IsSyntheticType(uint8_t type)
{
	return type == DT_NYBBLE || type == DT_DOS33 || type == DT_DOS33_HDR || type == DT_PRODOS;
}

// Static in-line functions, for clarity & speed, for swapping variables
static inline void Swap(uint8_t & a, uint8_t & b)
{
	uint8_t t = a;
	a = b;
	b = t;
}

static inline void Swap(uint32_t & a, uint32_t & b)
{
	uint32_t t = a;
	a = b;
	b = t;
}

static inline void Swap(bool & a, bool & b)
{
	bool t = a;
	a = b;
	b = t;
}

static inline void Swap(uint8_t * & a, uint8_t * & b)
{
	uint8_t * t = a;
	a = b;
	b = t;
}

//
// FloppyDrive class implementation...
//

// Taken by GUI/main-thread operations that change or free drive state.  The
// waiter count tells the CPU thread to leave a gap between frames (even
// during back-to-back turbo frames) to allow access in a safe manner.
struct FloppyGuiLock
{
	FloppyGuiLock(std::atomic<int> & waiters, std::recursive_mutex & mutex): waiters(waiters), mutex(mutex)
	{
		waiters.fetch_add(1, std::memory_order_acq_rel);
		mutex.lock();
	}

	~FloppyGuiLock()
	{
		mutex.unlock();
		waiters.fetch_sub(1, std::memory_order_acq_rel);
	}

	FloppyGuiLock(const FloppyGuiLock &) = delete;
	FloppyGuiLock & operator=(const FloppyGuiLock &) = delete;

	std::atomic<int> & waiters;
	std::recursive_mutex & mutex;
};

void FloppyDrive::BeginCPUFrame(void)
{
	// Let a waiting GUI operation (eject, insert, swap...) in before we start
	// another frame; std::mutex isn't fair and we'd otherwise just grab it back.
	while (guiWaiters.load(std::memory_order_acquire) > 0) {
		std::this_thread::yield();
	}

	stateMutex.lock();
}

void FloppyDrive::EndCPUFrame(void)
{
	stateMutex.unlock();
}

FloppyDrive::FloppyDrive(): motorOn(0), activeDrive(0), ioMode(IO_MODE_READ), ioHappened(false), guiWaiters(0), prngState(1)
{
	phase[0] = phase[1] = 0;
	headPos[0] = headPos[1] = 0;
	trackLength[0] = trackLength[1] = 51200;
	disk[0] = disk[1] = NULL;
	diskSize[0] = diskSize[1] = 0;
	diskType[0] = diskType[1] = DT_EMPTY;
	imageDirty[0] = imageDirty[1] = false;
	imageName[0][0] = imageName[1][0] = 0;			// Zero out filenames
	lastAccessClock = 0;
	accessSeen = false;
	nibPrevValid = false;
	nibLatchPending = false;
	nibLatchByte = 0;
	nibLatchAge = 0;
}

bool FloppyDrive::DriveHasUsableImage(uint8_t driveNum) const
{
	return driveNum < 2 && disk[driveNum] != NULL && diskSize[driveNum] >= 1536 &&
		diskType[driveNum] != DT_EMPTY && diskType[driveNum] != DFT_UNKNOWN;
}

bool FloppyDrive::IsMotorOn(void) const
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	return motorOn != 0;
}

bool FloppyDrive::HasDisk(void) const
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	return activeDrive < 2 && DriveHasUsableImage(activeDrive);
}

bool FloppyDrive::RecentlyAccessed(uint64_t window) const
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	return accessSeen && ((mainCPU.clock - lastAccessClock) < window);
}

FloppyDrive::~FloppyDrive()
{
	if (disk[0]) {
		free(disk[0]);
	}

	if (disk[1]) {
		free(disk[1]);
	}
}

bool FloppyDrive::LoadImage(const char * filename, uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	WriteLog("FLOPPY: Attempting to load image '%s' in drive #%u.\n", filename, driveNum);

	if (driveNum > 1 || filename == NULL)
	{
		WriteLog("FLOPPY: Attempted to load image to drive #%u!\n", driveNum);
		return false;
	}

	// Zero out filename, in case it doesn't load
//	imageName[driveNum][0] = 0;
//probably should load EjectImage() first, so we don't have to dick around with crap
//	uint8_t * buffer = ReadFile(filename, &diskSize[driveNum]);
	uint32_t newDiskSize = 0;
	uint8_t * buffer = ReadFile(filename, &newDiskSize);

	if (buffer == NULL)
	{
		WriteLog("FLOPPY: Failed to open image file '%s'\n", filename);
		return false;
	}

	bool is2MG = false;
	bool forceDOS33 = false;
	bool imageLocked = false;
	uint8_t imageVolume = 0xFE;
	char detectName[MAX_PATH];
	const char * detectFilename = filename;

	if (newDiskSize >= 4 && memcmp(buffer, "2IMG", 4) == 0)
	{
		if (newDiskSize < 64)
		{
			free(buffer);
			WriteLog("FLOPPY: 2MG header is truncated.\n");
			return false;
		}

		const uint32_t headerSize = (uint32_t)buffer[8] | ((uint32_t)buffer[9] << 8);
		const uint32_t version = (uint32_t)buffer[10] | ((uint32_t)buffer[11] << 8);
		const uint32_t imageFormat = (uint32_t)buffer[12] | ((uint32_t)buffer[13] << 8) |
			((uint32_t)buffer[14] << 16) | ((uint32_t)buffer[15] << 24);
		const uint32_t flags = (uint32_t)buffer[16] | ((uint32_t)buffer[17] << 8) |
			((uint32_t)buffer[18] << 16) | ((uint32_t)buffer[19] << 24);
		const uint32_t numBlocks = (uint32_t)buffer[20] | ((uint32_t)buffer[21] << 8) |
			((uint32_t)buffer[22] << 16) | ((uint32_t)buffer[23] << 24);
		const uint32_t dataOffset = (uint32_t)buffer[24] | ((uint32_t)buffer[25] << 8) |
			((uint32_t)buffer[26] << 16) | ((uint32_t)buffer[27] << 24);
		uint32_t dataLength = (uint32_t)buffer[28] | ((uint32_t)buffer[29] << 8) |
			((uint32_t)buffer[30] << 16) | ((uint32_t)buffer[31] << 24);

		if (headerSize != 64 || version != 1 || dataOffset < headerSize || dataOffset > newDiskSize)
		{
			free(buffer);
			WriteLog("FLOPPY: Invalid or unsupported 2MG header.\n");
			return false;
		}

		if (dataLength == 0 && imageFormat == 1 && numBlocks <= UINT32_MAX / 512u) {
			dataLength = numBlocks * 512u;
		}

		const bool sectorImage = (imageFormat <= 1 && dataLength == 143360);
		const bool nibbleImage = (imageFormat == 2 && (dataLength == 232960 || dataLength == 223440));
		if ((!sectorImage && !nibbleImage) || dataLength > newDiskSize - dataOffset)
		{
			free(buffer);
			WriteLog("FLOPPY: Unsupported or invalid 2MG payload (format %u, length %u).\n", imageFormat, dataLength);
			return false;
		}

		memmove(buffer, buffer + dataOffset, dataLength);
		newDiskSize = dataLength;
		imageLocked = (flags & 0x80000000u) != 0;

		if (imageFormat == 0 && (flags & 0x00000100u)) {
			imageVolume = (uint8_t)(flags & 0xFFu);
		}

		if (sectorImage)
		{
			forceDOS33 = (imageFormat == 0);
			strncpy(detectName, imageFormat == 0 ? "disk.dsk" : "disk.po", sizeof(detectName));
			detectName[sizeof(detectName) - 1] = 0;
			detectFilename = detectName;
		}
		is2MG = true;
	}

	// Apple II sector images in this range are known variants of the standard
	// 35-track, 16-sector layout. Normalize to exactly 140K: short images are
	// zero-filled and excess trailing bytes are ignored. This also prevents the
	// sector-to-WOZ converter from reading beyond a short source image.
	const char * sectorExt = strrchr(detectFilename, '.');
	const bool sectorExtension = sectorExt != NULL &&
		(strcasecmp(sectorExt, ".dsk") == 0 || strcasecmp(sectorExt, ".do") == 0 ||
		 strcasecmp(sectorExt, ".po") == 0);
	if (sectorExtension && CheckWOZType(buffer, newDiskSize) == 0 &&
		newDiskSize >= 143105 && newDiskSize <= 143364)
	{
		if (newDiskSize != 143360)
		{
			uint8_t * normalized = (uint8_t *)calloc(143360, 1);
			if (normalized == NULL)
			{
				free(buffer);
				WriteLog("FLOPPY: Not enough memory to normalize sector image.\n");
				return false;
			}
			memcpy(normalized, buffer, newDiskSize < 143360 ? newDiskSize : 143360);
			WriteLog("FLOPPY: Normalized %u-byte sector image to 143360 bytes.\n", newDiskSize);
			free(buffer);
			buffer = normalized;
			newDiskSize = 143360;
		}
 	}

	// Validate/convert the candidate before discarding the image currently in
	// the drive. A failed insertion must not leave a half-loaded disk behind.
	uint8_t * oldDisk = disk[driveNum];
	uint32_t oldDiskSize = diskSize[driveNum];
	uint8_t oldDiskType = diskType[driveNum];
	uint32_t oldTrackLength = trackLength[driveNum];
	uint32_t oldCurrentPos = currentPos[driveNum];

	disk[driveNum] = buffer;
	diskSize[driveNum] = newDiskSize;
	diskType[driveNum] = DFT_UNKNOWN;

	if (!DetectImageType(detectFilename, driveNum, forceDOS33, imageVolume))
	{
		free(disk[driveNum]);
		disk[driveNum] = oldDisk;
		diskSize[driveNum] = oldDiskSize;
		diskType[driveNum] = oldDiskType;
		trackLength[driveNum] = oldTrackLength;
		currentPos[driveNum] = oldCurrentPos;
		WriteLog("FLOPPY: Rejected unsupported or invalid image '%s'.\n", filename);
		return false;
	}


	if (is2MG) {
		((WOZ2 *)disk[driveNum])->writeProtected = imageLocked ? 1 : 0;
	}
 
	if (oldDisk != NULL) {
		free(oldDisk);
	}
	imageDirty[driveNum] = false;
	nibPrevValid = false;
	nibLatchPending = false;
	nibLatchAge = 0;
	strncpy(imageName[driveNum], filename, MAX_PATH);
	imageName[driveNum][MAX_PATH - 1] = 0;

	WriteLog("FLOPPY: Loaded image '%s' for drive #%u.\n", filename, driveNum);

	return true;
}

bool FloppyDrive::SaveImage(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	// Various sanity checks...
	if (driveNum > 1)
	{
		WriteLog("FLOPPY: Attempted to save image to drive #%u!\n", driveNum);
		return false;
	}

	if (diskType[driveNum] == DT_EMPTY || diskType[driveNum] == DFT_UNKNOWN || disk[driveNum] == NULL || diskSize[driveNum] < 1536)
	{
		WriteLog("FLOPPY: No valid image in drive #%u to save\n", driveNum);
		return false;
	}

	if (!imageDirty[driveNum])
	{
		WriteLog("FLOPPY: No need to save unchanged image in drive #%u...\n", driveNum);
		return false;
	}

	char saveName[MAX_PATH];
	strncpy(saveName, imageName[driveNum], sizeof(saveName));
	saveName[sizeof(saveName) - 1] = 0;
	char * ext = strrchr(saveName, '.');
	if (ext != NULL && diskType[driveNum] != DT_WOZ)
	{
		if ((size_t)(ext - saveName) + 5 > sizeof(saveName)) {
			return false;
		}
		strcpy(ext, ".woz");
	}
	return SaveWOZ(saveName, (WOZ2 *)disk[driveNum], diskSize[driveNum]);
}

bool FloppyDrive::SaveImageAs(const char * filename, uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	if (driveNum > 1 || filename == NULL) {
		return false;
	}

	strncpy(imageName[driveNum], filename, MAX_PATH);
	// Ensure a NULL terminated string here, as strncpy() won't terminate the
	// string if the source length is >= MAX_PATH
	imageName[driveNum][MAX_PATH - 1] = 0;
	return SaveImage(driveNum);
}

void FloppyDrive::CreateBlankImage(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	if (driveNum > 1) {
		return;
	}
	uint32_t blankSize;
	uint8_t * blank = InitWOZ(&blankSize);
	if (blank == NULL) {
		return;
	}

	if (disk[driveNum] != NULL) {
		free(disk[driveNum]);
	}

	disk[driveNum] = blank;
	diskSize[driveNum] = blankSize;
	diskType[driveNum] = DT_WOZ;
	imageDirty[driveNum] = false;
	trackLength[driveNum] = 51200;
	currentPos[driveNum] = 0;
	nibPrevValid = false;
	nibLatchPending = false;
	nibLatchAge = 0;
	strcpy(imageName[driveNum], driveNum == 0 ? "newblank.woz" : "newblank2.woz");
	SpawnMessage("New blank image inserted in drive %u...", driveNum + 1);
}

void FloppyDrive::SwapImages(void)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	char imageNameTmp[MAX_PATH];

	memcpy(imageNameTmp, imageName[0], MAX_PATH);
	memcpy(imageName[0], imageName[1], MAX_PATH);
	memcpy(imageName[1], imageNameTmp, MAX_PATH);

	Swap(disk[0], disk[1]);
	Swap(diskSize[0], diskSize[1]);
	Swap(diskType[0], diskType[1]);
	Swap(imageDirty[0], imageDirty[1]);

	Swap(phase[0], phase[1]);
	Swap(headPos[0], headPos[1]);
	Swap(currentPos[0], currentPos[1]);
	Swap(trackLength[0], trackLength[1]);

	SpawnMessage("*** DISKS SWAPPED ***");
}

bool FloppyDrive::DetectImageType(const char * filename, uint8_t driveNum, bool forceDOS33, uint8_t volume)
{
	diskType[driveNum] = DFT_UNKNOWN;

	uint8_t wozType = CheckWOZType(disk[driveNum], diskSize[driveNum]);

	if (wozType > 0)
	{
		// Check WOZ integrity...
		// Reject malformed WOZ images before any structure is dereferenced.
		if (!CheckWOZIntegrity(disk[driveNum], diskSize[driveNum])) {
			return false;
		}

		// If it's a WOZ type 1 file, upconvert it to type 2
		if (wozType == 1)
		{
			uint32_t size;
			uint8_t * buffer = UpconvertWOZ1ToWOZ2(disk[driveNum], diskSize[driveNum], &size);
			if (buffer == NULL) {
				return false;
			}

			free(disk[driveNum]);
			disk[driveNum] = buffer;
			diskSize[driveNum] = size;
			WriteLog("FLOPPY: Upconverted WOZ type 1 to type 2...\n");
		}

		WriteLog("FLOPPY: OBT is %d\n", ((WOZ2 *)disk[driveNum])->optimalBitTmg);
		diskType[driveNum] = DT_WOZ;
		trackLength[driveNum] = 51200;
		currentPos[driveNum] = 0;
	}
	else if (diskSize[driveNum] == 232960 || diskSize[driveNum] == 223440)
	{
		// NIB: 35 tracks x 6656 bytes. NB2: 35 tracks x 6384 bytes.
		// Both contain already-nibblized Apple II bytes, so copy each track
		// directly into the WOZ2 track storage without sector re-encoding.
		const uint32_t bytesPerTrack = diskSize[driveNum] == 232960 ? 6656 : 6384;
		uint8_t * source = disk[driveNum];
		uint32_t wozSize;
		uint8_t * wozData = InitWOZ(&wozSize);
		if (wozData == NULL) {
			return false;
		}

		WOZ2 & woz = *((WOZ2 *)wozData);

		// Preserve the full raw nibble-block capacity for each virtual track.
		for (uint32_t i = 0; i < 40; ++i)
		{
			woz.track[i].bitCount = Uint32LE(bytesPerTrack * 8);
		}

		for (uint32_t track = 0; track < 35; ++track)
		{
			uint8_t * destination = wozData + (Uint16LE(woz.track[track].startingBlock) * 512);
			memcpy(destination, source + (track * bytesPerTrack), bytesPerTrack);
			woz.track[track].bitCount = Uint32LE(bytesPerTrack * 8);
		}

		free(source);
		disk[driveNum] = wozData;
		diskSize[driveNum] = wozSize;
		diskType[driveNum] = DT_NYBBLE;
		trackLength[driveNum] = bytesPerTrack * 8;
		currentPos[driveNum] = 0;
		WriteLog("FLOPPY: Converted %s image to WOZ2 tracks.\n", bytesPerTrack == 6656 ? "NIB" : "NB2");
	}
	else if (diskSize[driveNum] == 143360)
	{
		const char * ext = strrchr(filename, '.');

		if (ext == NULL) {
			return false;
		}

		WriteLog("FLOPPY: Found extension [%s]...\n", ext);

		if (strcasecmp(ext, ".po") == 0)
		{
			diskType[driveNum] = DT_PRODOS;
		}
		else if ((strcasecmp(ext, ".do") == 0) || (strcasecmp(ext, ".dsk") == 0))
		{
			// We assume this, but check for a PRODOS fingerprint.  Trust, but
			// verify.  ;-)
			diskType[driveNum] = DT_DOS33;

			uint8_t fingerprint[4][4] = {
				{ 0x00, 0x00, 0x03, 0x00 },		// @ $400
				{ 0x02, 0x00, 0x04, 0x00 },		// @ $600
				{ 0x03, 0x00, 0x05, 0x00 },		// @ $800
				{ 0x04, 0x00, 0x00, 0x00 }		// @ $A00
			};

			bool foundProdos = !forceDOS33;

			for(uint32_t i=0; foundProdos && i<4; i++)
			{
				for(uint32_t j=0; j<4; j++)
				{
					if (disk[driveNum][0x400 + (i * 0x200) + j] != fingerprint[i][j])
					{
						foundProdos = false;
						break;
					}
				}
			}

			if (foundProdos) {
				diskType[driveNum] = DT_PRODOS;
			}
		}

		if (diskType[driveNum] == DFT_UNKNOWN) {
			return false;
		}

// Actually, it just might matter WRT to nybblyzing/denybblyzing
// (and, it does... :-P)
		if (!WOZifyImage(driveNum, volume)) {
			return false;
		}
	}
	else if (diskSize[driveNum] == 143488)
	{
		diskType[driveNum] = DT_DOS33_HDR;
		if (!WOZifyImage(driveNum, volume)) {
			return false;
		}
	}

	WriteLog("FLOPPY: Detected image type %s...\n",
				(diskType[driveNum] == DT_DOS33 ? "DOS 3.3" :
				(diskType[driveNum] == DT_DOS33_HDR ? "DOS 3.3 (headered)" :
				(diskType[driveNum] == DT_PRODOS ? "ProDOS" :
				(diskType[driveNum] == DT_NYBBLE ? "NIB/NB2" :
				(diskType[driveNum] == DT_WOZ ? (wozType == 1 ? "WOZ1" : "WOZ2") :
				"unknown"))))));
	return diskType[driveNum] != DFT_UNKNOWN && diskType[driveNum] != DT_EMPTY;
}

//
// Write a bitstream (source left justified to bit 7) to destination buffer.
// Writes 'bits' number of bits to 'dest', starting at bit position 'dstPtr',
// updating 'dstPtr' for the caller.
//
void FloppyDrive::WriteBits(uint8_t * dest, const uint8_t * src, uint16_t bits, uint16_t * dstPtr)
{
	for(uint16_t i=0; i<bits; i++)
	{
		// Get the destination location's bitmask
		uint8_t dstMask = bitMask[*dstPtr % 8];

		// Set the bit to one if there's a corresponding one in the source
		// data, otherwise set it to zero
		if (src[i / 8] & bitMask[i % 8]) {
			dest[*dstPtr / 8] |= dstMask;
		} else {
			dest[*dstPtr / 8] &= ~dstMask;
		}

		(*dstPtr)++;
	}
}

bool FloppyDrive::WOZifyImage(uint8_t driveNum, uint8_t volume)
{
	const uint8_t ff10[2] = { 0xFF, 0x00 };
	uint8_t addressHeader[14] = {
		0xD5, 0xAA, 0x96, 0xFF, 0xFE, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0xDE, 0xAA, 0xEB };
	const uint8_t sectorHeader[3] = { 0xD5, 0xAA, 0xAD };
	const uint8_t footer[3] = { 0xDE, 0xAA, 0xEB };
	const uint8_t diskbyte[0x40] = {
		0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6,
		0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
		0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC,
		0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
		0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE,
		0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
		0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6,
		0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF };
	const uint8_t doSector[16] = {
		0x0, 0x7, 0xE, 0x6, 0xD, 0x5, 0xC, 0x4, 0xB, 0x3, 0xA, 0x2, 0x9, 0x1, 0x8, 0xF };
	const uint8_t poSector[16] = {
		0x0, 0x8, 0x1, 0x9, 0x2, 0xA, 0x3, 0xB, 0x4, 0xC, 0x5, 0xD, 0x6, 0xE, 0x7, 0xF };

	uint8_t tmpNib[343];
	// Keep the source image intact until the converted image is complete.
	uint8_t * tmpDisk = disk[driveNum];

	// Set up track index...
	uint32_t wozSize;
	uint8_t * wozData = InitWOZ(&wozSize);
	if (wozData == NULL) {
		return false;
	}
	disk[driveNum] = wozData;
	WOZ2 & woz = *((WOZ2 *)wozData);

	// Upconvert data from DSK & friends format to WOZ tracks  :-)
	for(uint8_t trk=0; trk<35; trk++)
	{
		uint16_t dstBitPtr = 0;
		uint8_t * img = disk[driveNum] + (Uint16LE(woz.track[trk].startingBlock) * 512);
//printf("Converting track %u: startingBlock=%u, %u blocks, img=%X\n", trk, Uint16LE(woz.track[trk].startingBlock), Uint16LE(woz.track[trk].blockCount), img);

		// Write 64 self-sync bytes before the sector records.
		for(int i=0; i<64; i++)
			WriteBits(img, ff10, 10, &dstBitPtr);

		// Write out the following sectors
		for(uint8_t sector=0; sector<16; sector++)
		{
			// Set up the sector address header. 2MG may specify a DOS volume;
			// ordinary sector images retain the conventional default of 254.
			addressHeader[3] = ((volume >> 1) & 0x55) | 0xAA;
			addressHeader[4] =  (volume       & 0x55) | 0xAA;
			addressHeader[5] = ((trk >> 1) & 0x55) | 0xAA;
			addressHeader[6] =  (trk       & 0x55) | 0xAA;
			addressHeader[7] = ((sector >> 1) & 0x55) | 0xAA;
			addressHeader[8] =  (sector       & 0x55) | 0xAA;
			addressHeader[9] = (((trk ^ sector ^ volume) >> 1) & 0x55) | 0xAA;
			addressHeader[10] = ((trk ^ sector ^ volume)       & 0x55) | 0xAA;

			WriteBits(img, addressHeader, 14 * 8, &dstBitPtr);

			// Write 5 self-sync bytes for actual sector header
			for(int i=0; i<5; i++) {
				WriteBits(img, ff10, 10, &dstBitPtr);
			}

			// Write sector header (D5 AA AD)
			WriteBits(img, sectorHeader, 3 * 8, &dstBitPtr);
			uint8_t * bytes = tmpDisk;

			// Figure out location of sector data in disk image
			if (diskType[driveNum] == DT_DOS33)
				bytes += (doSector[sector] * 256) + (trk * 256 * 16);
			else if (diskType[driveNum] == DT_DOS33_HDR)
				bytes += (doSector[sector] * 256) + (trk * 256 * 16) + 128;
			else if (diskType[driveNum] == DT_PRODOS)
				bytes += (poSector[sector] * 256) + (trk * 256 * 16);
			else
				bytes += (sector * 256) + (trk * 256 * 16);

			// Convert the 256 8-bit bytes into 342 6-bit bytes.
			for(uint16_t i=0; i<0x56; i++)
			{
				tmpNib[i] = ((bytes[(i + 0xAC) & 0xFF] & 0x01) << 7)
					| ((bytes[(i + 0xAC) & 0xFF] & 0x02) << 5)
					| ((bytes[(i + 0x56) & 0xFF] & 0x01) << 5)
					| ((bytes[(i + 0x56) & 0xFF] & 0x02) << 3)
					| ((bytes[(i + 0x00) & 0xFF] & 0x01) << 3)
					| ((bytes[(i + 0x00) & 0xFF] & 0x02) << 1);
			}

			tmpNib[0x54] &= 0x3F;
			tmpNib[0x55] &= 0x3F;
			memcpy(tmpNib + 0x56, bytes, 256);

			// XOR the data block with itself, offset by one byte, creating a
			// 343rd byte which is used as a checksum.
			tmpNib[342] = 0x00;

			for(uint16_t i=342; i>0; i--) {
				tmpNib[i] = tmpNib[i] ^ tmpNib[i - 1];
			}

			// Using a lookup table, convert the 6-bit bytes into disk bytes.
			for(uint16_t i=0; i<343; i++) {
				tmpNib[i] = diskbyte[tmpNib[i] >> 2];
			}

			WriteBits(img, tmpNib, 343 * 8, &dstBitPtr);

			// Done with the nybblization, now add the epilogue...
			WriteBits(img, footer, 3 * 8, &dstBitPtr);

			for(int i=0; i<27; i++) {
				WriteBits(img, ff10, 10, &dstBitPtr);
			}
		}

		// Set the proper bit/byte lengths in the WOZ for this track
		woz.track[trk].bitCount = Uint32LE(dstBitPtr);
	}

	diskSize[driveNum] = wozSize;
	trackLength[driveNum] = 51200;
	currentPos[driveNum] = 0;
	free(tmpDisk);
	return true;
}

const char * FloppyDrive::ImagePath(uint8_t driveNum)
{
	if (driveNum > 1) {
		WriteLog("FLOPPY: Attempted to get image path for drive #%u!\n", driveNum);
		return "";
	}
	return imageName[driveNum];
}

const char * FloppyDrive::ImageName(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// Set up a zero-length string for return value
	nameBuf[0] = 0;

	if (driveNum > 1)
	{
		WriteLog("FLOPPY: Attempted to get image name for drive #%u!\n", driveNum);
		return nameBuf;
	}

	// Now we attempt to strip out extraneous paths/extensions to get just the filename
	const char * startOfFile = strrchr(imageName[driveNum], '/');
	const char * startOfExt = strrchr(imageName[driveNum], '.');

	// If there isn't a path, assume we're starting at the beginning
	if (startOfFile == NULL) {
		startOfFile = &imageName[driveNum][0];
	} else {
		startOfFile++;
	}

	// If there isn't an extension, assume it's at the terminating NULL
	if (startOfExt == NULL) {
		startOfExt = &imageName[driveNum][0] + strlen(imageName[driveNum]);
	}

	// Now copy the filename (may copy nothing!)
	int j = 0;

	for(const char * i=startOfFile; i<startOfExt; i++) {
		nameBuf[j++] = *i;
	}

	nameBuf[j] = 0;

	return nameBuf;
}

void FloppyDrive::EjectImage(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	// Sanity check
	if (driveNum > 1 || diskType[driveNum] == DT_EMPTY) {
		return;
	}

	// Probably want to save a dirty image... ;-)
	if (SaveImage(driveNum)) {
		WriteLog("FLOPPY: Ejected image file '%s' from drive %u...\n", imageName[driveNum], driveNum);
	}

	if (disk[driveNum]) {
		free(disk[driveNum]);
	}

	disk[driveNum] = NULL;
	diskSize[driveNum] = 0;
	diskType[driveNum] = DT_EMPTY;
	imageDirty[driveNum] = false;
	imageName[driveNum][0] = 0;			// Zero out filenames
	if (activeDrive == driveNum) {
		nibPrevValid = false;
		nibLatchPending = false;
		nibLatchAge = 0;
	}
}

bool FloppyDrive::IsEmpty(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	if (driveNum > 1)
	{
		WriteLog("FLOPPY: Attempted DriveIsEmtpy() for drive #%u!\n", driveNum);
		return true;
	}

	return (diskType[driveNum] == DT_EMPTY || diskType[driveNum] == DFT_UNKNOWN);
}

bool FloppyDrive::IsWriteProtected(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	if (driveNum > 1)
	{
		WriteLog("FLOPPY: Attempted DiskIsWriteProtected() for drive #%u!\n", driveNum);
		return true;
	}

	if (disk[driveNum] == NULL || diskSize[driveNum] < 1536 ||
		diskType[driveNum] == DT_EMPTY || diskType[driveNum] == DFT_UNKNOWN)
	{
		return true;
	}

	WOZ2 & woz = *((WOZ2 *)disk[driveNum]);
	return (bool)woz.writeProtected;
}

void FloppyDrive::SetWriteProtect(bool state, uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	if (driveNum > 1)
	{
		WriteLog("FLOPPY: Attempted set write protect for drive #%u!\n", driveNum);
		return;
	}

	if (disk[driveNum] == NULL || diskSize[driveNum] < 1536 ||
		diskType[driveNum] == DT_EMPTY || diskType[driveNum] == DFT_UNKNOWN)
	{
		return;
	}

	WOZ2 & woz = *((WOZ2 *)disk[driveNum]);
	woz.writeProtected = (uint8_t)state;
}

int FloppyDrive::DriveLightStatus(uint8_t driveNum/*= 0*/)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	int retval = DLS_OFF;

	if (activeDrive != driveNum) {
		return DLS_OFF;
	}

	if (ioHappened) {
		retval = (ioMode == IO_MODE_READ ? DLS_READ : DLS_WRITE);
	}

	ioHappened = false;
	return retval;
}

bool FloppyDrive::SaveState(FILE * file)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	// Internal Disk II state.
	fputc(motorOn, file);
	fputc(activeDrive, file);
	fputc(ioMode, file);
	fputc(dataRegister, file);
	fputc((ioHappened ? 1 : 0), file);

	fputc(cpuDataBus, file);
	fputc(slSwitch, file);
	fputc(rwSwitch, file);
	fputc(readPulse, file);
	fputc(pulseClock, file);
	fputc(sequencerState, file);
	WriteLong(file, driveOffTimeout);
	fputc(window, file);
	WriteLong(file, (uint32_t)trackLength[0]);
	WriteLong(file, (uint32_t)trackLength[1]);
	WriteLong(file, (uint32_t)(lastAccessClock >> 32));
	WriteLong(file, (uint32_t)lastAccessClock);
	fputc(accessSeen ? 1 : 0, file);
	fputc(nibPrevValid ? 1 : 0, file);
	fputc(nibLatchPending ? 1 : 0, file);
	fputc(nibLatchByte, file);
	fputc((uint8_t)(nibLatchAge >> 8), file);
	fputc((uint8_t)nibLatchAge, file);
	WriteLong(file, prngState);

	// A clean disk can be represented by its backing image and a checksum.
	// Modified or pathless disks must be embedded so unsaved changes survive.
	for (uint8_t drive = 0; drive < 2; ++drive)
	{
		if (disk[drive] == NULL) {
			WriteLong(file, 0);
			continue;
		}

		uint8_t storageMode = 1; // 1 = embedded image
		uint32_t imageCRC = 0;
		if (!imageDirty[drive] && imageName[drive][0]) {
			FILE *backing = fopen(imageName[drive], "rb");
			if (backing) {
				fclose(backing);
				storageMode = 2; // 2 = reopen unchanged backing image
				imageCRC = CRC32(disk[drive], diskSize[drive]);
			}
		}

		WriteLong(file, diskSize[drive]);
		WriteLong(file, diskType[drive]);
		fputc(phase[drive], file);
		fputc(headPos[drive], file);
		WriteLong(file, currentPos[drive]);
		fputc(imageDirty[drive] ? 1 : 0, file);
		fputc(storageMode, file);
		WriteLong(file, imageCRC);
		fwrite(imageName[drive], 1, MAX_PATH, file);
		if (storageMode == 1) {
			fwrite(disk[drive], 1, diskSize[drive], file);
		}
	}

	return !ferror(file);
}

bool FloppyDrive::LoadState(FILE * file)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);
	FloppyGuiLock lock(guiWaiters, stateMutex);

	if (file == NULL) {
		return false;
	}

	// Build the restored state in temporary buffers first.  Do not eject or
	// otherwise disturb the currently mounted disks until the complete drive
	// record has been validated.
//	EjectImage(0);
//	EjectImage(1);

	uint8_t loadedMotorOn, loadedActiveDrive, loadedIOMode, loadedDataRegister, loadedIOHappened;
	uint8_t loadedCPUDataBus, loadedSLSwitch, loadedRWSwitch, loadedReadPulse, loadedPulseClock, loadedSequencerState;
	uint8_t loadedWindow, loadedAccessSeen, loadedNibPrevValid, loadedNibLatchPending, loadedNibLatchByte;
	uint8_t loadedNibAgeHi, loadedNibAgeLo;
	uint32_t loadedDriveOffTimeout, loadedTrackLength[2], loadedLastAccessHi, loadedLastAccessLo;
	uint32_t loadedPRNGState;
	uint8_t *loadedDisk[2] = { NULL, NULL };
	uint32_t loadedSize[2] = { 0, 0 };
	uint8_t loadedType[2] = { DT_EMPTY, DT_EMPTY };
	uint8_t loadedPhase[2] = { 0, 0 };
	uint8_t loadedHeadPos[2] = { 0, 0 };
	uint32_t loadedCurrentPos[2] = { 0, 0 };
	uint8_t loadedStorage[2] = { 0, 0 };
	uint32_t loadedCRC[2] = { 0, 0 };
	bool loadedDirty[2] = { false, false };
	char loadedName[2][MAX_PATH] = { { 0 }, { 0 } };

	auto readByte = [file](uint8_t &value) -> bool {
		int byte = fgetc(file);
		if (byte == EOF) {
			return false;
		}
		value = (uint8_t)byte;
		return true;
	};

	auto freeStagedDisks = [&]() {
		free(loadedDisk[0]);
		free(loadedDisk[1]);
		loadedDisk[0] = loadedDisk[1] = NULL;
	};

	auto readDisk = [this, file, &loadedDisk, &loadedSize, &loadedType, &loadedPhase,
		&loadedHeadPos, &loadedCurrentPos, &loadedStorage, &loadedCRC, &loadedDirty,
		&loadedName, &readByte](uint8_t drive) -> bool {
		uint32_t size = ReadLong(file);
		if (size == UINT32_MAX) {
			return false;
		}
		if (size == 0) {
			return true;
		}
		if (size < 1536 || size > 64u * 1024u * 1024u) {
			return false;
		}

		uint32_t type = ReadLong(file);
		uint8_t dirty, storage;
		uint32_t crc;

		if (type == UINT32_MAX || type == DT_EMPTY || type > DT_NYBBLE ||
			!readByte(loadedPhase[drive]) || loadedPhase[drive] > 15 ||
			!readByte(loadedHeadPos[drive]) || loadedHeadPos[drive] > 140 ||
			(loadedCurrentPos[drive] = ReadLong(file)) == UINT32_MAX ||
			loadedCurrentPos[drive] >= 64u * 1024u * 1024u * 8u ||
			!readByte(dirty) || dirty > 1 ||
			!readByte(storage) || (storage != 1 && storage != 2) ||
			(crc = ReadLong(file)) == UINT32_MAX ||
			fread(loadedName[drive], 1, MAX_PATH, file) != MAX_PATH)
		{
			return false;
		}

		loadedName[drive][MAX_PATH - 1] = 0;
		if (storage == 2 && (dirty || !loadedName[drive][0])) {
			return false;
		}

		loadedType[drive] = (uint8_t)type;
		loadedDirty[drive] = (dirty != 0);
		loadedStorage[drive] = storage;
		loadedCRC[drive] = crc;
		loadedSize[drive] = size;

		if (storage == 1) {
			loadedDisk[drive] = (uint8_t *)malloc(size);
			if (loadedDisk[drive] == NULL ||
				fread(loadedDisk[drive], 1, size, file) != size)
			{
				return false;
			}
		}
		return true;
	};

	bool valid = readByte(loadedMotorOn) && readByte(loadedActiveDrive) &&
		readByte(loadedIOMode) && readByte(loadedDataRegister) && readByte(loadedIOHappened) &&
		readByte(loadedCPUDataBus) && readByte(loadedSLSwitch) && readByte(loadedRWSwitch) &&
		readByte(loadedReadPulse) && readByte(loadedPulseClock) && readByte(loadedSequencerState) &&
		(loadedDriveOffTimeout = ReadLong(file)) != UINT32_MAX &&
		readByte(loadedWindow) &&
		(loadedTrackLength[0] = ReadLong(file)) != UINT32_MAX &&
		(loadedTrackLength[1] = ReadLong(file)) != UINT32_MAX &&
		(loadedLastAccessHi = ReadLong(file)) != UINT32_MAX &&
		(loadedLastAccessLo = ReadLong(file)) != UINT32_MAX &&
		readByte(loadedAccessSeen) && readByte(loadedNibPrevValid) &&
		readByte(loadedNibLatchPending) && readByte(loadedNibLatchByte) &&
		readByte(loadedNibAgeHi) && readByte(loadedNibAgeLo) &&
		(loadedPRNGState = ReadLong(file)) != UINT32_MAX && loadedPRNGState != 0 &&
		loadedMotorOn <= 1 && loadedActiveDrive <= 1 && loadedIOMode <= IO_MODE_WRITE &&
		loadedIOHappened <= 1 && loadedAccessSeen <= 1 &&
		loadedNibPrevValid <= 1 && loadedNibLatchPending <= 1 &&
		loadedTrackLength[0] > 0 && loadedTrackLength[0] <= 64u * 1024u * 1024u * 8u &&
		loadedTrackLength[1] > 0 && loadedTrackLength[1] <= 64u * 1024u * 1024u * 8u &&
		readDisk(0) && readDisk(1) &&
		(loadedSize[0] == 0 || loadedCurrentPos[0] < loadedTrackLength[0]) &&
		(loadedSize[1] == 0 || loadedCurrentPos[1] < loadedTrackLength[1]);

	if (!valid) {
		freeStagedDisks();
//		disk[0] = disk[1] = NULL;
//		diskSize[0] = diskSize[1] = 0;
//		diskType[0] = diskType[1] = DT_EMPTY;
		WriteLog("FLOPPY: Rejected truncated or invalid floppy state.\n");
		return false;
	}

	// Restore external clean images by reusing the already-mounted image when
	// possible. This is the common auto-load path: the just-inserted image is
	// already resident, so no second image read is necessary.
	for (uint8_t drive = 0; drive < 2; ++drive) {
		if (loadedSize[drive] == 0 || loadedStorage[drive] != 2) {
			continue;
		}

		bool alreadyLoaded = disk[drive] != NULL &&
			strcmp(imageName[drive], loadedName[drive]) == 0 &&
			diskSize[drive] == loadedSize[drive] &&
			diskType[drive] == loadedType[drive] &&
			CRC32(disk[drive], diskSize[drive]) == loadedCRC[drive];

		if (!alreadyLoaded) {
			if (!LoadImage(loadedName[drive], drive) ||
				disk[drive] == NULL || diskSize[drive] != loadedSize[drive] ||
				diskType[drive] != loadedType[drive] ||
				CRC32(disk[drive], diskSize[drive]) != loadedCRC[drive]) {
				freeStagedDisks();
				WriteLog("FLOPPY: Backing image '%s' is missing or no longer matches the saved state.\n",
					loadedName[drive]);
				return false;
			}
		}
	}

	motorOn = loadedMotorOn;
	activeDrive = loadedActiveDrive;
	ioMode = loadedIOMode;
	dataRegister = loadedDataRegister;
	ioHappened = (loadedIOHappened != 0);
	cpuDataBus = loadedCPUDataBus;
	slSwitch = loadedSLSwitch;
	rwSwitch = loadedRWSwitch;
	readPulse = loadedReadPulse;
	pulseClock = loadedPulseClock;
	sequencerState = loadedSequencerState;
	driveOffTimeout = loadedDriveOffTimeout;
	window = loadedWindow;
	trackLength[0] = loadedTrackLength[0];
	trackLength[1] = loadedTrackLength[1];
	lastAccessClock = ((uint64_t)loadedLastAccessHi << 32) | loadedLastAccessLo;
	accessSeen = loadedAccessSeen != 0;
	nibPrevValid = loadedNibPrevValid != 0;
	nibLatchPending = loadedNibLatchPending != 0;
	nibLatchByte = loadedNibLatchByte;
	nibLatchAge = (uint16_t)(((uint16_t)loadedNibAgeHi << 8) | loadedNibAgeLo);
	prngState = loadedPRNGState;

	for (uint8_t drive = 0; drive < 2; ++drive) {
		if (loadedSize[drive] == 0) {
			free(disk[drive]);
			disk[drive] = NULL;
			diskSize[drive] = 0;
			diskType[drive] = DT_EMPTY;
			imageName[drive][0] = '\0';
			imageDirty[drive] = false;
			phase[drive] = headPos[drive] = 0;
			currentPos[drive] = 0;
			continue;
		}

		if (loadedStorage[drive] == 1) {
			free(disk[drive]);
			disk[drive] = loadedDisk[drive];
			loadedDisk[drive] = NULL;
			diskSize[drive] = loadedSize[drive];
			diskType[drive] = loadedType[drive];
		}
		phase[drive] = loadedPhase[drive];
		headPos[drive] = loadedHeadPos[drive];
		currentPos[drive] = loadedCurrentPos[drive];
		imageDirty[drive] = loadedDirty[drive];
		memcpy(imageName[drive], loadedName[drive], MAX_PATH);
//		trackLength[drive] = 51200;
	}
//	nibPrevValid = false;
//	nibLatchPending = false;
//	nibLatchAge = 0;
	freeStagedDisks();
	return true;
}

uint32_t FloppyDrive::ReadLong(FILE * file)
{
	uint32_t r = 0;

	for(int i = 0; i < 4; ++i)
	{
		int byte = fgetc(file);
		if (byte == EOF)
			return UINT32_MAX;
		r = (r << 8) | (uint8_t)byte;
	}

	return r;
}

void FloppyDrive::WriteLong(FILE * file, uint32_t l)
{
	for(int i=0; i<4; i++)
	{
		fputc((l >> 24) & 0xFF, file);
		l = l << 8;
	}
}

// Memory mapped I/O functions + Logic State Sequencer

/*
The DSK format is a byte-for-byte image of a 16-sector Apple II floppy disk: 35
tracks of 16 sectors of 256 bytes each, making 143,360 bytes in total. The PO
format is exactly the same size as DSK and is also organized as 35 sequential
tracks, but the sectors within each track are in a different sequence. The NIB
format is a nybblized format: a more direct representation of the disk's data
as encoded by the Apple II floppy drive hardware. NIB contains 35 tracks of
6656 bytes each, for a total size of 232,960 bytes. Although this format is
much larger, it is also more versatile and can represent the older 13-sector
disks, many copy-protected disks, and other unusual encodings.

N.B.: Though the NIB format is *closer* to the representation of the disk's
      data, it's not *quite* 100% as there can be zero bits lurking in the
      interstices of the bytes written to the disk.  There's room for another
      format that takes this into account (possibly even take phase 1 & 3
      tracks into account as well).

      As luck would have it, not long after I wrote that, I found out that some enterprising people have created it already--WOZ format.  Which is now supported by apple2.  :-D

According to Beneath Apple DOS, DOS checks the data register to see if it changes when spinning up a drive: "A sufficient delay should be provided to allow the motor time to come up to speed.  Shugart recommends one second, but DOS is able to reduce this delay by watching the read latch until data starts to change."  Which means, we can simulate an empty/off drive by leaving the data register alone.
*/

void FloppyDrive::ControlStepper(uint8_t addr)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// $C0E0 - 7
/*
How It Works
------------
The stepper motor has 4 phase solenoids (numbered 0-3) which corresponds to bits 1-2 of the address.  Bit 0 tells the phase solenoid to either energize (1) or de-energize (0).  By energizing the phase solenoids in ascending order, the stepper motor moves the head from a low numbered track to a higher numbered track; conversely, by energizing the solenoids in descending order, the stepper motor moves the head from a high numbered track to a lower one.  Given that this is a mechanical device, it takes a certain amount of time for the drum in the stepper motor to move from place to place--though pretty much all software written for the Disk II takes this into account.

Tracks can apparently go from 0 to 79, though typically only 0 to 69 are usuable.  Further, because of the limitations of the read/write head of the drive, not every track can be written to, so typically (about 99.99% of the time in my guesstimation) only every *other* track is written to (phases 0 and 2); some disks exist that have tracks written on phase 1 or 3, but these tend to be the exception rather than the rule.

Taking into account the head slew time: ATM nothing seems to look at it, though it could be problematic as how we emulate it is different from how it actually works; namely, the emulator zaps the head to a new track instantly when the write to the phase happens while in the real thing, obviously this takes a non-zero amount of time.  As such, none of the states where more than one phase solenoid is active at a time can be written so that they come on instantaneously; it would be fairly easy to write things that work on the real thing that don't on the emulator because of this.  But most software (pretty much everything that I've ever seen) is pretty well behaved and this isn't an issue.

If it ever *does* become a problem, doing the physical modeling of the head moving at a real velocity shouldn't be that difficult to do.
*/

	// This is an array of stub positions crossed with solenoid energize
	// patterns.  The numbers represent how many quarter tracks the head will
	// move given its current position and the pattern of energized solenoids.
	// N.B.: Patterns for 11 & 13 haven't been filled in as I'm not sure how
	//       the stub(s) would react to those patterns.  :-/
	int16_t step[16][8] = {
		{  0,  0,  0,  0,  0,  0,  0,  0 },  // [....]
		{  0, -1, -2,  0,  0,  0, +2, +1 },  // [|...]
		{ +2, +1,  0, -1, -2,  0,  0,  0 },  // [.|..]
		{ +1,  0, -1, -2, -3,  0, +3, +2 },  // [||..]
		{  0,  0, +2, +1,  0, -1, -2,  0 },  // [..|.]
		{  0, -1,  0, +1,  0, -1,  0, +1 },  // [|.|.]
		{ +3, +2, +1,  0, -1, -2, -3,  0 },  // [.||.]
		{ +2, +1,  0, -1, -2, -3,  0, +3 },  // [|||.]
		{ -2,  0,  0,  0, +2, +1,  0, -1 },  // [...|]
		{ -1, -2, -3,  0, +3, +2, +1,  0 },  // [|..|]
		{  0, +1,  0, -1,  0, +1,  0, -1 },  // [.|.|]
		{  0,  0,  0,  0,  0,  0,  0,  0 },  // [||.|] ???
		{ -3,  0, +3, +2, +1,  0, -1, -2 },  // [..||]
		{  0,  0,  0,  0,  0,  0,  0,  0 },  // [|.||] ???
		{  0, +3, +2, +1,  0, -1, -2, -3 },  // [.|||]
		{ -1, +2, +1,  0, -1, -2, +1,  0 }   // [||||]
	};

	// Sanity check
	if (activeDrive > 1 || !DriveHasUsableImage(activeDrive))
	{
		return;
	}

	lastAccessClock = mainCPU.clock;
	accessSeen = true;
	NotifyFloppyActivity(activeDrive);

	// Convert phase solenoid number into a bit from 1 through 8 [1, 2, 4, 8]:
	uint8_t phaseBit = 1 << ((addr >> 1) & 0x03);

	// Set the state of the phase solenoid accessed using the phase bit
	if (addr & 0x01) {
		phase[activeDrive] |= phaseBit;
	} else {
		phase[activeDrive] &= ~phaseBit;
	}

	int16_t oldHeadPos = headPos[activeDrive];
	int16_t newStep = step[phase[activeDrive]][oldHeadPos & 0x07];
	int16_t newHeadPos = (int16_t)headPos[activeDrive] + newStep;
//WriteLog("\nFLOPPY: oldHeadPos=%u, newHeadPos=%i, newStep=%i\n", oldHeadPos, newHeadPos, newStep);

	// Sanity check
	// N.B.: This is wrong for 3.5" disks
	if ((newHeadPos >= 0) && (newHeadPos <= 140)) {
		headPos[activeDrive] = (uint8_t)newHeadPos;
	}

	if (oldHeadPos != headPos[activeDrive])
	{
		WOZ2 & woz = *((WOZ2 *)disk[activeDrive]);
		uint8_t newTIdx = woz.tmap[headPos[activeDrive]];

		uint8_t oldTIdx = woz.tmap[oldHeadPos];
		float newBitLen = 51200.0f;
		float oldBitLen = 51200.0f;
		if (newTIdx < 160) {
			uint32_t bits = Uint32LE(woz.track[newTIdx].bitCount);
			if (bits > 0) newBitLen = (float)bits;
		}
		if (oldTIdx < 160) {
			uint32_t bits = Uint32LE(woz.track[oldTIdx].bitCount);
			if (bits > 0) oldBitLen = (float)bits;
		}

//WriteLog("FLOPPY: Current pos pre: %u, ", currentPos[activeDrive]);
		currentPos[activeDrive] = (uint32_t)((float)currentPos[activeDrive] * (newBitLen / oldBitLen));
//WriteLog("post: %u; newBitLen/old = %.1f/%.1f\n", currentPos[activeDrive], newBitLen, oldBitLen);

		if (diskType[activeDrive] != DT_NYBBLE)
		{
			trackLength[activeDrive] = (uint32_t)newBitLen;
		}
//		SpawnMessage("Stepping to track %u...", headPos[activeDrive] >> 2);
	}

//WriteLog("FLOPPY: Stepper phase %d set to %s [%c%c%c%c] (track=%2.2f) [%u]\n", (addr >> 1) & 0x03, (addr & 0x01 ? "ON " : "off"), (phase[activeDrive] & 0x08 ? '|' : '.'), (phase[activeDrive] & 0x04 ? '|' : '.'), (phase[activeDrive] & 0x02 ? '|' : '.'), (phase[activeDrive] & 0x01 ? '|' : '.'), (float)headPos[activeDrive] / 4.0f, mainCPU.clock & 0xFFFFFFFF);
}

void FloppyDrive::ControlMotor(uint8_t addr)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// $C0E8 - 9
	motorOn = addr;

	if (motorOn) {
		readPulse = 0;
		nibLatchPending = false;
	} else {
		driveOffTimeout = 2000000;
	}

//WriteLog("FLOPPY: Turning drive motor %s\n", (motorOn ? "ON" : "off"));
}

void FloppyDrive::DriveEnable(uint8_t addr)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// $C0EA - B
	if (addr > 1) {
		return;
	}

	activeDrive = addr;
//WriteLog("FLOPPY: Selecting drive #%hhd\n", addr + 1);
}

/*
So for $C08C-F, we have two switches (Q6 & Q7) which combine to make four states ($C-D is off/on for Q6, $E-F is off/on for Q7).

So it forms a matrix like so:

       $C08E                        $C08F
      +-----------------------------------------------------------------------
$C08C |Enable READ sequencing      |Data reg SHL every 8th clock while writing
      +----------------------------+------------------------------------------
$C08D |Check write prot./init write|Data reg LOAD every 8th clk while writing

Looks like reads from even addresses in $C080-F block transfer data from the sequencer to the MPU, does write from odd do the inverse (transfer from MPU to sequencer)?  Looks like it.

*/

void FloppyDrive::SetShiftLoadSwitch(uint8_t state)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// $C0EC - D
	slSwitch = state;
}

void FloppyDrive::SetReadWriteSwitch(uint8_t state)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// $C0EE - F
	rwSwitch = state;
}

// MMIO: Reads from $C08x to $C0XX on even addresses
uint8_t FloppyDrive::DataRegister(void)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	// Sanity check
	if (activeDrive < 2 && DriveHasUsableImage(activeDrive))
	{
		lastAccessClock = mainCPU.clock;
		accessSeen = true;
		NotifyFloppyActivity(activeDrive);
//		SpawnMessage("%u:Reading $%02X from track %u, sector %u...",
//			activeDrive, dataRegister, headPos[activeDrive] >> 2, (uint32_t)(((float)currentPos[activeDrive] / (float)bitLen) * 16.0f));
		ioMode = IO_MODE_READ;
		ioHappened = true;
	}

	uint8_t value = dataRegister;

	// NIB images only (they carry no sub-nibble timing, so nothing can depend
	// on the exact LSS clear time).  If the LSS has already cleared a byte the
	// CPU never got to read, hand it over once, within the grace period.
	// A byte that is read while still valid is marked consumed, so nothing
	// is ever delivered twice.
	if (activeDrive < 2 && DriveHasUsableImage(activeDrive) &&
		IsSyntheticType(diskType[activeDrive]) && !slSwitch && !rwSwitch)
	{
		if (value & 0x80) {
			nibLatchPending = false;
		}
		else if (nibLatchPending && (nibLatchAge <= NIB_GRACE_CLOCKS))
		{
			value = nibLatchByte;
			nibLatchPending = false;
		}
	}

	return value;
}

// MMIO: Writes from $C08x to $C0XX on odd addresses
void FloppyDrive::DataRegister(uint8_t data)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

	cpuDataBus = data;
	ioMode = IO_MODE_WRITE;
	ioHappened = true;
	lastAccessClock = mainCPU.clock;
	accessSeen = true;
	if (activeDrive < 2 && DriveHasUsableImage(activeDrive)) {
		NotifyFloppyActivity(activeDrive);
	}
}

/*
        OFF switches                ON switches
Switch  Addr   Func                 Addr   Func
Q0      $C080  Phase 0 off          $C081  Phase 0 on
Q1      $C082  Phase 1 off          $C083  Phase 1 on
Q2      $C084  Phase 2 off          $C085  Phase 2 on
Q3      $C086  Phase 3 off          $C087  Phase 3 on
Q4      $C088  Drive off            $C089  Drive on
Q5      $C08A  Select Drive 1       $C08B  Select Drive 2
Q6      $C08C  Shift data register  $C08D  Load data register
Q7      $C08E  Read                 $C08F  Write

From "Beneath Apple ProDOS", description of combinations of $C0EC-EF

$C08C, $C08E: Enable read sequencing
$C08C, $C08F: Shift data register every four cycles while writing
$C08D, $C08E: Check write protect and initialize sequencer for writing
$C08D, $C08F: Load data register every four cycles while writing


Sense Write Protect:

	LDX #SLOT		Put slot number times 16 in X-register.
	LDA $C08D, X
	LDA $C08E, X	Sense write protect.
	BMI ERROR		If high bit set, protected.

*/

/*
PRODOS 8 MLI ERROR CODES

$00:    No error
$01:    Bad system call number
$04:    Bad system call parameter count
$25:    Interrupt table full
$27:    I/O error
$28:    No device connected
$2B:    Disk write protected
$2E:    Disk switched
$40:    Invalid pathname
$42:    Maximum number of files open
$43:    Invalid reference number
$44:    Directory not found
$45:    Volume not found
$46:    File not found
$47:    Duplicate filename
$48:    Volume full
$49:    Volume directory full
$4A:    Incompatible file format, also a ProDOS directory
$4B:    Unsupported storage_type
$4C:    End of file encountered
$4D:    Position out of range
$4E:    File access error, also file locked
$50:    File is open
$51:    Directory structure damaged
$52:    Not a ProDOS volume
$53:    Invalid system call parameter
$55:    Volume Control Block table full
$56:    Bad buffer address
$57:    Duplicate volume
$5A:    File structure damaged
*/

// N.B.: The WOZ documentation says that the bitstream is normalized to 4µs.
//       Which means on the //e that you would have to run it at that clock
//       rate (instead of the //e clock rate 0.9799µs/cycle) to get the
//       simulated drive running at 300 RPM.  So, instead of doing that, we're
//       just gonna run it at twice the clock rate of the base 6502 clock,
//       which will make the simulated drive run in the neighborhood of around
//       306 RPM.  Should be close enough to get away with it.  :-)  (And it
//       seems to run OK, for the most part.)
//
//       According to EDD 4 the drive is running at 299.1 RPM...  :-/

char sequence[1024];
//
// Logic State Sequencer & Data Register
//
void FloppyDrive::RunSequencer(uint32_t cyclesToRun)
{
//	std::lock_guard<std::recursive_mutex> lock(stateMutex);

//	static uint32_t prng = 1;

	// Sanity checks
	if (activeDrive > 1 || !DriveHasUsableImage(activeDrive))
	{
		return;
	}

	if (motorOn == false)
	{
		if (driveOffTimeout == 0) {
			return;
		}

		driveOffTimeout--;
	}

	WOZ2 & woz = *((WOZ2 *)disk[activeDrive]);
	if (headPos[activeDrive] >= 160) {
		return;
	}
	uint8_t tIdx = woz.tmap[headPos[activeDrive]];

	// Force a safe linear track lookup index specifically for raw nibbles to prevent out-of-bounds pointer reads
	if (diskType[activeDrive] == DT_NYBBLE)
	{
		tIdx = headPos[activeDrive] / 4;
		if (tIdx > 34) {
			tIdx = 34;
		}
	}

	uint8_t * tdata = NULL;
	uint32_t trackBits = 51200;
	uint32_t trackBytes = 0;
	if (tIdx != 0xFF)
	{
		if (tIdx >= 160) {
			return;
		}
		WOZTrack2 & track = woz.track[tIdx];
		uint32_t start = (uint32_t)Uint16LE(track.startingBlock) * 512;
		uint32_t capacity = (uint32_t)Uint16LE(track.blockCount) * 512;
		trackBits = Uint32LE(track.bitCount);
		trackBytes = (trackBits / 8) + ((trackBits & 7) ? 1 : 0);
		if (start < 1536 || capacity == 0 || start > diskSize[activeDrive] ||
			capacity > diskSize[activeDrive] - start || trackBits == 0 ||
			trackBytes > capacity) {
			return;
		}
		tdata = disk[activeDrive] + start;
	}

	trackLength[activeDrive] = trackBits;
	if (currentPos[activeDrive] >= trackLength[activeDrive]) {
		currentPos[activeDrive] = 0;
	}

//	uint8_t pulseTiming = woz.optimalBitTmg / 4;
	uint8_t pulseTiming = (woz.optimalBitTmg == 28) ? 8 : (woz.optimalBitTmg / 4);
	if (pulseTiming == 0) {
		pulseTiming = 1;
	}

	// It's x2 because the sequencer clock runs twice as fast as the CPU clock.
	cyclesToRun *= 2;

//uint8_t chop = 0;

//	WriteLog("DISKSEQ: Running for %d cycles [rw=%hhd, sl=%hhd, reg=%02X, bus=%02X]\n", cyclesToRun, rwSwitch, slSwitch, dataRegister, cpuDataBus);

	while (cyclesToRun-- > 0)
	{
		if (++pulseClock >= pulseTiming) {
			pulseClock = 0;
		}

		if (pulseClock == 0)
		{
			uint32_t bytePos = currentPos[activeDrive] / 8;
			uint8_t bitPos = currentPos[activeDrive] % 8;
			window <<= 1;

			if (tIdx != 0xFF && tdata != NULL && bytePos < trackBytes && (tdata[bytePos] & bitMask[bitPos]))
			{
					window |= 0x01;
//					WriteLog("[%d]", tdata[bytePos] & bitMask[bitPos] ? 1 : 0);
			}

			// The Disk II read path is pulse-based for every image format.
			// NIB stores the encoded track bits directly, but must still pass
			// through the same read-head delay and logic-state sequencer.
			readPulse = (window >> 1) & 0x01; // Read pulse delayed by about 5µs
			if (++currentPos[activeDrive] >= trackLength[activeDrive]) {
				currentPos[activeDrive] = 0;
			}

			// Inject occasional pulses when the recent bit window is all zero,
			// or when the track is unformatted.
			if (diskType[activeDrive] != DT_NYBBLE && (((window & 0x0F) == 0) || (tIdx == 0xFF)))
			{
				if (prngState & 0x00001)
				{
					// This PRNGState is called the "Galois configuration".
					prngState ^= 0x24000;
					readPulse = 1;//2;
				}

				prngState >>= 1;
			}
		}

		// Find and run the Sequencer's next state
		uint8_t nextState = (sequencerState & 0xF0) | (rwSwitch << 3)
			| (slSwitch << 2) | (readPulse ? 0x02 : 0)
			| ((dataRegister & 0x80) >> 7);

//	WriteLog("[%02X:%02X]%s", sequencerState, nextState, (chop == 15 ? "\n" : ""));
//	chop = (chop + 1) % 20;

//		sequencerState = sequencerROM13[nextState];
		sequencerState = sequencerROM[nextState];

		switch (sequencerState & 0x0F)
		{
		case 0x00:
//		case 0x01:
//		case 0x02:
//		case 0x03:
//		case 0x04:
//		case 0x05:
//		case 0x06:
//		case 0x07:
			// CLR (clear data register; 0)
			dataRegister = 0;
			break;
		case 0x08:
//		case 0x0C:
			// NOP (no operation)
			break;
		case 0x09:
			// SL0 (shift left, 0 fill LSB)
			dataRegister <<= 1;

			if (rwSwitch && (tIdx != 0xFF) && tdata != NULL
				&& (currentPos[activeDrive] / 8) < trackBytes && !woz.writeProtected)
			{
				imageDirty[activeDrive] = true;
				uint32_t bytePos = currentPos[activeDrive] / 8;
				uint8_t bitPos = currentPos[activeDrive] % 8;

				if (dataRegister & 0x80) {
					// Fill in the one, if necessary
					tdata[bytePos] |= bitMask[bitPos];
				} else {
					// Otherwise, punch in the zero
					tdata[bytePos] &= ~bitMask[bitPos];
				}
			}
			break;
		case 0x0A:
//		case 0x0E:
			// SR (shift right write protect bit)
			dataRegister >>= 1;
			dataRegister |= (woz.writeProtected ? 0x80 : 0x00);
			break;
		case 0x0B:
//		case 0x0F:
			// LD (load data register from data bus)
			dataRegister = cpuDataBus;

			if (rwSwitch && (tIdx != 0xFF) && tdata != NULL
				&& (currentPos[activeDrive] / 8) < trackBytes && !woz.writeProtected)
			{
				imageDirty[activeDrive] = true;
				uint32_t bytePos = currentPos[activeDrive] / 8;
				uint8_t bitPos = currentPos[activeDrive] % 8;
				tdata[bytePos] |= bitMask[bitPos];
			}
			break;
		case 0x0D:
			// SL1 (shift left, 1 fill LSB)
			dataRegister <<= 1;
			dataRegister |= 0x01;
			break;
		default:
			// 1-7, $C, $E, & $F are all invalid opcodes
			WriteLog("Invalid LSS state encountered! (opcode: $%X [full state: $%02X])\n", sequencerState & 0x0F, sequencerState);
		}

		// Synthetic images only: remember a newly completed byte for the grace latch
		if (IsSyntheticType(diskType[activeDrive]))
		{
			bool nowValid = ((dataRegister & 0x80) != 0);

			if (nowValid && !nibPrevValid)
			{
				nibLatchByte = dataRegister;
				nibLatchPending = true;
				nibLatchAge = 0;
			}

			nibPrevValid = nowValid;

			if (nibLatchPending && (nibLatchAge < 0xFFFF)) {
				nibLatchAge++;
			}
		}

		if (readPulse > 0) {
			readPulse--;
		}
	}

//	WriteLog("\n");
}

FloppyDrive floppyDrive[2];

static uint8_t SlotIOR(uint16_t address)
{
	uint8_t state = address & 0x0F;

	switch (state)
	{
	case 0x00:
	case 0x01:
	case 0x02:
	case 0x03:
	case 0x04:
	case 0x05:
	case 0x06:
	case 0x07:
		floppyDrive[0].ControlStepper(state);
		break;
	case 0x08:
	case 0x09:
		floppyDrive[0].ControlMotor(state & 0x01);
		break;
	case 0x0A:
	case 0x0B:
		floppyDrive[0].DriveEnable(state & 0x01);
		break;
	case 0x0C:
	case 0x0D:
		floppyDrive[0].SetShiftLoadSwitch(state & 0x01);
		break;
	case 0x0E:
	case 0x0F:
		floppyDrive[0].SetReadWriteSwitch(state & 0x01);
		break;
	}

	// Even addresses return the data register, odd addresses return floating bus reads.
	return (address & 0x01 ? ReadFloatingBus(0) : floppyDrive[0].DataRegister());
}

static void SlotIOW(uint16_t address, uint8_t byte)
{
	uint8_t state = address & 0x0F;

	switch (state)
	{
	case 0x00:
	case 0x01:
	case 0x02:
	case 0x03:
	case 0x04:
	case 0x05:
	case 0x06:
	case 0x07:
		floppyDrive[0].ControlStepper(state);
		break;
	case 0x08:
	case 0x09:
		floppyDrive[0].ControlMotor(state & 0x01);
		break;
	case 0x0A:
	case 0x0B:
		floppyDrive[0].DriveEnable(state & 0x01);
		break;
	case 0x0C:
	case 0x0D:
		floppyDrive[0].SetShiftLoadSwitch(state & 0x01);
		break;
	case 0x0E:
	case 0x0F:
		floppyDrive[0].SetReadWriteSwitch(state & 0x01);
		break;
	}

	// Odd addresses write to the Data register, even addresses have no data effect.
	if (state & 0x01)
		floppyDrive[0].DataRegister(byte);
}


// This slot function doesn't need to differentiate between separate instances
// of FloppyDrive
static uint8_t SlotROM(uint16_t address)
{
#ifndef TEST13
	return diskROM[address];
#else
	return diskROM13[address];
#endif
}

void InstallFloppy(uint8_t slot)
{
	SlotData disk = { SlotIOR, SlotIOW, SlotROM, 0, 0, 0 };
	InstallSlotHandler(slot, &disk);
}
