//
// config.cpp
//
// Configuration GUI
// by James Hammons
// © 2019 Underground Software
//

#include "config.h"
#include <vector>
#include "elements.h"
//#include "font10pt.h"
#include "font13pt.h"
#include "gui.h"
#include "diskselector.h"
#include "harddrive.h"
#include "log.h"
#include "settings.h"
#include "sound.h"
#include "ssi263.h"
#include "vay8910.h"
#include "video.h"
#include "gfx/harddrive-icon.c"
#include "gfx/vol_icons.c"

//#define C_WIDTH	402
//#define C_HEIGHT	322
#define C_WIDTH		400
#define C_HEIGHT	320
#define C_XPOS		((VIRTUAL_SCREEN_WIDTH - C_WIDTH) / 2)
#define C_YPOS		((VIRTUAL_SCREEN_HEIGHT - C_HEIGHT) / 2)

#define HD_ICON_X		174
#define HD_ICON_Y		234
#define HD_ICON_W		52
#define HD_ICON_H		64
#define HD_EJECT_X		195
#define HD_EJECT_Y		302
#define HD_EJECT_HOT_X	191
#define HD_EJECT_HOT_Y	298
#define HD_EJECT_HOT_W	20
#define HD_EJECT_HOT_H	18

static SDL_Texture * window = NULL;
static SDL_Texture * hardDriveIcon = NULL;
static SDL_Texture * volumeButtonStrip = NULL;
//static uint32_t windowPixels[C_WIDTH * C_HEIGHT];
//static SDL_Texture * cardTex[3] = { 0 };
//static SDL_Texture * cardBay = NULL;
bool Config::showWindow = false;

std::vector<void *> objList;

static bool dragging = false;
static bool entered = false;
static bool refresh = false;
//static bool cb1Checked = false;
//static bool cb2Checked = false;
//static bool cb3Checked = false;
//static bool cb4Checked = false;
//static bool cbnChecked = false;
//static char le1[512] = { 0 };
static bool hardDriveHovered = false;
static bool hardDriveEjectHovered = false;

//static const char cb2Text[] = "Enable hard drive";
//static const char cb4Text[] = "Automatically switch to Apple ][ mode for games that require it";
//static const char cbnText[] = "Don't check this box";
//static const char le1Text[] = "HD1 location:";
static const char cbAutoSaveText[]     = "Automatically save state on exit";
static const char cb2ControllersText[] = "Enable two-player controller support";
static const char cbDpadText[]         = "Use D-Pad instead of joystick or thumbstick";
static const char cbFullscreenText[]   = "Run Apple2 in full screen mode";
static const char cardNote[]           = "Only Mockingboard or Mouse Card can be enabled";
static const char cbMockingboardText[] = "Enable Mockingboard support";
static const char cbMouseCardText[]    = "Enable Mouse Card support";
static const char restartNote[]        = "NOTE: Some settings require an emulator restart.";

enum VolumeDevice {
	VOLDEV_SPEAKER = 0,
	VOLDEV_MOCKINGBOARD,
	VOLDEV_SPEECH,
	VOLDEV_COUNT
};

enum VolumeButtonType {
	VOLBTN_DOWN = 0,
	VOLBTN_RESET,
	VOLBTN_UP,
	VOLBTN_COUNT
};

struct VolumeButton
{
	SDL_Rect rect;
	bool hovered;
};

// The label begins at the minus button's left edge. The percentage field is
// right-aligned to the plus button's right edge.
static const char *volumeLabels[VOLDEV_COUNT] = { "Sound", "Mockingboard", "Speech" };
static const int volumeGroupX[VOLDEV_COUNT] =   {      24,            132,      288 };
static const int volumeGroupWidth[VOLDEV_COUNT] = {    88,            136,       88 };
static const int volumeLabelY = 175;
static const int volumeButtonY = 196;
static const int volumeButtonWidth = 28;
static const int volumeButtonHeight = 18;
static VolumeButton volumeButtons[VOLDEV_COUNT][VOLBTN_COUNT];

static const char cbChecked[(9 * 11) + 1] =
	"       @@"
	"       @@"
	"      @@ "
	"      @@ "
	"     @@  "
	"  @@ @@  "
	"@@  @@   "
	" @@ @@   "
	"  @@@ @  "
	" @ @@ @  "
	" @@  @@  ";

