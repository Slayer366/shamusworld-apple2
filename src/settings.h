//
// SETTINGS.H: Header file
//

#ifndef __SETTINGS_H__
#define __SETTINGS_H__

// MAX_PATH isn't defined in stdlib.h on *nix, so we do it here...
#ifdef __GCCUNIX__
#include <limits.h>
#define MAX_PATH		_POSIX_PATH_MAX
#else
#include <stdlib.h>						// for MAX_PATH on MinGW/Darwin
// Win64 kludge
#ifndef MAX_PATH
#define MAX_PATH		_MAX_PATH		// Ugh.
#endif
#endif
#include <stdint.h>

// Volume enum constants
enum
{
	DEFAULT_SPEAKER_VOLUME = 75,
	MAX_SPEAKER_VOLUME = 100,
	DEFAULT_MOCKINGBOARD_VOLUME = 100,
	MAX_MOCKINGBOARD_VOLUME = 200,
	DEFAULT_SPEECH_VOLUME = 100,
	MAX_SPEECH_VOLUME = 200
};

// Settings struct

struct Settings
{
	bool useJoystick;
	bool twoJoysticks;
	bool forceDPad;				// Use D-pad for movement even if a thumbstick or joystick is present/detected
	int32_t joyport;			// Joystick port
	bool hardwareTypeNTSC;		// Set to false for PAL
	bool fullscreen;
	bool useOpenGL;
	uint32_t glFilter;
	uint32_t renderType;
	bool autoStateSaving;		// Auto-state loading/saving on entry/exit
	bool enhancedDiskSpeed;		// Run faster than real time while the floppy is being read/written
	int speakerVolume;			// Apple II speaker volume (0-100 percent)
	bool mouseCardEnabled;		// Apple Mouse Interface Card
	bool mockingboardEnabled;	// Mockingboards (enable in slots 4 and 5)
	int mockingboardVolume;		// Mockingboard volume (percent of the internal default)
	bool speechEnabled;			// Mockingboard speech (SSI-263 and SC-01, auto detected)
	int speechVolume;			// Speech volume (percent of the internal default)

	// Window settings

//	int winX, winY;

	// Paths

	char BIOSPath[MAX_PATH + 1];
	char disksPath[MAX_PATH + 1];
	bool disksPathCLI;       // Runtime-only command-line override; never saved to config
	bool mouseCardModeCLI;   // Runtime-only Mouse Card/Mockingboard override; never saved to config
	char autoStatePath[MAX_PATH + 1];
	char hd[2][MAX_PATH + 1];

	// Card slots
//	uint8_t cardSlot[5];		// 0-1 = Disk ][, 2-3 = Mockingboard, 4 = AHSSCSI
};

// Render types

//enum { RT_NORMAL = 0, RT_TV = 1 };

// Exported functions

//void LoadSettings(void);
bool LoadSettings(const char * altConfig);
void SaveSettings(void);

// Exported variables

extern Settings settings;

#endif	// __SETTINGS_H__

