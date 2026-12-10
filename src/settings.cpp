//
// settings.cpp: Apple2 configuration loading/saving support
//
// by James Hammons
// (C) 2019 Underground Software
//

#include "settings.h"

#include <stdlib.h>
#include <errno.h>
#include <map>
#include <string>
//#include <SDL2/SDL.h>
#include "fileio.h"
#include "log.h"
//#include "video.h"

// Global variables

Settings settings;

// Private variables

static const char configPath[5][32] = {
	"./apple2.cfg",			// CWD
	"~/apple2.cfg",			// Home directory
	"~/.apple2/apple2.cfg",	// Home under .apple2 directory
	"/etc/apple2.cfg",		// /etc
	"apple2.cfg"			// Somewhere in the path
};

static int8_t configLoc = -1;
static std::string altConfigPath;
static std::map<std::string, std::string> keystore;

// Private function prototypes

static int8_t FindConfig(void);
static bool ParseConfigFile(void);
static bool GetValue(const char *, bool);
static int GetValue(const char *, int);
static int GetPercentValue(const char *, int, int);
static const char * GetValue(const char *, const char *);
static void SetValue(const char * key, bool value);
static void SetValue(const char * key, int value);
static void SetValue(const char * key, unsigned int value);
static void SetValue(const char * key, const char * value);
static void CheckForTrailingSlash(char * path);
static void UpdateConfigFile(void);


//
// Load Apple2's settings
//
//void LoadSettings(void)
bool LoadSettings(const char * altConfig)
{
	altConfigPath = altConfig ? altConfig : "";
	settings.disksPathCLI = false;
	settings.mouseCardModeCLI = false;
//	ParseConfigFile();
	if (!ParseConfigFile()) {
		return false;
	}

	settings.useJoystick = GetValue("useJoystick", false);
	settings.twoJoysticks = GetValue("2Joysticks", false);
	settings.forceDPad = GetValue("forceDPad", false);
	settings.joyport = GetValue("joyport", 0);
	settings.hardwareTypeNTSC = GetValue("hardwareTypeNTSC", true);
	settings.fullscreen = GetValue("fullscreen", false);
	settings.useOpenGL = GetValue("useOpenGL", true);
	settings.glFilter = GetValue("glFilterType", 0);
	settings.renderType = GetValue("renderType", 0);
	settings.autoStateSaving = GetValue("autoSaveState", false);
	settings.enhancedDiskSpeed = GetValue("enhancedDiskSpeed", true);
//	settings.speakerVolume = GetPercentValue("speakerVolume", 75, 100);
	settings.speakerVolume = GetPercentValue("speakerVolume", DEFAULT_SPEAKER_VOLUME, MAX_SPEAKER_VOLUME);
	settings.mouseCardEnabled = GetValue("mouseCardEnabled", false);
	settings.mockingboardEnabled = GetValue("mockingboardEnabled", true);
//	settings.mockingboardVolume = GetPercentValue("mockingboardVolume", 100, 1000);
	settings.mockingboardVolume = GetPercentValue("mockingboardVolume", DEFAULT_MOCKINGBOARD_VOLUME, MAX_MOCKINGBOARD_VOLUME);
	settings.speechEnabled = GetValue("speechEnabled", true);
//	settings.speechVolume = GetPercentValue("speechVolume", 100, 400);
	settings.speechVolume = GetPercentValue("speechVolume", DEFAULT_SPEECH_VOLUME, MAX_SPEECH_VOLUME);

	// The Mouse Card and first Mockingboard share slot 4.
	// If the config file enables both, preserve the Mockingboard default and disable the mouse.
	if (settings.mouseCardEnabled && settings.mockingboardEnabled)
	{
		WriteLog("Settings: Mouse Card and Mockingboard both enabled; keeping Mockingboard enabled.\n");
		settings.mouseCardEnabled = false;
	}

//	settings.winX = GetValue("windowX", 250);
//	settings.winY = GetValue("windowY", 100);

//	strcpy(settings.BIOSPath, sdlemu_getval_string("BIOSROM", "./ROMs/apple2e-enhanced.rom"));
	strcpy(settings.disksPath, GetValue("disks", "./disks/"));
	strcpy(settings.hd[0], GetValue("harddrive1", ""));
	strcpy(settings.hd[1], GetValue("harddrive2", ""));
	strcpy(settings.autoStatePath, GetValue("autoStateFilename", ""));

	// The slot layout was a proof of concept for the config GUI but it was never
	// actually set up to do anything and since it was also not exactly user friendly
	// I (AAK) have disabled it in favor of simple toggle settings.
//	settings.cardSlot[0] = GetValue("card1", 6);	// Disk ][
//	settings.cardSlot[1] = GetValue("card2", 0);	// Disk ][
//	settings.cardSlot[2] = GetValue("card3", 4);	// Mockingboard
//	settings.cardSlot[3] = GetValue("card4", 5);	// Mockingboard
//	settings.cardSlot[4] = GetValue("card5", 0);	// AHSSCSI

	CheckForTrailingSlash(settings.disksPath);
	return true;
}


