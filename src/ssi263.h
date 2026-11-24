//
// Mockingboard speech support: SSI-263 and SC-01 (Votrax)
//
// The SSI-263 (Sound/Speech I, Mockingboard C and later) is a memory mapped
// phoneme synthesizer.  The SC-01 (the original Mockingboard Speech I)
// hangs off the second 6522's port B instead.  Neither is emulated at the
// analog level; like AppleWin, we play back recordings of the SSI-263's 62
// phonemes.  SC-01 phonemes are mapped to the closest SSI-263 phoneme.
//
// The phoneme *timing* (and so the "phoneme finished" interrupt that the
// speech drivers are paced by) is derived from emulated CPU cycles, never
// from the host audio clock, so speech stays in step with the program even
// when the host audio buffer is starved or the emulator runs in turbo mode.
//

#ifndef __SSI263_H__
#define __SSI263_H__

#include <stdint.h>

// Speech chip state (plain old data, so it can go into save states)
struct SpeechChip
{
	// SSI-263 registers
	uint8_t durPhon;		// Duration/Phoneme
	uint8_t inflection;		// Inflection (I10-I3)
	uint8_t rateInf;		// Rate/Inflection
	uint8_t ctrlArtAmp;		// Control/Articulation/Amplitude
	uint8_t filtFreq;		// Filter frequency
	uint8_t mode;			// Latched duration/mode bits (7-6), D7 status in bit 0

	// Phoneme playback
	bool active;			// A phoneme is currently "playing"
	bool silent;			// ...and it's a pause
	bool fromSC01;			// ...and it was started by the SC-01 interface
	uint8_t owner;			// Which 6522 (0 or 1) gets the "phoneme finished" flag
	uint32_t offset;		// Start of the phoneme's data
	uint32_t length;		// Length of the phoneme (in 22050 Hz samples)
	double position;		// Current position in the phoneme
};

// One speech chip set per Mockingboard (slot 4 = board 0, slot 5 = board 1)
#define SPEECH_MAX_BOARDS 2
extern SpeechChip speech[SPEECH_MAX_BOARDS];

// Exported functions
void SpeechReset(void);
void SpeechSetEnabled(bool enabled);
void SpeechSetVolume(int percent);
bool SpeechIsActive(void);

uint8_t SSI263Read(int board, uint8_t reg);
void SSI263Write(int board, uint8_t reg, uint8_t value);
void SC01Write(int board, uint8_t chip, uint8_t value);

void SpeechRun(uint16_t cycles);
int32_t SpeechGetSample(void);

#endif	// __SSI263_H__
