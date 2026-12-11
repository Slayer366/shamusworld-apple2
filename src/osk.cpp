// On-screen keyboard for ShamusWorld-Apple2

#include "osk.h"

//#include <stdio.h>
//#include <string.h>
#include "apple2.h"
#include "gamecontroller.h"
#include "video.h"
#include "osk_png.h"

/* Key types */
enum
{
	OSK_NORMAL = 0,
	OSK_SPECIAL,
	OSK_APPLE,
	OSK_FUNCTION,
	OSK_SHIFT,
	OSK_CONTROL,
	OSK_CAPS
};

struct OSKKey
{
	int x;
	int y;
	int w;
	int h;

	const char *label;
	int key;
	int type;
	int row;
	int sprite;
	int spriteW;
};

static OSKKey g_keys[80];
static int g_keyCount = 0;
static int g_selected = 0;
static bool g_bOSKVisible = false;

//static bool g_bOSKSelectHeld = false;

static bool g_bOSKShift = false;
static bool g_bOSKCtrl = false;
static bool g_bOSKCaps = false;
static bool g_OSKSelectionInitialized = false;
static SDL_Event g_OSKPendingKeyUps[8];
static unsigned int g_OSKPendingKeyUpCount = 0;
static const Uint32 g_OSKSyntheticWindowID = 0x4F534B31; /* "OSK1" */


// osk.png is embedded into the binary using osk_png.cpp

static SDL_Surface *g_OSKSpriteSheet = NULL;
static SDL_Surface *g_OSKAlphaSheet = NULL;
static SDL_Texture *g_OSKTexture = NULL;
static const Uint8 g_OSKAlphaValues[] = { 255, 190, 140 };

static const int OSK_SPRITE_COUNT = 68;
static const int OSK_SPRITE_HEIGHT = 28;

static const int OSK_GAP = 2;
static const int OSK_ROW_GAP = 2;
static const int OSK_Y_BIAS = 8;

static int g_OSKAlphaMode = 0;

/* Prevent one physical input from producing multiple OSK actions (simultaneous inputs) */
static Uint32 g_OSKLastInputTime = 0;
static const Uint32 OSK_INPUT_DELAY = 75;

/* Prevent immediate Select/Back/Escape presses from immediately closing the OSK. */
static Uint32 g_OSKLastToggleTime = 0;
static int g_OSKLastToggleSource = 0;

/* Suppress the Escape event paired with Select closing the OSK.
** This prevents Escape from being sent to the emulated Apple II
** which can pause emulation or back out of menus.
*/
static int g_OSKEscapeSuppressState = 0; /* 0 = idle, 1 = wait for keydown, 2 = wait for keyup */
static Uint32 g_OSKEscapeSuppressTime = 0;
static const Uint32 OSK_ESCAPE_SUPPRESS_WINDOW = 250;

static bool OSK_ToggleAllowed(int source)
{
	Uint32 now = SDL_GetTicks();

	if (g_OSKLastToggleSource != 0 &&
		source != g_OSKLastToggleSource &&
		(Uint32)(now - g_OSKLastToggleTime) < 250)
	{
		/* Consume the paired event from the same physical input. */
		g_OSKLastToggleSource = 0;
		return false;
	}

	g_OSKLastToggleTime = now;
	g_OSKLastToggleSource = source;
	return true;
}

static void AddKey(int x, int y, int w, int h,
									 const char *label, int key, int type, int row)
{
	if (g_keyCount >= (int)(sizeof(g_keys) / sizeof(g_keys[0])))
		return;

	g_keys[g_keyCount].x = x;
	g_keys[g_keyCount].y = y;
	g_keys[g_keyCount].w = w;
	g_keys[g_keyCount].h = h;
	g_keys[g_keyCount].label = label;
	g_keys[g_keyCount].key = key;
	g_keys[g_keyCount].type = type;
	g_keys[g_keyCount].row = row;

	g_keys[g_keyCount].sprite = g_keyCount;

	g_keyCount++;
}