//
// Save Apple2's settings
//
void SaveSettings(void)
{
//	SDL_GetWindowPosition(sdlWindow, &settings.winX, &settings.winY);

	SetValue("enhancedDiskSpeed", settings.enhancedDiskSpeed);
	SetValue("speakerVolume", settings.speakerVolume);
	if (!settings.mouseCardModeCLI) {
		SetValue("mouseCardEnabled", settings.mouseCardEnabled);
		SetValue("mockingboardEnabled", settings.mockingboardEnabled);
	}
	SetValue("mockingboardVolume", settings.mockingboardVolume);
	SetValue("speechEnabled", settings.speechEnabled);
	SetValue("speechVolume", settings.speechVolume);
	SetValue("autoSaveState", settings.autoStateSaving);
	SetValue("autoStateFilename", settings.autoStatePath);
	SetValue("useJoystick", settings.useJoystick);
	SetValue("2Joysticks", settings.twoJoysticks);
	SetValue("forceDPad", settings.forceDPad);
	SetValue("joyport", settings.joyport);
	SetValue("hardwareTypeNTSC", settings.hardwareTypeNTSC);
	SetValue("fullscreen", settings.fullscreen);
	SetValue("useOpenGL", settings.useOpenGL);
	SetValue("glFilterType", settings.glFilter);
	SetValue("renderType", settings.renderType);
//	SetValue("windowX", settings.winX);
//	SetValue("windowY", settings.winY);
	if (!settings.disksPathCLI) {
		SetValue("disks", settings.disksPath);
	}
	SetValue("harddrive1", settings.hd[0]);
	SetValue("harddrive2", settings.hd[1]);
//	SetValue("card1", settings.cardSlot[0]);
//	SetValue("card2", settings.cardSlot[1]);
//	SetValue("card3", settings.cardSlot[2]);
//	SetValue("card4", settings.cardSlot[3]);
//	SetValue("card5", settings.cardSlot[4]);

	UpdateConfigFile();
}


static int8_t FindConfig()
{
	for(uint8_t i=0; i<5; i++)
	{
		FILE * f = fopen(configPath[i], "r");

		if (f != NULL)
		{
			fclose(f);
			return i;
		}
	}

	return -1;
}


//
// Read & parse the configuration file into our keystore
//
static bool ParseConfigFile(void)
{
//	configLoc = FindConfig();
	configLoc = altConfigPath.empty() ? FindConfig() : -2;

	if (configLoc == -1)
	{
		WriteLog("Settings: Couldn't find configuration file. Using defaults...\n");
		return true;
	}

//	char * buf = (char *)ReadFile(configPath[configLoc]);
	const char * selectedPath = (configLoc == -2) ? altConfigPath.c_str() : configPath[configLoc];
	char * buf = (char *)ReadFile(selectedPath);
	if (buf == NULL)
	{
		WriteLog("Settings: Could not read configuration file \"%s\".\n", selectedPath);
		return false;
	}
	std::string s(buf);

	const std::string delim = "\n\r";
	std::string::size_type start = s.find_first_not_of(delim, 0);
	std::string::size_type end   = s.find_first_of(delim, start);

	while ((start != std::string::npos) || (end != std::string::npos))
	{
		std::string sub = s.substr(start, end - start);

		if ((sub[0] != '#') && (sub[0] != '['))
		{
			std::string::size_type kStart = sub.find_first_not_of(" ", 0);
			std::string::size_type kEnd   = sub.find_first_of(" ", kStart);
			std::string::size_type vStart = sub.find_first_of(" =\t\n\r", 0);
			std::string::size_type vEnd   = sub.find_first_not_of(" =\t\n\r", vStart);

			if ((kStart != std::string::npos) && (kEnd != std::string::npos)
				&& (vStart != std::string::npos) && (vEnd != std::string::npos))
			{
				keystore[sub.substr(kStart, kEnd - kStart)] = sub.substr(vEnd);
			}
		}

		start = s.find_first_not_of(delim, end);
		end   = s.find_first_of(delim, start);
	}

	free(buf);
	return true;
}


