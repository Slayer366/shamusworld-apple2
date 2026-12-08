//
// Mockingboard speech support: SSI-263 and SC-01 (Votrax)
//
// See ssi263.h for the overview.
//

#include "ssi263.h"

#include <string.h>
#include "log.h"
#include "mockingboard.h"
#include "ssi263phonemes.h"
#include "sound.h"
#include "settings.h"


// SSI-263 registers
#define SSI_DURPHON		0x00
#define SSI_INFLECT		0x01
#define SSI_RATEINF		0x02
#define SSI_CTTRAMP		0x03
#define SSI_FILFREQ		0x04

#define PHONEME_MASK	0x3F
#define DURATION_MASK	0xC0
#define CONTROL_BIT		0x80

// Length of a pause (SSI-263 phoneme $00).  The real chip's pause lasts as
// long as any other phoneme; this is a tuning knob that keeps speech from
// dragging between words (in 22050 Hz samples).
#define PAUSE_SAMPLES	400

SpeechChip speech[SPEECH_MAX_BOARDS];

static bool speechEnabled = true;
static float speechGain = 1.0f;

// Maps the SC-01's 64 phonemes to the closest SSI-263 phonemes
static const uint8_t votrax2SSI263[64] =
{
	0x02,	// 00: EH3 jackEt -> E1 bEnt
	0x0A,	// 01: EH2 Enlist -> EH nEst
	0x0B,	// 02: EH1 hEAvy -> EH1 bElt
	0x00,	// 03: PA0 no sound -> PA
	0x28,	// 04: DT buTTer -> T Tart
	0x08,	// 05: A2 mAde -> A mAde
	0x08,	// 06: A1 mAde -> A mAde
	0x2F,	// 07: ZH aZure -> Z Zero
	0x0E,	// 08: AH2 hOnest -> AH gOt
	0x07,	// 09: I3 inhibIt -> I sIx
	0x07,	// 0A: I2 Inhibit -> I sIx
	0x07,	// 0B: I1 inhIbit -> I sIx
	0x37,	// 0C: M Mat -> More
	0x38,	// 0D: N suN -> N NiNe
	0x24,	// 0E: B Bag -> B Bag
	0x33,	// 0F: V Van -> V Very

	0x32,	// 10: CH* CHip -> SCH SHip (!)
	0x32,	// 11: SH SHop ->  SCH SHip
	0x2F,	// 12: Z Zoo -> Z Zero
	0x10,	// 13: AW1 lAWful -> AW Office
	0x39,	// 14: NG thiNG -> NG raNG
	0x0F,	// 15: AH1 fAther -> AH1 fAther
	0x13,	// 16: OO1 lOOking -> OO lOOk
	0x13,	// 17: OO bOOK -> OO lOOk
	0x20,	// 18: L Land -> L Lift
	0x29,	// 19: K triCK -> Kit
	0x25,	// 1A: J* juDGe -> D paiD (!)
	0x2C,	// 1B: H Hello -> HF Heart
	0x26,	// 1C: G Get -> KV taG
	0x34,	// 1D: F Fast -> F Four
	0x25,	// 1E: D paiD -> D paiD
	0x30,	// 1F: S paSS -> S Same

	0x08,	// 20: A dAY -> A mAde
	0x09,	// 21: AY dAY -> AI cAre
	0x03,	// 22: Y1 Yard -> YI Year
	0x1B,	// 23: UH3 missIOn -> UH3 nUt
	0x0E,	// 24: AH mOp -> AH gOt
	0x27,	// 25: P Past -> P Pen
	0x11,	// 26: O cOld -> O stOre
	0x07,	// 27: I pIn -> I sIx
	0x16,	// 28: U mOve -> U tUne
	0x05,	// 29: Y anY -> AY plEAse
	0x28,	// 2A: T Tap -> T Tart
	0x1D,	// 2B: R Red -> R Roof
	0x01,	// 2C: E mEEt -> E mEEt
	0x23,	// 2D: W Win -> W Water
	0x0C,	// 2E: AE dAd -> AE dAd
	0x0D,	// 2F: AE1 After -> AE1 After

	0x10,	// 30: AW2 sAlty -> AW Office
	0x1A,	// 31: UH2 About -> UH2 whAt
	0x19,	// 32: UH1 Uncle -> UH1 lOve
	0x18,	// 33: UH cUp -> UH wOnder
	0x11,	// 34: O2 fOr -> O stOre
	0x11,	// 35: O1 abOArd -> O stOre
	0x14,	// 36: IU yOU -> IU yOU
	0x14,	// 37: U1 yOU -> IU yOU
	0x35,	// 38: THV THe -> THV THere
	0x36,	// 39: TH THin -> TH wiTH
	0x1C,	// 3A: ER bIrd -> ER bIrd
	0x0A,	// 3B: EH gEt -> EH nEst
	0x01,	// 3C: E1 bE -> E mEEt
	0x10,	// 3D: AW cAll -> AW Office
	0x00,	// 3E: PA1 no sound -> PA
	0x00,	// 3F: STOP no sound -> PA
};