static const char cbUnchecked[(9 * 11) + 1] =
	"         "
	"         "
	"         "
	"         "
	"         "
	" @@@@@@  "
	" @    @  "
	" @    @  "
	" @    @  "
	" @    @  "
	" @@@@@@  ";

static const char ejectGlyph[(10 * 9) + 1] =
	"    @@    "
	"   @@@@   "
	"  @@@@@@  "
	" @@@@@@@@ "
	"@@@@@@@@@@"
	"          "
	"@@@@@@@@@@"
	"@@@@@@@@@@"
	"@@@@@@@@@@";

static const char slotNum[7][(5 * 5) + 1] =
{
	"  @  "
	"@@@  "
	"  @  "
	"  @  "
	"@@@@@",

	"@@@@ "
	"    @"
	" @@@ "
	"@    "
	"@@@@@",

	"@@@@ "
	"    @"
	" @@@ "
	"    @"
	"@@@@ ",

	"@  @ "
	"@  @ "
	"@@@@@"
	"   @ "
	"   @ ",

	"@@@@@"
	"@    "
	"@@@@ "
	"    @"
	"@@@@",

	" @@@@"
	"@    "
	"@@@@ "
	"@   @"
	" @@@ ",

	"@@@@@"
	"    @"
	"   @ "
	"  @  "
	" @   "
};

//static uint8_t card1[(96 * 11) + 1] = { 0 };
/*
0123456789ABCDEF
----------------
@ABCDEFGHIJKLMNO
PQRSTUVWXYZ

m zorched to D ($6D -> $44) [0110 1101 -> 0100 0100]

*/

static void InitializeVolumeButtons(void)
{
	for (int device = 0; device < VOLDEV_COUNT; device++)
	{
		const int x = volumeGroupX[device];
		const int width = volumeGroupWidth[device];
		const int positions[VOLBTN_COUNT] = {
			x,
			x + ((width - volumeButtonWidth) / 2),
			x + width - volumeButtonWidth
		};

		for (int button = 0; button < VOLBTN_COUNT; button++)
		{
			volumeButtons[device][button].rect = {
				positions[button], volumeButtonY,
				volumeButtonWidth, volumeButtonHeight
			};
			volumeButtons[device][button].hovered = false;
		}
	}
}

static int GetSpeakerVolumePercent(void)
{
	return (GetVolume() * 100 + 8) / 16;
}

static int GetMockingboardVolumePercent(void)
{
	const float percent = (VAY_3_8910::maxVolume * 100.0f) / 8192.0f;
	return (percent <= 0.0f) ? 0 : (int)(percent + 0.5f);
}

static int GetVolumePercent(int device)
{
	switch (device)
	{
	case VOLDEV_SPEAKER:      return GetSpeakerVolumePercent();
	case VOLDEV_MOCKINGBOARD: return GetMockingboardVolumePercent();
	case VOLDEV_SPEECH:       return settings.speechVolume;
	default:                  return 0;
	}
}

static void AdjustVolume(int device, int button)
{
	const bool reset = (button == VOLBTN_RESET);
	const bool increase = (button == VOLBTN_UP);

	switch (device)
	{
	case VOLDEV_SPEAKER:
		if (reset) {
			SetVolumePercent(DEFAULT_SPEAKER_VOLUME);
		} else if (increase) {
			VolumeUp();
		} else {
			VolumeDown();
		}
		settings.speakerVolume = GetSpeakerVolumePercent();
		break;

	case VOLDEV_MOCKINGBOARD:
	{
		int percent = reset ? DEFAULT_MOCKINGBOARD_VOLUME
			: GetMockingboardVolumePercent() + (increase ? 10 : -10);
		if (percent < 0) percent = 0;
		if (percent > MAX_MOCKINGBOARD_VOLUME) percent = MAX_MOCKINGBOARD_VOLUME;
		VAY_3_8910::maxVolume = 8192.0f * (percent / 100.0f);
		settings.mockingboardVolume = percent;
		break;
	}

	case VOLDEV_SPEECH:
		if (reset) {
			settings.speechVolume = DEFAULT_SPEECH_VOLUME;
		} else {
		//	settings.speechVolume += increase ? 5 : -5;
			settings.speechVolume += increase ? 10 : -10;
			if (settings.speechVolume < 0) settings.speechVolume = 0;
			if (settings.speechVolume > MAX_SPEECH_VOLUME) {
				settings.speechVolume = MAX_SPEECH_VOLUME;
			}
		}
		SpeechSetVolume(settings.speechVolume);
		break;
	}
}