static void BuildKeyboard()
{
	if (g_keyCount)
		return;

	/* ESC	1 2 3 4 5 6 7 8 9 0 - = DELETE */
	AddKey(0, 0, 0, 0, "ESC", SDLK_ESCAPE, OSK_SPECIAL, 2);

	const char *row1[] =
	{ "1","2","3","4","5","6","7","8","9","0","-","=" };

	const int row1keys[] =
	{ '1','2','3','4','5','6','7','8','9','0','-','=' };

	for (int i = 0; i < 12; i++) {
		AddKey(0, 0, 0, 0, row1[i], row1keys[i], OSK_NORMAL, 2);
	}
	AddKey(0, 0, 0, 0, "DELETE", SDLK_BACKSPACE, OSK_SPECIAL, 2);

	/* TAB Q W E R T Y U I O P [ ] \ */
	AddKey(0, 0, 0, 0, "TAB", SDLK_TAB, OSK_SPECIAL, 3);

	const char *row2[] =
	{ "Q","W","E","R","T","Y","U","I","O","P","[","]","\\" };

	const int row2keys[] =
	{ 'q','w','e','r','t','y','u','i','o','p','[',']','\\' };

	for (int i = 0; i < 13; i++) {
		AddKey(0, 0, 0, 0, row2[i], row2keys[i], OSK_NORMAL, 3);
	}

	/* CONTROL A S D F G H J K L ; ' RETURN */
	AddKey(0, 0, 0, 0, "CONTROL", 0, OSK_CONTROL, 4);

	const char *row3[] =
	{ "A","S","D","F","G","H","J","K","L",";", "'" };

	const int row3keys[] =
	{ 'a','s','d','f','g','h','j','k','l',';','\'' };

	for (int i = 0; i < 11; i++) {
		AddKey(0, 0, 0, 0, row3[i], row3keys[i], OSK_NORMAL, 4);
	}
	AddKey(0, 0, 0, 0, "RETURN", SDLK_RETURN, OSK_SPECIAL, 4);

	/* SHIFT Z X C V B N M , . / SHIFT */
	AddKey(0, 0, 0, 0, "SHIFT", 0, OSK_SHIFT, 5);

	const char *row4[] =
	{ "Z","X","C","V","B","N","M",",",".","/" };

	const int row4keys[] =
	{ 'z','x','c','v','b','n','m',',','.','/' };

	for (int i = 0; i < 10; i++) {
		AddKey(0, 0, 0, 0, row4[i], row4keys[i], OSK_NORMAL, 5);
	}
	AddKey(0, 0, 0, 0, "SHIFT", 0, OSK_SHIFT, 5);

	/* CAPS, `~, -gap-, Open APPLE, Space, Closed APPLE, Left, Right, Down, Up */
	AddKey(0, 0, 0, 0, "CAPS",		0,			OSK_CAPS,    6);
	AddKey(0, 0, 0, 0, "`~",		'`',		OSK_NORMAL,  6);
	AddKey(0, 0, 0, 0, "OPEN",		0,			OSK_APPLE,   6);
	AddKey(0, 0, 0, 0, "SPACE",		' ',		OSK_NORMAL,  6);
	AddKey(0, 0, 0, 0, "CLOSED",	0,			OSK_APPLE,   6);
	AddKey(0, 0, 0, 0, "LEFT",		SDLK_LEFT,	OSK_SPECIAL, 6);
	AddKey(0, 0, 0, 0, "RIGHT",		SDLK_RIGHT,	OSK_SPECIAL, 6);
	AddKey(0, 0, 0, 0, "DOWN",		SDLK_DOWN,	OSK_SPECIAL, 6);
	AddKey(0, 0, 0, 0, "UP",		SDLK_UP,	OSK_SPECIAL, 6);

	/* Emulator function buttons */
	AddKey(0, 0, 0, 0, "Swap Drives",		0, OSK_FUNCTION, 1);
	AddKey(0, 0, 0, 0, "Screenshot",		0, OSK_FUNCTION, -1); // ShamusWorld does not yet have this feature
	AddKey(0, 0, 0, 0, "Quit ShamusWorld",	0, OSK_FUNCTION, 0);
	AddKey(0, 0, 0, 0, "OSK Alpha",			0, OSK_FUNCTION, 1);
	AddKey(0, 0, 0, 0, "Save State",		0, OSK_FUNCTION, 1);
	AddKey(0, 0, 0, 0, "Load State",		0, OSK_FUNCTION, 1);
}

static const int g_OSKSpriteWidths[OSK_SPRITE_COUNT] =
{
	28,		// ESC
	28,		// 1
	28,		// 2
	28,		// 3
	28,		// 4
	28,		// 5
	28,		// 6
	28,		// 7
	28,		// 8
	28,		// 9
	28,		// 0
	28,		// -
	28,		// =	
	46,		// DELETE
	48,		// TAB
	28,		// Q
	28,		// W
	28,		// E
	28,		// R
	28,		// T
	28,		// Y
	28,		// U
	28,		// I
	28,		// O
	28,		// P
	28,		// [
	28,		// ]
	28,		/* \ */
	56,		// CONTROL
	28,		// A
	28,		// S
	28,		// D
	28,		// F
	28,		// G
	28,		// H
	28,		// J
	28,		// K
	28,		// L
	28,		// ;
	28,		// '
	56,		// RETURN
	78,		// LEFT SHIFT
	28,		// Z
	28,		// X
	28,		// C
	28,		// V
	28,		// B
	28,		// N
	28,		// M
	28,		// ,
	28,		// .
	28,		/* / */
	78,		// RIGHT SHIFT
	28,		// CAPS LOCK
	28,		// `~
	28,		// OPEN APPLE
	206,	// SPACE
	28,		// CLOSED APPLE
	28,		// LEFT
	28,		// RIGHT
	28,		// DOWN
	28,		// UP
	102,	// Swap Drives
	102,	// Screenshot
	102,	// Quit ShamusWorld
	102,	// OSK Alpha
	102,	// Save State
	102		// Load State
};