void SpeechReset(void)
{
	memset(speech, 0, sizeof(speech));

	for (int board = 0; board < SPEECH_MAX_BOARDS; board++) {
		speech[board].owner = 1;
	}
}


void SpeechSetEnabled(bool enabled)
{
	speechEnabled = enabled;

	if (!enabled)
	{
		for (int board = 0; board < SPEECH_MAX_BOARDS; board++) {
			speech[board].active = false;
		}
	}
}


void SpeechSetVolume(int percent)
{
	if (percent < 0) {
		percent = 0;
	} else if (percent > MAX_SPEECH_VOLUME) {
		percent = MAX_SPEECH_VOLUME;
	}

	speechGain = (float)percent / 100.0f;
}


bool SpeechIsActive(void)
{
	for (int board = 0; board < SPEECH_MAX_BOARDS; board++)
	{
		if (speech[board].active) {
			return true;
		}
	}

	return false;
}


//
// Start playing a phoneme (using the SSI-263 numbering)
//
static void StartPhoneme(int board, uint8_t phoneme, bool fromSC01)
{
	SpeechChip & speech = ::speech[board];
	phoneme &= PHONEME_MASK;

	speech.active = true;
	speech.fromSC01 = fromSC01;
	speech.position = 0.0;

	if (phoneme == 0)
	{
		speech.silent = true;
		speech.offset = 0;
		speech.length = PAUSE_SAMPLES;
		return;
	}

	// Phonemes $01 and $02 share the same sample (there isn't one for $01),
	// and the rest are offset by two.
	unsigned index = (phoneme == 1 ? 0 : phoneme - 2);

	speech.silent = false;
	speech.offset = ssi263PhonemeInfo[index].offset;
	speech.length = ssi263PhonemeInfo[index].length;
}


//
// A phoneme finished playing: raise the "ready for more" signal
//
static void FinishPhoneme(int board)
{
	SpeechChip & speech = ::speech[board];
	V6522VIA & via = mb[board].via[speech.owner];

	speech.active = false;

	if (!speech.fromSC01)
	{
		// The SSI-263's A/!R goes to CA1 and only does anything if the chip
		// is in one of its IRQ modes and the 6522 is set up for it.
		if (((speech.mode & DURATION_MASK) != 0) && (via.pcr == 0x0C))
		{
			via.SetFlag(VIA_IRQ_CA1);
			speech.mode |= 1;			// D7 reads back as set
		}
	}
	else
	{
		// The SC-01's A/!R goes to CB1: it goes high when the phoneme is done
		if (via.pcr == 0xB0)
			via.SetFlag(VIA_IRQ_CB1);
	}
}


uint8_t SSI263Read(int board, uint8_t /*reg*/)
{
	if (!speechEnabled)
		return 0;

	// Regardless of register, just return A/!R in bit 7
//	return (speech.mode & 1) << 7;
	return (speech[board].mode & 1) << 7;
}