static void DrawVolumeControls(SDL_Renderer *renderer)
{
	// Keep each device's controls in its own softly tinted cubicle.
	static const SDL_Rect volumePanels[VOLDEV_COUNT] = {
		{ 20, 170, 96, 50 },
		{ 128, 170, 144, 50 },
		{ 284, 170, 96, 50 }
	};

	for (int device = 0; device < VOLDEV_COUNT; device++) {
		SDL_SetRenderDrawColor(renderer, 0x86, 0x4A, 0x18, 0xFF);
		SDL_RenderFillRect(renderer, &volumePanels[device]);
		SDL_SetRenderDrawColor(renderer, 0xA8, 0x70, 0x3E, 0xFF);
		SDL_RenderDrawRect(renderer, &volumePanels[device]);
	}

	// Shift the existing character-grid text by the remainder so the label
	// row can sit between two font rows without changing the GUI drawing API.
	SDL_Rect originalViewport;
	SDL_RenderGetViewport(renderer, &originalViewport);

	for (int device = 0; device < VOLDEV_COUNT; device++)
	{
		SDL_Rect labelViewport = originalViewport;
		labelViewport.x += volumeGroupX[device] % FONT_WIDTH;
		labelViewport.y += volumeLabelY % FONT_HEIGHT;
		SDL_RenderSetViewport(renderer, &labelViewport);
		GUI::DrawString(renderer, volumeGroupX[device] / FONT_WIDTH,
			volumeLabelY / FONT_HEIGHT, volumeLabels[device]);

		char percentText[16];
		snprintf(percentText, sizeof(percentText), "%3d%%", GetVolumePercent(device));
		const int percentFieldX = volumeGroupX[device] + volumeGroupWidth[device] - (4 * FONT_WIDTH);
		const int percentTextX = percentFieldX + ((strlen(percentText) > 4)
			? (4 - (int)strlen(percentText)) * FONT_WIDTH : 0);
		GUI::DrawStringColor(renderer, percentTextX / FONT_WIDTH,
			volumeLabelY / FONT_HEIGHT, percentText, 0xF0, 0xE4, 0xC8);


		SDL_RenderSetViewport(renderer, &originalViewport);

		for (int button = 0; button < VOLBTN_COUNT; button++)
		{
			const VolumeButton &volumeButton = volumeButtons[device][button];
			if (volumeButtonStrip) {
				SDL_Rect source = { button * 29, 0, volumeButtonWidth, volumeButtonHeight };
				SDL_RenderCopy(renderer, volumeButtonStrip, &source, &volumeButton.rect);
			}

			// Match the existing green selector outline used for the hard-drive icon.
			if (volumeButton.hovered) {
				GUI::DrawBox(renderer, volumeButton.rect.x - 2, volumeButton.rect.y - 2,
					volumeButton.rect.w + 4, volumeButton.rect.h + 4,
					0x20, 0xFF, 0x20);
			}
		}
	}
}

void Config::Init(SDL_Renderer * renderer)
{
	window = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
		SDL_TEXTUREACCESS_TARGET, C_WIDTH, C_HEIGHT);

	if (!window)
	{
		WriteLog("GUI (Config): Could not create window!\n");
		return;
	}

	if (SDL_SetTextureBlendMode(window, SDL_BLENDMODE_BLEND) == -1) {
		WriteLog("GUI (Config): Could not set blend mode for window.\n");
	}

	hardDriveIcon = GUI::CreateTexture(renderer, &hard_drive_icon);

	volumeButtonStrip = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
		SDL_TEXTUREACCESS_STATIC, vol_icons.width, vol_icons.height);
	if (volumeButtonStrip) {
		SDL_SetTextureBlendMode(volumeButtonStrip, SDL_BLENDMODE_BLEND);
		if (SDL_UpdateTexture(volumeButtonStrip, NULL, vol_icons.pixel_data,
			vol_icons.width * vol_icons.bytes_per_pixel) != 0) {
			SDL_DestroyTexture(volumeButtonStrip);
			volumeButtonStrip = NULL;
		}
	}
	InitializeVolumeButtons();