struct OSKSprite
{
	int x;
	int y;
	int w;
	int h;
};

static OSKSprite g_OSKSprites[OSK_SPRITE_COUNT];
static bool g_OSKSpriteInfoBuilt = false;


static void BuildSpriteInfo()
{
	if (g_OSKSpriteInfoBuilt) {
		return;
	}

	int x = 1;

	for (int i = 0; i < OSK_SPRITE_COUNT; i++) {
		g_OSKSprites[i].x = x;
		g_OSKSprites[i].y = 1;
		g_OSKSprites[i].w = g_OSKSpriteWidths[i];
		g_OSKSprites[i].h = OSK_SPRITE_HEIGHT;

		x += g_OSKSpriteWidths[i] + 1;
	}

	g_OSKSpriteInfoBuilt = true;
}

static void ApplyOSKAlpha()
{
	if (!g_OSKSpriteSheet) {
		return;
	}

	if (!g_OSKAlphaSheet) {
		g_OSKAlphaSheet = SDL_ConvertSurface(g_OSKSpriteSheet, g_OSKSpriteSheet->format, SDL_SWSURFACE);

		if (!g_OSKAlphaSheet) {
			fprintf(stderr, "OSK: Couldn't create alpha surface: %s\n", SDL_GetError());
			return;
		}
	}

	SDL_LockSurface(g_OSKSpriteSheet);
	SDL_LockSurface(g_OSKAlphaSheet);

	const Uint8 globalAlpha = g_OSKAlphaValues[g_OSKAlphaMode];
	const SDL_PixelFormat *format = g_OSKSpriteSheet->format;
	const int pixelCount = g_OSKSpriteSheet->w * g_OSKSpriteSheet->h;

	Uint32 *src = (Uint32 *)g_OSKSpriteSheet->pixels;
	Uint32 *dst = (Uint32 *)g_OSKAlphaSheet->pixels;

	for (int i = 0; i < pixelCount; i++) {
		Uint32 pixel = src[i];
		Uint32 alpha = (pixel & format->Amask) >> format->Ashift;
		alpha = (alpha * globalAlpha) / 255;

		dst[i] = (pixel & ~format->Amask) |
			((alpha << format->Ashift) & format->Amask);
	}

	SDL_UnlockSurface(g_OSKAlphaSheet);
	SDL_UnlockSurface(g_OSKSpriteSheet);

	// Rebuild the renderer texture after changing the alpha level.
	if (g_OSKTexture) {
		SDL_DestroyTexture(g_OSKTexture);
		g_OSKTexture = NULL;
	}
}

static bool LoadOSKSpriteSheet()
{
	if (g_OSKSpriteSheet) {
		return true;
	}

	BuildSpriteInfo();
//	g_OSKSpriteSheet = IMG_Load(OSK_SPRITE_SHEET);
//	SDL_RWops *rw = SDL_RWFromConstMem((const char *)osk_png, sizeof(osk_png));
//	g_OSKSpriteSheet = rw ? IMG_Load_RW(rw, 1) : NULL;
	g_OSKSpriteSheet = OSK_LoadEmbeddedPNG();
	if (!g_OSKSpriteSheet) {
		fprintf(stderr, "OSK: Couldn't load embedded sprite sheet \n%s\n", SDL_GetError());
		 SDL_Event err_event;
		err_event.type = SDL_QUIT;
		SDL_PushEvent(&err_event);
		return false;
	}

	ApplyOSKAlpha();

	if (g_OSKSpriteSheet->w != 2789 || g_OSKSpriteSheet->h != 30) {
		fprintf(stderr, "OSK: Warning: sprite sheet is %dx%d, expected 2789x30\n",
						g_OSKSpriteSheet->w, g_OSKSpriteSheet->h);
	}

	return true;
}

static int CalculateRowWidth(int first, int last, int extraGapBefore)
{
	int width = 0;

	for (int i = first; i <= last; i++) {
		width += g_OSKSprites[g_keys[i].sprite].w;

		if (i != last)
			width += OSK_GAP;

		if (i + 1 == extraGapBefore)
			width += OSK_GAP;
	}

	return width;
}

