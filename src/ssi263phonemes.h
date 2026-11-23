//
// SSI-263 phoneme samples
//

#ifndef __SSI263PHONEMES_H__
#define __SSI263PHONEMES_H__

#include <stdint.h>

#define SSI263_NUM_PHONEME_SAMPLES 62
#define SSI263_PHONEME_DATA_SIZE 156566
#define SSI263_SAMPLE_RATE 22050

struct SSI263PhonemeInfo
{
	uint32_t offset;	// Offset into ssi263PhonemeData (in samples)
	uint32_t length;	// Length of the phoneme (in samples)
};

extern const SSI263PhonemeInfo ssi263PhonemeInfo[SSI263_NUM_PHONEME_SAMPLES];
extern const int16_t ssi263PhonemeData[SSI263_PHONEME_DATA_SIZE];

#endif	// __SSI263PHONEMES_H__