/* (were) Card Slot draggable labeled items
	for(int t=0; t<3; t++)
	{
		cardTex[t] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
			SDL_TEXTUREACCESS_TARGET, 96, FONT_HEIGHT);
		SDL_SetTextureBlendMode(cardTex[t], SDL_BLENDMODE_BLEND);

		SDL_SetRenderTarget(renderer, cardTex[t]);
		SDL_SetRenderDrawColor(renderer, 0x00, 0x00, 0x00, 0x00);
		SDL_RenderClear(renderer);

		SDL_SetRenderDrawColor(renderer, 0x00, 0xAA, 0x00, 0xFF);

//		for(int j=3; j<8; j++)
		for(int j=3; j<FONT_HEIGHT - 3; j++)
			for(int i=0; i<96; i++)
				SDL_RenderDrawPoint(renderer, i, j);
	}

	SDL_SetRenderTarget(renderer, cardTex[0]);
//	GUI::DrawString(renderer, 4, 0, "Disk ][");
	GUI::DrawString(renderer, (12 - (int)strlen("Disk ][")) / 2, 0, "Disk ][");
	SDL_SetRenderTarget(renderer, cardTex[1]);
//	GUI::DrawString(renderer, 2, 0, "Mockingboard");
	GUI::DrawString(renderer, (12 - (int)strlen("Mockingboard")) / 2, 0, "Mockingboard");
	SDL_SetRenderTarget(renderer, cardTex[2]);
//	GUI::DrawString(renderer, 6, 0, "SCSI");
	GUI::DrawString(renderer, (12 - (int)strlen("SCSI")) / 2, 0, "SCSI");

//	cardBay = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 123, 99);
	cardBay = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 134, 110);
	SDL_SetTextureBlendMode(cardBay, SDL_BLENDMODE_BLEND);
	SDL_SetRenderTarget(renderer, cardBay);
	SDL_SetRenderDrawColor(renderer, 0x00, 0x00, 0x00, 0x00);
	SDL_RenderClear(renderer);

//	GUI::DrawBox(renderer, 5, 5, 118, 88, 0xFF, 0xFF, 0xFF);
	GUI::DrawBox(renderer, 5, 5, 129, 100, 0xFF, 0xFF, 0xFF);
	GUI::DrawStringVert(renderer, 5, 33 + 21, " SLOTS ");

	for(int t=0; t<7; t++)
	{
//		GUI::DrawBox(renderer, FONT_WIDTH * 2, (FONT_HEIGHT * (t + 1)) + 3, 96, 5, 0xFF, 0xFF, 0xFF);
//		GUI::DrawCharArray(renderer, slotNum[t], 112, (FONT_HEIGHT * (t + 1)) + 3, 5, 5, 0xFF, 0xFF, 0xFF);
		GUI::DrawBox(renderer, (FONT_WIDTH * 3) - 4, (FONT_HEIGHT * (t + 1)) + 3, 96, 5, 0xFF, 0xFF, 0xFF);
		GUI::DrawCharArray(renderer, slotNum[t], 120, (FONT_HEIGHT * (t + 1)) + 3, 5, 5, 0xFF, 0xFF, 0xFF);
	}
*/
	SDL_SetRenderTarget(renderer, NULL);

//	objList.push_back(new CheckBox(1, 2, &cb2Checked, cb2Text));
//	objList.push_back(new CheckBox(1, 4, &cb4Checked, cb4Text));
//	objList.push_back(new CheckBox(1, 27, &cbnChecked, cbnText));
//	objList.push_back(new LineEdit(1, 6, le1, 48, le1Text));
	objList.push_back(new CheckBox(1, 1, &settings.autoStateSaving, cbAutoSaveText));
	objList.push_back(new CheckBox(1, 2, &settings.twoJoysticks, cb2ControllersText));
	objList.push_back(new CheckBox(1, 3, &settings.forceDPad, cbDpadText));
	objList.push_back(new CheckBox(1, 4, &settings.fullscreen, cbFullscreenText));
	objList.push_back(new CheckBox(1, 8, &settings.mockingboardEnabled, cbMockingboardText));
	objList.push_back(new CheckBox(1, 9, &settings.mouseCardEnabled, cbMouseCardText));