static void LayoutRow(int first, int last, int y, int screenWidth, int extraGapBefore)
{
	int width = CalculateRowWidth(first, last, extraGapBefore);
	int x = (screenWidth - width) / 2;

	for (int i = first; i <= last; i++) {
		if (i == extraGapBefore)
			x += OSK_GAP;

		g_keys[i].x = x;
		g_keys[i].y = y;
		g_keys[i].w = g_OSKSprites[g_keys[i].sprite].w;
		g_keys[i].h = g_OSKSprites[g_keys[i].sprite].h;

		x += g_keys[i].w;

		if (i != last)
			x += OSK_GAP;
	}
}

// Lay out a row at a common width, distributing any extra spacing evenly.
static void LayoutRowToWidth(int first, int last, int y, int screenWidth,
														 int targetWidth, int specialGapBefore)
{
	const int keyCount = last - first + 1;
	const int gapCount = keyCount - 1;
	int artworkWidth = 0;

	for (int i = first; i <= last; i++) {
		artworkWidth += g_OSKSprites[g_keys[i].sprite].w;
	}

	const int baseWidth = artworkWidth + gapCount * OSK_GAP;
	const int extraWidth = targetWidth - baseWidth;
	const int ordinaryGapCount = gapCount - (specialGapBefore >= 0 ? 1 : 0);
	const int specialGap = specialGapBefore >= 0 ? extraWidth : 0;
	const int ordinaryExtra = (specialGapBefore < 0 && ordinaryGapCount > 0)
			? extraWidth / ordinaryGapCount : 0;
	const int remainder = (specialGapBefore < 0 && ordinaryGapCount > 0)
			? extraWidth % ordinaryGapCount : 0;
	int ordinaryIndex = 0;
	int x = (screenWidth - targetWidth) / 2;

	for (int i = first; i <= last; i++) {
		g_keys[i].x = x;
		g_keys[i].y = y;
		g_keys[i].w = g_OSKSprites[g_keys[i].sprite].w;
		g_keys[i].h = g_OSKSprites[g_keys[i].sprite].h;
		x += g_keys[i].w;

		if (i != last) {
			if (i + 1 == specialGapBefore) {
				x += OSK_GAP + specialGap;
			} else {
				x += OSK_GAP + ordinaryExtra + (ordinaryIndex < remainder ? 1 : 0);
				ordinaryIndex++;
			}
		}
	}
}

static void LayoutKeyboard(int screenWidth, int screenHeight)
{
	if (g_keyCount <= 0) {
		return;
	}

	/* All sprites are 28 pixels high */
	const int rowHeight = OSK_SPRITE_HEIGHT;

	const int totalHeight =
			rowHeight * 7 +
			OSK_ROW_GAP * 6;

	/* Calculation for keyboard and starting row */
	int y = (screenHeight - totalHeight) / 2 + OSK_Y_BIAS;

	/* Quit ShamusWorld */
	LayoutRow(64, 64, y, screenWidth, -1);
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

//	/* Swap Drives, Screenshot, Quit LinApple, OSK Alpha */
//	LayoutRow(62, 65, y, screenWidth, -1);

	/* Swap Drives, Save State, Load State, OSK Alpha */
	const int functionKeys[] = { 62, 66, 67, 65 };
	const int functionGap = 8;
	const int functionWidth = 4 * 102 + 3 * functionGap;
	int x = (screenWidth - functionWidth) / 2;
	for (int i = 0; i < 4; i++) {
		OSKKey &key = g_keys[functionKeys[i]];
		key.x = x;
		key.y = y;
		key.w = g_OSKSprites[key.sprite].w;
		key.h = g_OSKSprites[key.sprite].h;
		x += key.w + functionGap;
	}
	// Screenshot remains in the sprite table for posterity.
	// It is hidden and perhaps will be used if this feature
	// ever gets implemented into ShamusWorld.
	g_keys[63].x = g_keys[63].y = g_keys[63].w = g_keys[63].h = 0;
	g_keys[63].row = -1;
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

	const int keyboardWidth = 458;

	/* ESC ... DELETE */
	LayoutRowToWidth(0, 13, y, screenWidth, keyboardWidth, -1);
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

	/* TAB ... \ */
	LayoutRowToWidth(14, 27, y, screenWidth, keyboardWidth, -1);
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

	/* CONTROL ... RETURN */
	LayoutRowToWidth(28, 40, y, screenWidth, keyboardWidth, -1);
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

	/* LSHIFT ... RSHIFT */
	LayoutRowToWidth(41, 52, y, screenWidth, keyboardWidth, -1);
	y += rowHeight + OSK_ROW_GAP; // Spacing to set up next ROW

	/* CAPS ... UP (the Tilde/Open Apple gap aligns this row) */
	LayoutRowToWidth(53, 61, y, screenWidth, keyboardWidth, 55);
}

