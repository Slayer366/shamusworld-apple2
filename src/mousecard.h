//
// Apple Mouse Interface Card support
//
// The card is emulated at the firmware interface level: the 256 byte firmware
// page at $Cn00 carries the standard identification bytes and the standard
// entry point table (SETMOUSE, SERVEMOUSE, READMOUSE, CLEARMOUSE, POSMOUSE,
// CLAMPMOUSE, HOMEMOUSE, INITMOUSE, TIMEDATEMOUSE), and each entry point is a
// tiny 65C02 stub that pokes the card's I/O space ($C0n0-$C0nF) so that the
// emulator can do the work.  Software only ever sees the documented firmware
// interface (the screen holes, the entry points, the signature bytes), which is
// all that well behaved Apple II mouse software uses.  The $Cn00 entry point also
// provides the card's BASIC interface (PR#n/IN#n), which is how, for example,
// MousePaint's startup program talks to the card.
//

#ifndef __MOUSECARD_H__
#define __MOUSECARD_H__

#include <stdint.h>
#include <stdio.h>

// Mouse Card occupies slot 4
#define MOUSECARD_SLOT		4

// Width (in logical pixels) of the strip along the right edge of the window that
// is reserved for summoning the GUI sidebar while the Apple software is using
// the mouse.  The Apple pointer reaches its full range just short of it.
#define MOUSE_EDGE_MARGIN			4

// Called from the CPU thread
void InstallMouseCard(void);
bool MouseCardInstalled(void);
void MouseCardReset(void);				// Power on/RESET
void MouseCardVBlank(void);				// Start of vertical blanking (once per frame)
bool MouseCardIRQActive(void);			// Is the card asking for an interrupt?
void MouseCardSaveState(FILE *);
void MouseCardLoadState(FILE *);

// Safe to call from any thread
bool MouseCardIsActive(void);			// Installed *and* the software has turned the mouse on

// Called from the main (event) thread.  The position is in host "logical window"
// coordinates; (maxX, maxY) is the largest coordinate that still counts as
// being inside the usable part of the Apple screen.
void MouseCardHostMove(int x, int y, int maxX, int maxY);
void MouseCardHostButton(bool down);

// For software that uses the mouse as a relative device (it asks for a huge clamp
// window), the host mouse should be captured and its movement passed along as it
// happens, in the same units as MouseCardHostMove's coordinates.
bool MouseCardWantsRelative(void);
void MouseCardHostRelative(int dx, int dy);

#endif	// __MOUSECARD_H__