/*
	objList.push_back(new Draggable(1 * FONT_WIDTH, 8 * FONT_HEIGHT, 96, FONT_HEIGHT, &settings.cardSlot[0], cardTex[0]));
	objList.push_back(new Draggable(1 * FONT_WIDTH, 9 * FONT_HEIGHT, 96, FONT_HEIGHT, &settings.cardSlot[1], cardTex[0]));
	objList.push_back(new Draggable(1 * FONT_WIDTH, 10 * FONT_HEIGHT, 96, FONT_HEIGHT, &settings.cardSlot[2], cardTex[1]));
	objList.push_back(new Draggable(1 * FONT_WIDTH, 11 * FONT_HEIGHT, 96, FONT_HEIGHT, &settings.cardSlot[3], cardTex[1]));
	objList.push_back(new Draggable(1 * FONT_WIDTH, 12 * FONT_HEIGHT, 96, FONT_HEIGHT, &settings.cardSlot[4], cardTex[2]));
*/
}


void Config::ShowWindow(void)
{
	entered = false;
	showWindow = true;
	refresh = true;
}


void Config::HideWindow(void)
{
	showWindow = false;
	hardDriveHovered = false;
	hardDriveEjectHovered = false;

	for (int device = 0; device < VOLDEV_COUNT; device++) {
		for (int button = 0; button < VOLBTN_COUNT; button++) {
			volumeButtons[device][button].hovered = false;
		}
	}

	refresh = true;
}


void Config::MouseDown(int32_t x, int32_t y, uint32_t buttons)
{
	if (!showWindow || !entered) {
		return;
	}

	int32_t nx = x - C_XPOS;
	int32_t ny = y - C_YPOS;

	for (int device = 0; device < VOLDEV_COUNT; device++)
	{
		for (int button = 0; button < VOLBTN_COUNT; button++)
		{
			const SDL_Rect &rect = volumeButtons[device][button].rect;
			if (nx >= rect.x && nx < rect.x + rect.w
				&& ny >= rect.y && ny < rect.y + rect.h)
			{
				AdjustVolume(device, button);
				refresh = true;
				return;
			}
		}
	}

	if (HardDriveIsMounted()
		&& nx >= HD_EJECT_HOT_X && nx < (HD_EJECT_HOT_X + HD_EJECT_HOT_W)
		&& ny >= HD_EJECT_HOT_Y && ny < (HD_EJECT_HOT_Y + HD_EJECT_HOT_H))
	{
		EjectHardDrive();
		SpawnMessage("*** HARD DRIVE EJECTED ***");
		hardDriveEjectHovered = false;
		refresh = true;
		return;
	}

	if (nx >= (HD_ICON_X - 2) && nx < (HD_ICON_X + HD_ICON_W + 2)
		&& ny >= (HD_ICON_Y - 2) && ny < (HD_ICON_Y + HD_ICON_H + 2))
	{
		HideWindow();
		DiskSelector::ShowWindow(0, true);
		return;
	}

	dragging = true;
	std::vector<void *>::iterator i;

	for(i=objList.begin(); i!=objList.end(); i++)
	{
		Object * obj = (Object *)(*i);

		switch (obj->type)
		{
		case OTCheckBox:
		{
			CheckBox * cb = (CheckBox *)obj;

			if (cb->hovered)
			{
				*(cb->state) = !(*(cb->state));

				// The Mouse Card and first Mockingboard share slot 4.  Enabling
				// either one disables the other; either may still be turned off.
				if (cb->state == &settings.mockingboardEnabled && settings.mockingboardEnabled)
				{
					settings.mouseCardEnabled = false;
				}
				else if (cb->state == &settings.mouseCardEnabled && settings.mouseCardEnabled)
				{
					settings.mockingboardEnabled = false;
				}

				// Enabling two-player controller support also enables joystick input.
				// Disabling two-player support must not disable joystick input.
				if (cb->state == &settings.twoJoysticks && settings.twoJoysticks) {
					settings.useJoystick = true;
				}

				refresh = true;
			}

			break;
		}

		case OTDraggable:
		{
			Draggable * d = (Draggable *)obj;

			if (d->hovered)
			{
				d->dragging = true;
				refresh = true;
			}

			break;
		}

		default:
			break;
		}
	}
}


