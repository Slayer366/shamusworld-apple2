//
// Sound Interface
//
// by James Hammons
// (C) 2005-2018 Underground Software
//
// JLH = James Hammons <jlhamm@acm.org>
//
// WHO  WHEN        WHAT
// ---  ----------  -----------------------------------------------------------
// JLH  12/02/2005  Fixed a problem with sound callback thread signaling the
//                  main thread
// JLH  12/03/2005  Fixed sound callback dropping samples when the sample
//                  buffer is shorter than the callback sample buffer
//

// STILL TO DO:
//
// - Figure out why it's losing samples (Bard's Tale) [DONE]
// - Figure out why it's playing too fast [DONE]
//

#include "sound.h"
#include "apple2.h"

#include <string.h>			// For memset, memcpy
#include <math.h>			// For tanh
#include <SDL2/SDL.h>
#include "log.h"
#include "mockingboard.h"
#include "ssi263.h"
#include "settings.h"


// Useful defines

//#define DEBUG

#define SAMPLES_PER_FRAME	(SAMPLE_RATE / APPLE2_FRAME_RATE)
#define CYCLES_PER_SAMPLE	(APPLE2_CPU_CLOCK_HZ / SAMPLE_RATE)
// 32K ought to be enough for anybody
#define SOUND_BUFFER_SIZE	(32768)

// Global variables


// Local variables

static SDL_AudioSpec desired, obtained;
static SDL_AudioDeviceID device;
static bool soundInitialized = false;
static bool speakerState = false;
// The queue holds stereo frames (the Mockingboard has a left and a right AY)
struct SoundFrame
{
	int16_t left, right;
};

static SoundFrame soundBuffer[SOUND_BUFFER_SIZE];
static uint32_t soundBufferRead;
static uint32_t soundBufferWrite;
static uint32_t soundBufferPos;
static uint8_t ampPtr = 12;						// Start with -2047 - +2047
static uint16_t sample;

// One pole high pass (about 4 Hz) that removes DC.  The AY's output is all
// positive going and the speaker only ever sits at one of two levels; neither
// DC offset belongs in the output, and left in they'd eat headroom.
struct DCBlocker
{
	double prevIn, prevOut;
	bool primed;

	DCBlocker(): prevIn(0.0), prevOut(0.0), primed(false) {}

	double Run(double in)
	{
		// Start from the first sample we see so there's no thump at startup
		if (!primed)
		{
			prevIn = in;
			primed = true;
		}

		double out = in - prevIn + (0.9995 * prevOut);
		prevIn = in;
		prevOut = out;
		return out;
	}
};

static DCBlocker dcMBLeft, dcMBRight, dcSpeaker;
static int16_t lastFrameL = 0, lastFrameR = 0;

// The Mockingboard's left AY goes to the left channel and its right AY to the
// right channel.  A little less than unity keeps loud passages out of the
// limiter.
static const double MB_STEREO_GAIN = 1.1;

// The emulated machine produces samples from its CPU clock, while the host
// audio device consumes them using its own clock. A small adaptive resampler
// keeps the source queue near a short target latency without changing emulated
// CPU timing. resampleStep is source samples consumed per output sample.
static double resamplePhase = 0.0;
static double resampleIntegral = 0.0;
static double resampleStep = 1.0;
static const double AUDIO_QUEUE_TARGET = 2048.0;
static const double RESAMPLE_KP = 0.0000005;
static const double RESAMPLE_KI = 0.00000002;
static const double RESAMPLE_MAX_CORRECTION = 0.005;

static int16_t amplitude[17] = { 0, 1, 2, 3, 7, 15, 31, 63, 127, 255,
	511, 1023, 2047, 4095, 8191, 16383, 32767 };

// Private function prototypes

static void SDLSoundCallback(void * userdata, Uint8 * buffer, int length);