static bool GetValue(const char * key, bool def)
{
	if (keystore.find(key) == keystore.end())
		return def;

	return (atoi(keystore[key].c_str()) == 0 ? false : true);
}


static int GetValue(const char * key, int def)
{
	if (keystore.find(key) == keystore.end())
		return def;

	return atoi(keystore[key].c_str());
}


static int GetPercentValue(const char * key, int def, int maxValue)
{
	std::map<std::string, std::string>::const_iterator i = keystore.find(key);
	if (i == keystore.end() || i->second.empty()) {
		return def;
	}

	errno = 0;
	char * end = NULL;
	long value = strtol(i->second.c_str(), &end, 10);
	while (end != NULL && (*end == ' ' || *end == '\t' || *end == '\r')) {
		end++;
	}
	if (errno == ERANGE || end == i->second.c_str() || end == NULL || *end != '\0'
		|| value < 0 || value > maxValue)
	{
		WriteLog("Settings: Invalid %s value; using default (%d).\n", key, def);
		return def;
	}

	return (int)value;
}


static const char * GetValue(const char * key, const char * def)
{
	if (keystore.find(key) == keystore.end())
		return def;

	return keystore[key].c_str();
}


static void SetValue(const char * key, bool value)
{
	keystore[key] = (value ? "1" : "0");
}


static void SetValue(const char * key, int value)
{
	char buf[64];

	sprintf(buf, "%i", value);
	keystore[key] = buf;
}


static void SetValue(const char * key, unsigned int value)
{
	char buf[64];

	sprintf(buf, "%u", value);
	keystore[key] = buf;
}


static void SetValue(const char * key, const char * value)
{
	keystore[key] = value;
}


//
// Check path for a trailing slash, and append if not present
//
static void CheckForTrailingSlash(char * path)
{
	uint32_t len = strlen(path);

	// If the length is greater than zero, and the last char in the string is
	// not a forward slash, and there's room for one more character, then add a
	// trailing slash.
	if ((len > 0) && (path[len - 1] != '/') && (len < MAX_PATH))
		strcat(path, "/");
}


//
// Update the values in the config file (if one exists) with updated values in
// the keystore.
//
static void UpdateConfigFile(void)
{
	// Sanity check
//	if (configLoc == -1)
	bool createConfig = (configLoc == -1);
	if (createConfig)
	{
		WriteLog("Settings: Creating default config...\n");
		configLoc = 0;
	}
/*
	char * buf = (char *)ReadFile(configPath[configLoc]);

	FILE * f = fopen(configPath[configLoc], "w");
*/
	const char * selectedPath = (configLoc == -2) ? altConfigPath.c_str() : configPath[configLoc];
	char * buf = (char *)ReadFile(selectedPath);
	if (buf == NULL && !createConfig)
	{
		WriteLog("Settings: Could not read config file for updating!\n");
		return;
	}

	FILE * f = fopen(selectedPath, "w");

	if (f == NULL)
	{
		WriteLog("Settings: Could not open config file for writing!\n");
		free(buf);
		return;
	}

//	std::string s(buf);
	std::string s(buf ? buf : "");
	free(buf);

	const std::string delim = "\n\r";
	std::string::size_type start = 0;
	std::string::size_type end   = s.find_first_of(delim, start);

	while (end != std::string::npos)
	{
		if (end > start)
		{
			std::string sub = s.substr(start, end - start);

			if ((sub[0] != '#') && (sub[0] != '['))
			{
				std::string::size_type kStart = sub.find_first_not_of(" ", 0);
				std::string::size_type kEnd   = sub.find_first_of(" ", kStart);

				if ((kStart != std::string::npos)
					&& (kEnd != std::string::npos))
				{
					std::string key = sub.substr(kStart, kEnd - kStart);

					if (keystore.find(key) != keystore.end())
					{
						sub = key + " = " + keystore[key];
						keystore.erase(key);
					}
				}
			}

			fprintf(f, "%s\n", sub.c_str());
		}
		else
			fprintf(f, "\n");

		start = end + 1;
		end   = s.find_first_of(delim, start);
	}

	std::map<std::string, std::string>::iterator i;

	for(i=keystore.begin(); i!=keystore.end(); i++)
		fprintf(f, "%s = %s\n", i->first.c_str(), i->second.c_str());

	fclose(f);
//	free(buf);
}