static bool OSK_AllowInput()
{
	Uint32 now = SDL_GetTicks();

	if ((now - g_OSKLastInputTime) < OSK_INPUT_DELAY) {
		return false;
	}

	g_OSKLastInputTime = now;
	return true;
}

/* Select OSK key under the mouse if hovered. */
static int OSK_KeyAtPosition(int x, int y)
{
	for (int i = 0; i < g_keyCount; i++) {
		const OSKKey &key = g_keys[i];

		if (key.row >= 0 && key.w > 0 && key.h > 0 &&
			x >= key.x && x < key.x + key.w &&
			y >= key.y && y < key.y + key.h) {
			return i;
		}
	}

	return -1;
}

/* Move selection to the nearest key in the requested direction. */
static void MoveHorizontal(int direction)
{
	if (g_keyCount <= 0) {
		return;
	}

	const int row = g_keys[g_selected].row;
	int best = -1;

	/* Function buttons are laid out in a different order than g_keys[]. */
	if (row == 1) {
		const int functionKeys[] = { 62, 66, 67, 65 };
		int position = -1;

		for (int i = 0; i < 4; i++) {
			if (functionKeys[i] == g_selected) {
				position = i;
				break;
			}
		}

		if (position >= 0) {
			position += direction;

			if (position < 0) {
				position = 3;
			}
			else if (position > 3) {
				position = 0;
			}

			g_selected = functionKeys[position];
			return;
		}
	}
  // End special treatment for ROW 1 Function buttons


	if (direction < 0) {
		for (int i = g_selected - 1; i >= 0; i--)
		{
			if (g_keys[i].row == row && row >= 0) {
				best = i;
				break;
			}
		}

		// Wrap to the rightmost key in this row.
		if (best < 0) {
			for (int i = g_keyCount - 1; i >= 0; i--) {
				if (g_keys[i].row == row && row >= 0) {
					best = i;
					break;
				}
			}
		}
	}
	else
	{
		for (int i = g_selected + 1; i < g_keyCount; i++)
		{
			if (g_keys[i].row == row && row >= 0) {
				best = i;
				break;
			}
		}

		// Wrap to the leftmost key in this row.
		if (best < 0) {
			for (int i = 0; i < g_keyCount; i++) {
				if (g_keys[i].row == row && row >= 0) {
					best = i;
					break;
				}
			}
		}
	}

	if (best >= 0) {
		g_selected = best;
	}
}

static void MoveVertical(int direction)
{
	if (g_keyCount <= 0) {
		return;
	}

	const int currentRow = g_keys[g_selected].row;
	int targetRow = currentRow + direction;

	if (targetRow < 0) {
		targetRow = 6;	// Wrap from the top row to the bottom.
	}
	else if (targetRow > 6) {
		targetRow = 0;	// Wrap from the bottom row to the top.
	}

	int currentCenter = g_keys[g_selected].x + g_keys[g_selected].w / 2;

	int best = -1;
	int bestDistance = 0x7fffffff;

	for (int i = 0; i < g_keyCount; i++)
	{
		if (g_keys[i].row != targetRow) {
			continue;
		}

		int candidateCenter = g_keys[i].x + g_keys[i].w / 2;
		int distance = candidateCenter - currentCenter;

		if (distance < 0) {
			distance = -distance;
		}

		if (distance < bestDistance) {
			bestDistance = distance;
			best = i;
		}
	}

	if (best >= 0) {
		g_selected = best;
	}
}

static void OSK_QueueKeyPress(SDL_Keycode key, SDL_Keymod modifiers)
{
	if (g_OSKPendingKeyUpCount >= sizeof(g_OSKPendingKeyUps) / sizeof(g_OSKPendingKeyUps[0])) {
		return;
	}

	SDL_Event event;
	memset(&event, 0, sizeof(event));
	event.type = SDL_KEYDOWN;
	event.key.type = SDL_KEYDOWN;
	event.key.state = SDL_PRESSED;
	event.key.windowID = g_OSKSyntheticWindowID;
	event.key.keysym.sym = key;
	event.key.keysym.scancode = SDL_GetScancodeFromKey(key);
	event.key.keysym.mod = modifiers;
	SDL_PushEvent(&event);

	event.type = SDL_KEYUP;
	event.key.type = SDL_KEYUP;
	event.key.state = SDL_RELEASED;
	g_OSKPendingKeyUps[g_OSKPendingKeyUpCount++] = event;
}

void OSK_EndFrame(void)
{
	for (unsigned int i = 0; i < g_OSKPendingKeyUpCount; i++) {
		SDL_PushEvent(&g_OSKPendingKeyUps[i]);
	}
	g_OSKPendingKeyUpCount = 0;
}