/*
N.B: We can convert this from the current callback model to a push model by using SDL_QueueAudio(SDL_AudioDeviceID id, const void * data, Uint32 len) where id is the audio device ID, data is a pointer to the sound buffer, and len is the size of the buffer in *bytes* (not samples!).  To use this method, we need to set up things as usual but instead of putting the callback function pointer in desired.callback, we put a NULL there.  The downside is that we can't tell if the buffer is being starved or not, which is why we haven't kicked it to the curb just yet--we want to know why we're still getting buffer starvation even if it's not as frequent as it used to be.  :-/
You can get the size of the audio already queued with SDL_GetQueuedAudioSize(SDL_AudioDeviceID id), which will return the size of the buffer in bytes (again, *not* samples!).
*/
//
// Initialize the SDL sound system
//
void SoundInit(void)
{
	SDL_zero(desired);
	desired.freq = SAMPLE_RATE;		// SDL will do conversion on the fly, if it can't get the exact rate. Nice!
	desired.format = AUDIO_S16SYS;	// This uses the native endian (for portability)...
	desired.channels = 2;
	desired.samples = 512;			// Let's try a 1/2K buffer
	desired.callback = SDLSoundCallback;

	device = SDL_OpenAudioDevice(NULL, 0, &desired, &obtained, 0);

	if (device == 0)
	{
		WriteLog("Sound: Failed to initialize SDL sound.\n");
		WriteLog("SDL sez: %s\n", SDL_GetError());
		return;
	}

	SDL_PauseAudioDevice(device, 1);
	soundBufferRead = 0;
	soundBufferWrite = 0;
	soundBufferPos = 0;
	resamplePhase = 0.0;
	resampleIntegral = 0.0;
	resampleStep = 1.0;
	sample = 0;
	dcMBLeft = dcMBRight = dcSpeaker = DCBlocker();
	lastFrameL = lastFrameR = 0;

	SDL_PauseAudioDevice(device, 0);// Start playback!
	soundInitialized = true;
	WriteLog("Sound: Successfully initialized.\n");
	WriteLog("Sound: requested %d Hz, format 0x%04X, %u channel(s), %u samples; obtained %d Hz, format 0x%04X, %u channel(s), %u samples.\n",
		desired.freq, desired.format, desired.channels, desired.samples,
		obtained.freq, obtained.format, obtained.channels, obtained.samples);
}


//
// Close down the SDL sound subsystem
//
void SoundDone(void)
{
	if (soundInitialized)
	{
		SDL_PauseAudioDevice(device, 1);
		SDL_CloseAudioDevice(device);
		WriteLog("Sound: Done.\n");
	}
}


void SoundPause(void)
{
	if (soundInitialized)
		SDL_PauseAudioDevice(device, 1);
}


void SoundResume(void)
{
	if (soundInitialized)
		SDL_PauseAudioDevice(device, 0);
}