void SSI263Write(int board, uint8_t reg, uint8_t value)
{
	if (!speechEnabled) {
		return;
	}

	SpeechChip & speech = ::speech[board];
	V6522VIA & via = mb[board].via[1];

	switch (reg & 0x07)
	{
	case SSI_DURPHON:
		// A write to DURPHON clears the interrupt and starts the phoneme
		// (whether or not the CONTROL bit is set)
		via.ClearFlag(VIA_IRQ_CA1);
		speech.mode &= ~1;
		speech.durPhon = value;
		speech.owner = 1;
		StartPhoneme(board, value, false);
		break;

	case SSI_INFLECT:
		speech.inflection = value;
		break;

	case SSI_RATEINF:
		speech.rateInf = value;
		break;

	case SSI_CTTRAMP:
		// CONTROL going from high to low latches the mode (the top two bits
		// of the duration/phoneme register)
		if ((speech.ctrlArtAmp & CONTROL_BIT) && !(value & CONTROL_BIT))
			speech.mode = speech.durPhon & DURATION_MASK;

		speech.ctrlArtAmp = value;
		break;

	case SSI_FILFREQ:
		speech.filtFreq = value;
		break;

	default:
		break;
	}
}


//
// The SC-01 is fed through port B of the second 6522: a six bit phoneme (and
// two bits of inflection, which we ignore).
//
void SC01Write(int board, uint8_t chip, uint8_t value)
{
	if (!speechEnabled) {
		return;
	}

	// !A/R: acknowledge receipt of phoneme data (the signal goes low)
//	mb[0].via[chip].ClearFlag(VIA_IRQ_CB1);
//	speech.owner = chip;

//	StartPhoneme(votrax2SSI263[value & PHONEME_MASK], true);
	mb[board].via[chip].ClearFlag(VIA_IRQ_CB1);
	speech[board].owner = chip;

	StartPhoneme(board, votrax2SSI263[value & PHONEME_MASK], true);
}


//
// Called with the number of CPU cycles that just went by
//
void SpeechRun(uint16_t cycles)
{
/*
	if (!speech.active) {
		return;
	}

	speech.position += (double)cycles * ((double)SSI263_SAMPLE_RATE / APPLE2_CPU_CLOCK_HZ);

	if (speech.position >= (double)speech.length) {
		FinishPhoneme();
	}
*/
	for (int board = 0; board < SPEECH_MAX_BOARDS; board++)
	{
		SpeechChip & chip = speech[board];

		if (!chip.active) {
			continue;
		}

		chip.position += (double)cycles * ((double)SSI263_SAMPLE_RATE / APPLE2_CPU_CLOCK_HZ);

		if (chip.position >= (double)chip.length) {
			FinishPhoneme(board);
		}
	}
}


//
// Get the current speech output sample (signed, in host output range).
// The 22050 Hz recording is linearly interpolated up to the host rate.
// Both boards' speech chips are mixed together.
//
int32_t SpeechGetSample(void)
{
/*
	if (!speech.active || speech.silent) {
		return 0;
	}

	uint32_t index = (uint32_t)speech.position;

	if (index >= speech.length) {
		return 0;
	}

	float fraction = (float)(speech.position - (double)index);
	float s0 = (float)ssi263PhonemeData[speech.offset + index];
	float s1 = (index + 1 < speech.length ? (float)ssi263PhonemeData[speech.offset + index + 1] : 0.0f);

	return (int32_t)((s0 + ((s1 - s0) * fraction)) * speechGain);
*/
	float total = 0.0f;

	for (int board = 0; board < SPEECH_MAX_BOARDS; board++)
	{
		const SpeechChip & chip = speech[board];

		if (!chip.active || chip.silent) {
			continue;
		}

		uint32_t index = (uint32_t)chip.position;

		if (index >= chip.length) {
			continue;
		}

		float fraction = (float)(chip.position - (double)index);
		float s0 = (float)ssi263PhonemeData[chip.offset + index];
		float s1 = (index + 1 < chip.length ? (float)ssi263PhonemeData[chip.offset + index + 1] : 0.0f);

		total += s0 + ((s1 - s0) * fraction);
	}

	return (int32_t)(total * speechGain);
}
