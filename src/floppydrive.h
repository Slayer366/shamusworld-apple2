//
// Apple 2 floppy disk support
//

#ifndef __FLOPPY_H__
#define __FLOPPY_H__

// MAX_PATH isn't defined in stdlib.h on *nix, so we do it here...
#ifdef __GCCUNIX__
#include <limits.h>
#define MAX_PATH	_POSIX_PATH_MAX
#else
#include <stdlib.h>		// for MAX_PATH on MinGW/Darwin
// Kludge for Win64
#ifndef MAX_PATH
#define	MAX_PATH	_MAX_PATH
#endif
#endif

#include <stdint.h>
#include <stdio.h>
#include <mutex>
#include <atomic>
#include <thread>

enum { DT_EMPTY = 0, DT_WOZ, DT_DOS33, DT_DOS33_HDR, DT_PRODOS, DT_NYBBLE,
	DFT_UNKNOWN };
enum { DLS_OFF, DLS_READ, DLS_WRITE };

class WOZ2;

class FloppyDrive
{
	public:
		FloppyDrive();
		~FloppyDrive();

		bool LoadImage(const char * filename, uint8_t driveNum = 0);
		bool SaveImage(uint8_t driveNum = 0);
		bool SaveImageAs(const char * filename, uint8_t driveNum = 0);
		void CreateBlankImage(uint8_t driveNum = 0);
		void SwapImages(void);
		const char * ImageName(uint8_t driveNum = 0);
		const char * ImagePath(uint8_t driveNum = 0);
		void EjectImage(uint8_t driveNum = 0);
		bool IsEmpty(uint8_t driveNum = 0);
		bool IsWriteProtected(uint8_t driveNum = 0);
		void SetWriteProtect(bool, uint8_t driveNum = 0);
		int DriveLightStatus(uint8_t driveNum = 0);
		bool SaveState(FILE *);
		bool LoadState(FILE *);

	private:
		uint32_t ReadLong(FILE *);
		void WriteLong(FILE *, uint32_t);

		// I/O functions ($C0Ex accesses)

	public:
		void ControlStepper(uint8_t addr);
		void ControlMotor(uint8_t addr);

		// CPU thread: bracket each emulated frame with these.  BeginCPUFrame
		// politely steps aside if the GUI thread is waiting for the drive, so
		// back-to-back turbo frames can't starve it.
		void BeginCPUFrame(void);
		void EndCPUFrame(void);

		bool IsMotorOn(void) const;
		// Disk turbo support: is there a usable image in the active drive, and has the
		// CPU touched the disk (data register or head stepper) within 'window' cycles?
		bool HasDisk(void) const;
		bool RecentlyAccessed(uint64_t window) const;

		void DriveEnable(uint8_t addr);
		void SetShiftLoadSwitch(uint8_t state);
		void SetReadWriteSwitch(uint8_t state);
		uint8_t DataRegister(void);
		void DataRegister(uint8_t);
		void RunSequencer(uint32_t);

	protected:
		bool DetectImageType(const char * filename, uint8_t driveNum, bool forceDOS33 = false, uint8_t volume = 0xFE);
		void WriteBits(uint8_t * dest, const uint8_t * src, uint16_t bits, uint16_t * start);
		bool WOZifyImage(uint8_t driveNum, uint8_t volume = 0xFE);

	private:
		char imageName[2][MAX_PATH];
		uint8_t * disk[2];
		uint32_t diskSize[2];
		uint8_t diskType[2];
		bool imageDirty[2];
		uint8_t motorOn;
//		uint8_t activeDrive;
		std::atomic<uint8_t> activeDrive;	// Written by the CPU thread, read by the GUI
//		uint8_t ioMode;
		std::atomic<uint8_t> ioMode;
	public: // temp, for testing...  :-P
		uint8_t dataRegister;
	private:
		uint8_t phase[2];
		uint8_t headPos[2];
//		bool ioHappened;
		std::atomic<bool> ioHappened;
		// Locking model (replaces taking a lock on every single I/O access):
		//  * The CPU thread owns the drive state while it runs a frame.  It takes
		//    stateMutex ONCE per frame (BeginCPUFrame/EndCPUFrame) instead of once
		//    per soft-switch access and once per sequencer tick.
		//  * Anything that swaps or frees an image (LoadImage, EjectImage,
		//    SwapImages, LoadState, ...) runs on the GUI/main thread and takes the
		//    same mutex, so it can never overlap a frame in progress.  They wait
		//    for the end of the current frame at most.
		//  * Read-only queries the GUI makes (IsEmpty, ImageName) run on the same
		//    thread as every writer of that data, so they need no lock.
		// Recursive because public operations call other public helpers
		// (e.g. EjectImage -> SaveImage, LoadState -> EjectImage).
		mutable std::recursive_mutex stateMutex;
		std::atomic<int> guiWaiters;	// GUI-side lockers waiting for/holding the mutex
		bool DriveHasUsableImage(uint8_t driveNum) const;

		uint64_t lastAccessClock;	// CPU clock of the last disk data/stepper access
		bool accessSeen;

		uint32_t currentPos[2];

		uint8_t cpuDataBus;
		uint8_t slSwitch;		// Shift/Load soft switch
		uint8_t rwSwitch;		// Read/Write soft switch
		uint8_t readPulse;		// Disk read head "pulse" signal
		uint8_t pulseClock;		// Disk read head bitstream "pulse clock"
		uint8_t sequencerState;
		uint32_t driveOffTimeout;
		uint32_t trackLength[2];
//		uint8_t pulseTiming;	// WOZ disk "optimal" pulse timing (in 0.25µs)
		uint8_t window;

		// NIB-only "grace latch": a byte the sequencer has finished but the CPU
		// has not yet read is held for a short time after the LSS would have
		// cleared it, and is delivered at most once.
		bool nibPrevValid;
		bool nibLatchPending;
		uint8_t nibLatchByte;
		uint16_t nibLatchAge;	// In sequencer clocks (2 per CPU cycle)
		uint32_t prngState;		// Disk II random pulse generator state
};

// Exported functions/variables
void InstallFloppy(uint8_t slot);
extern FloppyDrive floppyDrive[];
extern char sequence[];

#endif	// __FLOPPY_H__