static void ActivateSelected()
{
	if (g_keyCount <= 0 || g_selected < 0 || g_selected >= g_keyCount) {
		return;
	}

	OSKKey &key = g_keys[g_selected];

	if (key.type == OSK_SHIFT) {
			g_bOSKShift = !g_bOSKShift;
			return;
	}
	
	if (key.type == OSK_CONTROL) {
			g_bOSKCtrl = !g_bOSKCtrl;
			return;
	}
	
	if (key.type == OSK_CAPS) {
		extern void Apple2ToggleCapsLock(void);
		Apple2ToggleCapsLock();
		g_bOSKCaps = !g_bOSKCaps;
		return;
	}

	if (key.type == OSK_FUNCTION) {

		if (key.label && !strcmp(key.label, "Swap Drives"))
		{
			OSK_Hide();
			OSK_QueueKeyPress(SDLK_F10, KMOD_NONE);
		}
		else if (key.label && !strcmp(key.label, "Quit ShamusWorld"))
		{
			SDL_Event event;
			memset(&event, 0, sizeof(event));
			event.type = SDL_QUIT;
			SDL_PushEvent(&event);
		}
		else if (key.label && !strcmp(key.label, "OSK Alpha"))
		{
			g_OSKAlphaMode++;

			if (g_OSKAlphaMode >= 3) {
				g_OSKAlphaMode = 0;
			}

			ApplyOSKAlpha();
		}
		else if (key.label && !strcmp(key.label, "Save State"))
		{
			OSK_Hide();
			RequestSaveApple2State();
		}
		else if (key.label && !strcmp(key.label, "Load State"))
		{
			OSK_Hide();
			RequestLoadApple2State();
		}

		return;
	}

	SDL_Keymod modifiers = KMOD_NONE;
	if (g_bOSKShift) modifiers = (SDL_Keymod)(modifiers | KMOD_SHIFT);
	if (g_bOSKCtrl) modifiers = (SDL_Keymod)(modifiers | KMOD_CTRL);

	if (key.type == OSK_APPLE) {

		if (key.label && !strcmp(key.label, "OPEN"))
		{
			//OSK_QueueKeyPress(SDLK_LALT, KMOD_NONE);
			Apple2OSKPressButton(0);
		}
		else if (key.label && !strcmp(key.label, "CLOSED"))
		{
			//OSK_QueueKeyPress(SDLK_RALT, KMOD_NONE);
			Apple2OSKPressButton(1);
		}

		return;
	}

	if (key.key != 0) {
		OSK_QueueKeyPress((SDL_Keycode)key.key, modifiers);
	}

	/* Shift and Control behave like modifiers for one subsequent ordinary key. */
	g_bOSKShift = false;
	g_bOSKCtrl = false;
}

bool OSK_IsVisible()
{
		return g_bOSKVisible;
}

void OSK_Hide(void)
{
	g_bOSKVisible = false;
//	OSK_CloseJoystick();
}

void OSK_Show()
{
		BuildKeyboard();
		LoadOSKSpriteSheet();
		//LayoutKeyboard(VIRTUAL_SCREEN_WIDTH, VIRTUAL_SCREEN_HEIGHT);

		g_bOSKVisible = true;

		if (!g_OSKSelectionInitialized) {
			g_selected = 0;
			g_OSKSelectionInitialized = true;
		}
 
		extern bool Apple2CapsLockIsOn(void);
		g_bOSKCaps = Apple2CapsLockIsOn();

		g_bOSKShift = false;
		g_bOSKCtrl = false;

		g_OSKLastInputTime = SDL_GetTicks() - OSK_INPUT_DELAY;
}

void OSK_Toggle()
{
	if (g_bOSKVisible) {
		OSK_Hide();
	} else {
		OSK_Show();
	}
}