//
// Sound card callback handler
//
static void SDLSoundCallback(void * /*userdata*/, Uint8 * buffer8, int length8)
{
	// Stereo, signed 16 bit frames
	SoundFrame * buffer = (SoundFrame *)buffer8;

	uint32_t outputCount = (uint32_t)length8 / sizeof(SoundFrame);

	uint32_t available = soundBufferPos;
	uint32_t copied = 0;
	double elapsed = (obtained.freq > 0) ? (double)outputCount / (double)obtained.freq : 0.0106666667;

	// Positive queue error means the producer is getting ahead, so consume
	// source samples slightly faster. The integral term corrects small,
	// persistent clock differences.
	double error = (double)available - AUDIO_QUEUE_TARGET;

	// While the queue is (nearly) empty, as it is during disk turbo when the
	// samples are being thrown away, the error says nothing about clock drift.
	// Don't let the integral wind up on it (it took about a minute to unwind
	// afterwards); just let it relax back toward zero instead.
	if (available < 512) {
		resampleIntegral *= 0.98;
	} else {
		resampleIntegral += error * RESAMPLE_KI * elapsed;
	}

	if (resampleIntegral > RESAMPLE_MAX_CORRECTION) {
		resampleIntegral = RESAMPLE_MAX_CORRECTION;
	}
	else if (resampleIntegral < -RESAMPLE_MAX_CORRECTION) {
		resampleIntegral = -RESAMPLE_MAX_CORRECTION;
	}

	double correction = RESAMPLE_KP * error + resampleIntegral;
	if (correction > RESAMPLE_MAX_CORRECTION) {
		correction = RESAMPLE_MAX_CORRECTION;
	}
	else if (correction < -RESAMPLE_MAX_CORRECTION) {
		correction = -RESAMPLE_MAX_CORRECTION;
	}
	resampleStep = 1.0 + correction;

	// Linear interpolation is sufficient for this very small clock correction
	// and avoids abrupt sample drops when the queue grows.
	for (uint32_t i = 0; i < outputCount; i++)
	{
		uint32_t index = (uint32_t)resamplePhase;
		if (index + 1 >= available) {
			break;
		}

		uint32_t firstIndex = (soundBufferRead + index) % SOUND_BUFFER_SIZE;
		uint32_t secondIndex = (firstIndex + 1) % SOUND_BUFFER_SIZE;
		double fraction = resamplePhase - (double)index;
		double l1 = soundBuffer[firstIndex].left,  l2 = soundBuffer[secondIndex].left;
		double r1 = soundBuffer[firstIndex].right, r2 = soundBuffer[secondIndex].right;
		buffer[i].left  = (int16_t)(l1 + (l2 - l1) * fraction);
		buffer[i].right = (int16_t)(r1 + (r2 - r1) * fraction);

		resamplePhase += resampleStep;
		copied++;
	}

	// Retain one source sample for interpolation across callback boundaries.
	uint32_t consumed = (uint32_t)resamplePhase;
	if (available > 0 && consumed >= available) {
		consumed = available - 1;
	}
	soundBufferRead = (soundBufferRead + consumed) % SOUND_BUFFER_SIZE;
	soundBufferPos -= consumed;
	resamplePhase -= (double)consumed;

	if (copied > 0) {
		lastFrameL = buffer[copied - 1].left;
		lastFrameR = buffer[copied - 1].right;
	}

	const int fadeLength = 64;

	for (uint32_t i = copied; i < outputCount; i++) {
		int step = (int)(i - copied);
		int scale = (step < fadeLength ? fadeLength - step : 0);
		buffer[i].left = (int16_t)((lastFrameL * scale) / fadeLength);
		buffer[i].right = (int16_t)((lastFrameR * scale) / fadeLength);
	}

	if (copied < outputCount && (outputCount - copied) >= (uint32_t)fadeLength) {
		lastFrameL = lastFrameR = 0;
	}
}


//
// Smoothly limit a sample to the 16 bit range: linear below the knee, then
// curving over to full scale
//
static inline double SoftClip(double x)
{
	const double knee = 24000.0;
	const double headroom = 32767.0 - knee;

	if (x > knee)
		return knee + (headroom * tanh((x - knee) / headroom));
	else if (x < -knee)
		return -knee - (headroom * tanh((-x - knee) / headroom));

	return x;
}


//
// This is called by the main CPU thread every ~21.666 cycles.
//

// Speaker activity is tracked (in emulated CPU cycles) so disk turbo can stay
// off while a program is making noise.
static uint64_t lastSpeakerActivityCycle = 0;
static bool speakerActivitySeen = false;
static const uint64_t SPEAKER_ACTIVITY_TIMEOUT = 204097;	// 0.2 seconds at 1.0204832 MHz


struct SoundStateRecord
{
	uint8_t speakerState;
	uint8_t reserved[3];
	uint64_t lastActivityCycle;
	uint8_t activitySeen;
};

bool SoundSaveState(FILE *file)
{
	const uint8_t tag[4] = { 'S', 'N', 'D', '1' };
	SoundStateRecord state = {};
	state.speakerState = (uint8_t)speakerState;
	state.lastActivityCycle = lastSpeakerActivityCycle;
	state.activitySeen = (uint8_t)speakerActivitySeen;
	return fwrite(tag, 1, sizeof(tag), file) == sizeof(tag) &&
		fwrite(&state, 1, sizeof(state), file) == sizeof(state);
}

bool SoundLoadState(FILE *file)
{
	uint8_t tag[4];
	SoundStateRecord state;
	if (fread(tag, 1, sizeof(tag), file) != sizeof(tag) || memcmp(tag, "SND1", 4) != 0 ||
		fread(&state, 1, sizeof(state), file) != sizeof(state) ||
		state.speakerState > 1 || state.activitySeen > 1)
	{
		return false;
	}

	speakerState = state.speakerState != 0;
	sample = speakerState ? amplitude[ampPtr] : 0;
	lastSpeakerActivityCycle = state.lastActivityCycle;
	speakerActivitySeen = state.activitySeen != 0;

	// The host output queue and resampler are not emulated hardware.  Discard
	// stale samples and restart their filter history to avoid replaying audio
	// from the pre-load timeline.
	if (soundInitialized) {
		SDL_LockAudioDevice(device);
	}
	soundBufferRead = soundBufferWrite = soundBufferPos = 0;
	resamplePhase = resampleIntegral = 0.0;
	resampleStep = 1.0;
	dcMBLeft = dcMBRight = dcSpeaker = DCBlocker();
	lastFrameL = lastFrameR = 0;
	if (soundInitialized) {
		SDL_UnlockAudioDevice(device);
	}
	return true;
}