void Config::MouseUp(int32_t x, int32_t y, uint32_t buttons)
{
	if (!showWindow)
		return;

	dragging = false;
	std::vector<void *>::iterator i;

	for(i=objList.begin(); i!=objList.end(); i++)
	{
		Object * obj = (Object *)(*i);

		switch (obj->type)
		{
		case OTDraggable:
		{
			Draggable * d = (Draggable *)obj;

			if (d->dragging)
			{
				d->dragging = false;

//				if ((d->r.x > 120) && (d->r.x < 220)
				if ((d->r.x > 128) && (d->r.x < 228)
					&& (d->r.y > (8 * FONT_HEIGHT))
					&& (d->r.y < (15 * FONT_HEIGHT)))
				{
					*(d->spot) = ((d->r.y - (8 * FONT_HEIGHT)) / FONT_HEIGHT) + 1;
//					d->r.x = 120;
					d->r.x = 128;
					d->r.y = (7 + *(d->spot)) * FONT_HEIGHT;
				}
				else
				{
					d->r.x = d->homex;
					d->r.y = d->homey;
					*(d->spot) = 0;
				}

				refresh = true;
			}

			break;
		}
		}
	}
}


static int32_t oldx, oldy;
void Config::MouseMove(int32_t x, int32_t y, uint32_t buttons)
{
	if (!showWindow)
		return;

	int32_t nx = x - C_XPOS, ny = y - C_YPOS;

	// Check to see if C has been hovered yet, and, if so, set a flag to show
	// that it has
	if (!entered && ((nx >= 0) && (nx <= C_WIDTH) && (ny >= 0) && (ny <= C_HEIGHT))) {
		entered = true;
	}

	// Check to see if the C, since being hovered, is now no longer being
	// hovered
//N.B.: Should probably make like a 1/2 to 1 second timeout to allow for overshooting the edge of the thing, maybe have the window fade out gradually and let it come back if you enter before it leaves...
	if (entered && ((nx < 0) || (nx > C_WIDTH) || (ny < 0) || (ny > C_HEIGHT)))
	{
		showWindow = false;
		hardDriveHovered = false;
		hardDriveEjectHovered = false;

		for (int device = 0; device < VOLDEV_COUNT; device++) {
			for (int button = 0; button < VOLBTN_COUNT; button++) {
				volumeButtons[device][button].hovered = false;
			}
		}

		refresh = true;
		return;
	}

	// Bail out if the C hasn't been entered yet
	if (!entered) {
		return;
	}

	bool oldHardDriveHovered = hardDriveHovered;
	bool oldHardDriveEjectHovered = hardDriveEjectHovered;
	hardDriveHovered = (nx >= (HD_ICON_X - 2) && nx < (HD_ICON_X + HD_ICON_W + 2)
		&& ny >= (HD_ICON_Y - 2) && ny < (HD_ICON_Y + HD_ICON_H + 2));
	hardDriveEjectHovered = HardDriveIsMounted()
		&& nx >= HD_EJECT_HOT_X && nx < (HD_EJECT_HOT_X + HD_EJECT_HOT_W)
		&& ny >= HD_EJECT_HOT_Y && ny < (HD_EJECT_HOT_Y + HD_EJECT_HOT_H);

	for (int device = 0; device < VOLDEV_COUNT; device++)
	{
		for (int button = 0; button < VOLBTN_COUNT; button++)
		{
			VolumeButton &volumeButton = volumeButtons[device][button];
			const SDL_Rect &rect = volumeButton.rect;
			const bool oldHover = volumeButton.hovered;
			volumeButton.hovered = (nx >= rect.x && nx < rect.x + rect.w
				&& ny >= rect.y && ny < rect.y + rect.h);
			if (oldHover != volumeButton.hovered) {
				refresh = true;
			}
		}
	}

	if (!oldHardDriveHovered && hardDriveHovered) {
		const char *imageName = HardDriveGetImageName();
		if (imageName) {
			char displayName[256];
				size_t len = strlen(imageName);
				if (len >= sizeof(displayName)) {
					len = sizeof(displayName) - 1;
				}
				memcpy(displayName, imageName, len);
				displayName[len] = '\0';

				char *extension = strrchr(displayName, '.');
				if (extension && extension != displayName) {
					*extension = '\0';
				}
				SpawnMessage("%s", displayName);
		} else {
			SpawnMessage("Insert hard disk image into HDD #1");
		}
	}

	if (oldHardDriveHovered != hardDriveHovered || oldHardDriveEjectHovered != hardDriveEjectHovered) {
		refresh = true;
	}

	std::vector<void *>::iterator i;

	for(i=objList.begin(); i!=objList.end(); i++)
	{
		Object * obj = (Object *)(*i);

		switch (obj->type)
		{
		case OTCheckBox:
		{
			CheckBox * cb = (CheckBox *)obj;
			bool oldHover = cb->hovered;
/*
			cb->hovered = (((nx >= ((cb->r.x * FONT_WIDTH) + 1))
//				&& (nx <= ((cb->r.x * FONT_WIDTH) + 6))
				&& (nx <= ((cb->r.x * FONT_WIDTH) + 7))
				&& (ny >= ((cb->r.y * FONT_HEIGHT) + 3))
				&& (ny <= ((cb->r.y * FONT_HEIGHT) + 8))) ? true : false);
*/
			cb->hovered = (((nx >= ((cb->r.x * FONT_WIDTH) - 2))
				&& (nx < ((cb->r.x + 2 + (int)strlen(cb->text)) * FONT_WIDTH))
				&& (ny >= ((cb->r.y * FONT_HEIGHT) - 2))
				&& (ny <= ((cb->r.y * FONT_HEIGHT) + 10))) ? true : false);

			if (oldHover != cb->hovered)
				refresh = true;

			break;
		}

		case OTLineEdit:
		{
			LineEdit * le = (LineEdit *)obj;
			int32_t labelLen = strlen(le->label);
			bool oldHover = le->hovered;
			le->hovered = (((nx >= ((le->r.x + labelLen + 1) * FONT_WIDTH))
				&& (nx <= ((le->r.x + labelLen + 1 + le->size) * FONT_WIDTH))
				&& (ny >= ((le->r.y * FONT_HEIGHT)))
				&& (ny <= ((le->r.y + 1) * FONT_HEIGHT))) ? true : false);

			if (oldHover != le->hovered)
				refresh = true;

			break;
		}

		case OTDraggable:
		{
			Draggable * d = (Draggable *)obj;

			if (!d->dragging)
			{
				bool oldHover = d->hovered;
				d->hovered = (((nx >= d->r.x) && (nx < (d->r.x + d->r.w))
					&& (ny >= d->r.y) && (ny < (d->r.y + d->r.h)))
					? true : false);

				if (oldHover != d->hovered)
					refresh = true;
			}
			else
			{
				d->r.x += (nx - oldx);
				d->r.y += (ny - oldy);
				refresh = true;
			}

			break;
		}

		default:
			break;
		}
	}

	oldx = nx;
	oldy = ny;
}