bool OSK_HandleEvent(SDL_Event *event)
{
	if (!event) {
		return false;
	}

	/* Synthetic key events */
	if ((event->type == SDL_KEYDOWN || event->type == SDL_KEYUP) &&
			event->key.windowID == g_OSKSyntheticWindowID)
	{
		return false;
	}

	/* Consume the mapped Escape down/up pair after Select closes the OSK. */
	if (g_OSKEscapeSuppressState != 0) {
		Uint32 now = SDL_GetTicks();
		if ((Uint32)(now - g_OSKEscapeSuppressTime) > OSK_ESCAPE_SUPPRESS_WINDOW) {
			g_OSKEscapeSuppressState = 0;
		} else if (g_OSKEscapeSuppressState == 1 && event->type == SDL_KEYDOWN &&
				event->key.keysym.sym == SDLK_ESCAPE) {
			g_OSKEscapeSuppressState = 2;
			g_OSKEscapeSuppressTime = now;
			return true;
		} else if (g_OSKEscapeSuppressState == 2 && event->type == SDL_KEYUP &&
				event->key.keysym.sym == SDLK_ESCAPE) {
			g_OSKEscapeSuppressState = 0;
			return true;
		}
	}

	// Ctrl+Shift+K toggles the OSK.
	// The OSK can be controlled by the Numeric Keypad if no controllers are detected.
	if (event->type == SDL_KEYDOWN
		&& (event->key.keysym.mod & KMOD_CTRL)
		&& (event->key.keysym.mod & KMOD_SHIFT)
		&& event->key.keysym.sym == SDLK_k)
	{
		if (!event->key.repeat) {
			OSK_Toggle();
		}
		return true;
	}

	if (!g_bOSKVisible) {
		if (GameControllerIsEnabled() && event->type == SDL_CONTROLLERBUTTONDOWN && event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
		{
			if (OSK_ToggleAllowed(2)) {
				OSK_Show();
			}
			return true;
		}

		return false;
	}

	switch (event->type)
	{
		case SDL_KEYDOWN:
		{
			const SDL_Keycode sym = event->key.keysym.sym;

			/* Physical Escape closes the OSK. */
			if (sym == SDLK_ESCAPE) {
				if (!event->key.repeat && OSK_ToggleAllowed(1)) {
					OSK_Hide();
				}
				return true;
			}

			/* Use the numeric keypad as a fallback when no controller is attached. */
			if (!GameControllerHasAttachedController()) {
				switch (event->key.keysym.sym)
				{
					case SDLK_KP_8:
						if (OSK_AllowInput()) {
							MoveVertical(-1);
						}
						return true;
					case SDLK_KP_2:
						if (OSK_AllowInput()) {
							MoveVertical(1);
						}
						return true;
					case SDLK_KP_4:
						if (OSK_AllowInput()) {
							MoveHorizontal(-1);
						}
						return true;
					case SDLK_KP_6:
						if (OSK_AllowInput()) {
							MoveHorizontal(1);
						}
						return true;
					case SDLK_KP_0:
					case SDLK_KP_PERIOD:
					case SDLK_KP_ENTER:
						if (OSK_AllowInput()) {
							ActivateSelected();
						}
						return true;
					default:
						break;
				}
			}

//			return false;
			// Don't let physical keyboard input reach the emulated Apple II while the OSK is visible.
			return true;
		}

		case SDL_KEYUP:
/*
		{
			// Consume matching keypad releases while keyboard fallback is active.
			if (!GameControllerHasAttachedController()) {
				switch (event->key.keysym.sym)
				{
					case SDLK_KP_8:
					case SDLK_KP_2:
					case SDLK_KP_4:
					case SDLK_KP_6:
					case SDLK_KP_0:
					case SDLK_KP_PERIOD:
					case SDLK_KP_ENTER:
						return true;
					default:
						break;
				}
			}
			return false;
		}
*/
			// Consume all physical key releases while the OSK is visible.
			return true;


		// Mouse control
		case SDL_MOUSEMOTION:
		{
			const int key = OSK_KeyAtPosition(event->motion.x, event->motion.y);
			if (key >= 0) {
				g_selected = key;
			}
			return true;
		}

		case SDL_MOUSEBUTTONDOWN:
		{
			if (event->button.button == SDL_BUTTON_LEFT) {
				const int key = OSK_KeyAtPosition(event->button.x, event->button.y);
				if (key >= 0) {
					g_selected = key;
					if (OSK_AllowInput()) {
						ActivateSelected();
					}
				}
			}
			return true;
		}

		case SDL_MOUSEBUTTONUP:
			return true;


		// Controller(s)
		case SDL_CONTROLLERBUTTONDOWN:
		{
			if (!GameControllerIsEnabled()) {
				return false;
			}

			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
			{
				if (OSK_ToggleAllowed(2)) {
					g_OSKEscapeSuppressState = 1;
					g_OSKEscapeSuppressTime = SDL_GetTicks();
					OSK_Hide();
				}
				return true;
			}
			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_A ||
					event->cbutton.button == SDL_CONTROLLER_BUTTON_B ||
					event->cbutton.button == SDL_CONTROLLER_BUTTON_X ||
					event->cbutton.button == SDL_CONTROLLER_BUTTON_Y ||
					event->cbutton.button == SDL_CONTROLLER_BUTTON_START)
			{
				if (OSK_AllowInput()) {
					ActivateSelected();
				}
				return true;
			}

			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP) {
				if (OSK_AllowInput()) {
					MoveVertical(-1);
				}
				return true;
			}
			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
				if (OSK_AllowInput()) {
					MoveVertical(1);
				}
				return true;
			}
			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
				if (OSK_AllowInput()) {
					MoveHorizontal(-1);
				}
				return true;
			}
			if (event->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
				if (OSK_AllowInput()) {
					MoveHorizontal(1);
				}
				return true;
			}

			return true;
		}

		case SDL_CONTROLLERBUTTONUP:
			//return true;
			return GameControllerIsEnabled();

		case SDL_CONTROLLERAXISMOTION:
		{
			if (!GameControllerIsEnabled()) {
				return false;
			}

				Sint16 value = event->caxis.value;
				int axis = event->caxis.axis;

				if (axis == SDL_CONTROLLER_AXIS_LEFTX)			{
				if (value < -16000)
				{
					if (OSK_AllowInput()) {
						MoveHorizontal(-1);
					}
				}
				else if (value > 16000)
				{
					if (OSK_AllowInput()) {
						MoveHorizontal(1);
					}
				}
			}
			else if (axis == SDL_CONTROLLER_AXIS_LEFTY)
			{
				if (value < -16000)
				{
					if (OSK_AllowInput()) {
						MoveVertical(-1);
					}
				}
				else if (value > 16000)
				{
					if (OSK_AllowInput()) {
						MoveVertical(1);
					}
				}
			}

			return true;
		}

		default:
			return false;
	}
}