// If 'discardOutput' is true (disk turbo), nothing is queued: samples made
// faster than real time would only overflow the audio buffer.  The AY
// generators aren't stepped either.  Disk turbo only runs while the
// Mockingboard is silent (see MBIsActive()), so the output being thrown away
// is zero anyway, and stepping four AYs per host sample (about 21 CPU cycles)
// was one of the biggest costs of a turbo load.  The AYs resume from wherever
// they were; only the (inaudible) phase of the oscillators is lost.
void WriteSampleToBuffer(bool discardOutput)
{
	if (discardOutput) {
		return;
	}

	int32_t ayLeft, ayRight;
	MBGetSamples(&ayLeft, &ayRight);

	if (!soundInitialized) {
		return;
	}

	// Mockingboard and speech first (DC removed, then limited on their own so
	// that a loud chord can't squash the Apple II speaker)...

	// Keep the three sources separate until the final mix.  Previously the
	// Mockingboard was clipped before the speaker was added, then the combined
	// result was hard-clamped; that gave the speaker little headroom whenever
	// the AYs were playing a loud passage.
	double speechOut = (double)SpeechGetSample();
	double left = dcMBLeft.Run(((double)ayLeft * MB_STEREO_GAIN) + speechOut);
	double right = dcMBRight.Run(((double)ayRight * MB_STEREO_GAIN) + speechOut);

	// ...then the speaker, which sits at one of two levels; center them
	// around zero
	double speaker = dcSpeaker.Run((double)sample - ((double)amplitude[ampPtr] / 2.0));
	left += speaker;
	right += speaker;

	// Never wrap around
//	if (left > 32767.0) left = 32767.0; else if (left < -32768.0) left = -32768.0;
//	if (right > 32767.0) right = 32767.0; else if (right < -32768.0) right = -32768.0;

//	double outL = left, outR = right;
	// One final soft limiter preserves transients without integer wraparound.
	double outL = SoftClip(left), outR = SoftClip(right);

	SDL_LockAudioDevice(device);

	if (soundBufferPos < SOUND_BUFFER_SIZE - 1)
	{
		soundBuffer[soundBufferWrite].left = (int16_t)outL;
		soundBuffer[soundBufferWrite].right = (int16_t)outR;
		soundBufferWrite = (soundBufferWrite + 1) % SOUND_BUFFER_SIZE;
		soundBufferPos++;
	}

	// A full queue should be exceptionally rare once adaptive resampling has
	// settled. Never stall the emulated CPU waiting for the host audio thread.
	SDL_UnlockAudioDevice(device);
}


bool SpeakerIsActive(void)
{
	return speakerActivitySeen && ((mainCPU.clock - lastSpeakerActivityCycle) < SPEAKER_ACTIVITY_TIMEOUT);
}


void ToggleSpeaker(void)
{
	lastSpeakerActivityCycle = mainCPU.clock;
	speakerActivitySeen = true;

	if (!soundInitialized) {
		return;
	}

	speakerState = !speakerState;
	sample = (speakerState ? amplitude[ampPtr] : 0);
}


void SetVolumePercent(int percent)
{
	if (percent < 0) {
		percent = 0;
	} else if (percent > MAX_SPEAKER_VOLUME) {
		percent = MAX_SPEAKER_VOLUME;
	}

	// Map 0-100 percent onto the existing 0-16 speaker amplitude table.
	ampPtr = (uint8_t)((percent * 16 + 50) / 100);
}


void VolumeUp(void)
{
	// Currently set for 16-bit samples
	if (ampPtr < 16)
		ampPtr++;
}


void VolumeDown(void)
{
	if (ampPtr > 0)
		ampPtr--;
}


uint8_t GetVolume(void)
{
	return ampPtr;
}