bool Config::KeyDown(uint32_t key)
{
	if (!showWindow)
		return false;

//	bool response = false;
	std::vector<void *>::iterator i;

	for(i=objList.begin(); i!=objList.end(); i++)
	{
		Object * obj = (Object *)(*i);

		switch (obj->type)
		{
		case OTLineEdit:
		{
			LineEdit * le = (LineEdit *)obj;

			if (le->hovered)
			{
				uint32_t textLen = strlen(le->text);
				le->text[textLen] = key;
				refresh = true;
WriteLog("Config: textLen=%u, key=%02X\n", textLen, key);
				return true;
			}

			break;
		}

		default:
			break;
		}
	}

	return false;
}


void Config::DrawElements(SDL_Renderer * renderer)
{
	// DrawElements renders into the config texture, but the renderer draw
	// color is shared with the main render target. Preserve it so the config
	// window's background/panel colors cannot affect later main-screen clears.
	Uint8 oldR, oldG, oldB, oldA;
	SDL_GetRenderDrawColor(renderer, &oldR, &oldG, &oldB, &oldA);

	SDL_SetRenderDrawColor(renderer, 0x7F, 0x3F, 0x00, 0xEF);
	SDL_RenderClear(renderer);

/* (was) Card-slot bay graphic
//	SDL_Rect cbRect = { 108, FONT_HEIGHT * 7, 123, 99 };
	SDL_Rect cbRect = { 108, FONT_HEIGHT * 7, 134, 110 };
	SDL_RenderCopy(renderer, cardBay, NULL, &cbRect);
*/

	// Display note that the Mockingboard and Mouse Card cannot be enabled at the same time.
	const int cardNoteColumn = (C_WIDTH / FONT_WIDTH - (int)strlen(cardNote)) / 2;
	GUI::DrawStringColor(renderer, cardNoteColumn, 6, cardNote, 0x10, 0xFF, 0xFF);

	// Display note that some settings may require restarting the emulator.
	const int restartNoteColumn = (C_WIDTH / FONT_WIDTH - (int)strlen(restartNote)) / 2;
//	GUI::DrawString(renderer, restartNoteColumn, 5, restartNote);
	GUI::DrawStringColor(renderer, restartNoteColumn, 11, restartNote, 0x10, 0xFF, 0xFF);

	std::vector<void *>::iterator i;

	for(i=objList.begin(); i!=objList.end(); i++)
	{
		Object * obj = (Object *)(*i);

		switch (obj->type)
		{
		case OTCheckBox:
		{
			CheckBox * cb = (CheckBox *)obj;
			uint8_t r = 0x00, g = 0xAA, b = 0x00;

			if (cb->hovered)
				r = 0x20, g = 0xFF, b = 0x20;

			GUI::DrawCharArray(renderer, (*(cb->state) ? cbChecked : cbUnchecked), cb->r.x * FONT_WIDTH, (cb->r.y * FONT_HEIGHT) - 2, 9, 11, r, g, b);
			GUI::DrawString(renderer, cb->r.x + 2, cb->r.y, cb->text);
			break;
		}

		case OTLineEdit:
		{
			LineEdit * le = (LineEdit *)obj;
			GUI::DrawString(renderer, le->r.x, le->r.y, le->label);
			uint32_t labelLen = strlen(le->label);
			uint8_t r = 0x00, g = 0xAA, b = 0x00;

			if (le->hovered)
				r = 0x20, g = 0xFF, b = 0x20;

			GUI::DrawBox(renderer, FONT_WIDTH * (le->r.x + labelLen + 1), FONT_HEIGHT * le->r.y, FONT_WIDTH * le->size, FONT_HEIGHT, r, g, b);
			GUI::DrawString(renderer, le->r.x + labelLen + 1, le->r.y, le->text);
			break;
		}

		case OTDraggable:
		{
			Draggable * d = (Draggable *)obj;
			SDL_RenderCopy(renderer, d->img, NULL, &d->r);
			break;
		}

		default:
			break;
		}
	}

	DrawVolumeControls(renderer);

	// Hard-drive icon, centered at the bottom of the config window.
	if (hardDriveIcon) {
		SDL_Rect driveRect = { HD_ICON_X, HD_ICON_Y, HD_ICON_W, HD_ICON_H };
		SDL_RenderCopy(renderer, hardDriveIcon, NULL, &driveRect);
		if (hardDriveHovered) {
			GUI::DrawBox(renderer, HD_ICON_X - 2, HD_ICON_Y - 2, HD_ICON_W + 4, HD_ICON_H + 4, 0x20, 0xFF, 0x20);
		}
	}

	if (HardDriveIsMounted()) {
		GUI::DrawCharArray(renderer, ejectGlyph, HD_EJECT_X, HD_EJECT_Y,
			10, 9, hardDriveEjectHovered ? 0x20 : 0x00,
			hardDriveEjectHovered ? 0xFF : 0xAA,
			hardDriveEjectHovered ? 0x20 : 0x00);
	}

	// Restore the caller's draw color before Config::Render switches back to
	// the main target. SDL_RenderClear uses this shared renderer state.
	SDL_SetRenderDrawColor(renderer, oldR, oldG, oldB, oldA);
}


void Config::Render(SDL_Renderer * renderer)
{
	if (!(window && showWindow)) {
		return;
	}

	// Keyboard volume controls can change values while this window is open.
	// Compare the displayed values each frame so the readouts stay current.
	static int lastVolumePercent[VOLDEV_COUNT] = { -1, -1, -1 };
	for (int device = 0; device < VOLDEV_COUNT; device++) {
		if (GetVolumePercent(device) != lastVolumePercent[device]) {
			refresh = true;
		}
	}

	if (refresh)
	{
		SDL_SetRenderTarget(renderer, window);
		DrawElements(renderer);
		// If F5, F6, F7, or F8 keys are used to change the volumes while the
		// config GUI window is open, perform a window refresh
		for (int device = 0; device < VOLDEV_COUNT; device++) {
			lastVolumePercent[device] = GetVolumePercent(device);
		}
		refresh = false;
	}

	SDL_SetRenderTarget(renderer, NULL);

	SDL_Rect dst = { C_XPOS, C_YPOS, C_WIDTH, C_HEIGHT };
	SDL_RenderCopy(renderer, window, NULL, &dst);
}