void OSK_Draw(SDL_Renderer *renderer)
{
	if (!g_bOSKVisible || !renderer) {
		return;
	}

	BuildKeyboard();

	if (!LoadOSKSpriteSheet()) {
		return;
	}

	extern bool Apple2CapsLockIsOn(void);
	g_bOSKCaps = Apple2CapsLockIsOn();
	LayoutKeyboard(VIRTUAL_SCREEN_WIDTH, VIRTUAL_SCREEN_HEIGHT);

	if (!g_OSKTexture) {
		g_OSKTexture = SDL_CreateTextureFromSurface(renderer, g_OSKAlphaSheet);
		if (!g_OSKTexture) {
			fprintf(stderr, "OSK: Could not create texture: %s\n", SDL_GetError());
			return;
		}
		SDL_SetTextureBlendMode(g_OSKTexture, SDL_BLENDMODE_BLEND);
	}

	for (int i = 0; i < g_keyCount; i++) {
		const OSKKey &key = g_keys[i];

		if (key.row < 0 || key.w <= 0 || key.h <= 0 || key.sprite < 0 || key.sprite >= OSK_SPRITE_COUNT) {
			continue;
		}

		SDL_Rect src;
			src.x = g_OSKSprites[key.sprite].x;
			src.y = g_OSKSprites[key.sprite].y;
			src.w = g_OSKSprites[key.sprite].w;
			src.h = g_OSKSprites[key.sprite].h;

		SDL_Rect dst;
			dst.w = key.w;
			dst.h = key.h;
			dst.x = key.x;
			dst.y = key.y;

		SDL_RenderCopy(renderer, g_OSKTexture, &src, &dst);
	}

  Uint8 oldRed, oldGreen, oldBlue, oldAlpha;
  SDL_GetRenderDrawColor(renderer, &oldRed, &oldGreen, &oldBlue, &oldAlpha);

	if (g_selected >= 0 && g_selected < g_keyCount && g_keys[g_selected].row >= 0) {
		const OSKKey &key = g_keys[g_selected];

		SDL_Rect outline = { key.x, key.y, key.w, key.h };
			SDL_SetRenderDrawColor(renderer, 240, 240, 240, 255);
			SDL_RenderDrawRect(renderer, &outline);
		outline.x++; outline.y++; outline.w -= 2; outline.h -= 2;
			SDL_RenderDrawRect(renderer, &outline);
	}
	
	for (int i = 0; i < g_keyCount; i++) {
		const OSKKey &key = g_keys[i];

		if (key.row < 0 ||
			!((key.type == OSK_SHIFT && g_bOSKShift) ||
				(key.type == OSK_CONTROL && g_bOSKCtrl) ||
				(key.type == OSK_CAPS && g_bOSKCaps)))
		{
			continue;
		}

		SDL_Rect outline = { key.x, key.y, key.w, key.h };
			SDL_SetRenderDrawColor(renderer, 80, 160, 255, 255);
			SDL_RenderDrawRect(renderer, &outline);
		outline.x++; outline.y++; outline.w -= 2; outline.h -= 2;
			SDL_RenderDrawRect(renderer, &outline);
	}

  /* Don't leave the renderer's clear color changed for the next frame. */
  SDL_SetRenderDrawColor(renderer, oldRed, oldGreen, oldBlue, oldAlpha);
}

void OSK_Cleanup() {
	if (g_OSKTexture) {
		SDL_DestroyTexture(g_OSKTexture);
	}
	g_OSKTexture = NULL;

	if (g_OSKSpriteSheet) {
		SDL_FreeSurface(g_OSKSpriteSheet);
	}
	g_OSKSpriteSheet = NULL;

	if (g_OSKAlphaSheet) {
		SDL_FreeSurface(g_OSKAlphaSheet);
	}
	g_OSKAlphaSheet = NULL;
}