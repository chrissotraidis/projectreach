/*
 * port/halo2/h2_apple_audio.c: AudioToolbox AudioQueue sound output for Halo 2
 * on both Mac Catalyst and iOS (Simulator + Device), with optional raw PCM
 * capture (H2_AUDIO_CAPTURE=<path>) for non-silent audio verification (H7).
 *
 * Replaces port/macos/sound/coreaudio.c so the same code compiles and runs on
 * Mac Catalyst and iOS without CoreAudio HAL symbols on iOS.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <TargetConditionals.h>
#if TARGET_OS_MACCATALYST || (TARGET_OS_OSX && !TARGET_OS_IPHONE)
#include <CoreAudio/CoreAudio.h>
#define H2_HAS_COREAUDIO_HAL 1
#else
#define H2_HAS_COREAUDIO_HAL 0
#endif
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "coreaudio.h"

enum { block_count = sound_host_reserve / sound_host_period };
enum { patience_ms = 1000, wait_interval_ms = 10 };

static AudioQueueRef queue;
static AudioQueueBufferRef blocks[block_count];
static unsigned frames_in[block_count];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t queue_op_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t returned = PTHREAD_COND_INITIALIZER;
static unsigned next_block;
static unsigned width;
static unsigned latency;
static int running;
static int host_paused;
static FILE *capture_file;
static int capture_started;

void h2_audio_set_paused(int paused)
{
	pthread_mutex_lock(&queue_op_lock);
	pthread_mutex_lock(&lock);
	host_paused = paused ? 1 : 0;
	AudioQueueRef q = queue;
	int was_running = running;
	if (!host_paused)
		pthread_cond_broadcast(&returned);
	pthread_mutex_unlock(&lock);
	if (q)
	{
		if (paused)
			AudioQueuePause(q);
		else if (was_running)
			AudioQueueStart(q, NULL);
	}
	pthread_mutex_unlock(&queue_op_lock);
}

static void done(void *unused, AudioQueueRef from, AudioQueueBufferRef buffer)
{
	(void)unused;
	(void)from;
	pthread_mutex_lock(&lock);
	frames_in[(uintptr_t)buffer->mUserData] = 0;
	pthread_cond_signal(&returned);
	pthread_mutex_unlock(&lock);
}

static unsigned in_flight(unsigned *many)
{
	unsigned frames = 0, n = 0;
	pthread_mutex_lock(&lock);
	for (unsigned i = 0; i < block_count; ++i)
	{
		frames += frames_in[i];
		n += frames_in[i] != 0;
	}
	pthread_mutex_unlock(&lock);
	if (many) *many = n;
	return frames;
}

static int take_back(unsigned index)
{
	pthread_mutex_lock(&lock);
	for (unsigned waited = 0; (host_paused || frames_in[index]) && waited < patience_ms; )
	{
		if (host_paused)
		{
			pthread_cond_wait(&returned, &lock);
			continue;
		}
		const struct timespec pause = { 0, wait_interval_ms * 1000000L };
		pthread_cond_timedwait_relative_np(&returned, &lock, &pause);
		waited += wait_interval_ms;
	}
	int ours = !frames_in[index];
	pthread_mutex_unlock(&lock);
	return ours;
}

static void let_go(void)
{
	pthread_mutex_lock(&queue_op_lock);
	if (capture_file)
	{
		fclose(capture_file);
		capture_file = NULL;
	}
	pthread_mutex_lock(&lock);
	AudioQueueRef q = queue;
	queue = NULL;
	running = 0;
	memset(frames_in, 0, sizeof(frames_in));
	pthread_cond_broadcast(&returned);
	pthread_mutex_unlock(&lock);
	if (q)
	{
		AudioQueueStop(q, true);
		AudioQueueDispose(q, true);
	}
	pthread_mutex_unlock(&queue_op_lock);
}

static int lost(void)
{
	let_go();
	return 0;
}

unsigned sound_coreaudio_speakers(void)
{
	/* Stereo output works reliably across Mac Catalyst, iPad, iPhone, and Simulators. */
	return 2;
}

int sound_coreaudio_open(void)
{
	let_go();
	width = sound_output_channels();
	if (width < 2) width = 2;
	const AudioStreamBasicDescription form = {
		.mSampleRate = sound_output_rate,
		.mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
		.mBytesPerPacket = 2 * width,
		.mFramesPerPacket = 1,
		.mBytesPerFrame = 2 * width,
		.mChannelsPerFrame = width,
		.mBitsPerChannel = 16,
	};
	pthread_mutex_lock(&queue_op_lock);
	AudioQueueRef q = NULL;
	if (AudioQueueNewOutput(&form, done, NULL, NULL, NULL, 0, &q) != noErr)
	{
		pthread_mutex_unlock(&queue_op_lock);
		return 0;
	}
	for (unsigned i = 0; i < block_count; ++i)
	{
		if (AudioQueueAllocateBuffer(q, sound_host_period * 2 * width, &blocks[i]) != noErr)
		{
			AudioQueueStop(q, true);
			AudioQueueDispose(q, true);
			pthread_mutex_unlock(&queue_op_lock);
			return 0;
		}
		blocks[i]->mUserData = (void *)(uintptr_t)i;
	}
	const char *cap = getenv("H2_AUDIO_CAPTURE");
	if (cap && *cap)
	{
		capture_file = fopen(cap, "wb");
		if (capture_file)
			setvbuf(capture_file, NULL, _IONBF, 0);
		capture_started = 0;
	}
	latency = 0;
	next_block = 0;
	pthread_mutex_lock(&lock);
	queue = q;
	running = 0;
	pthread_mutex_unlock(&lock);
	pthread_mutex_unlock(&queue_op_lock);
	return 1;
}

static int play(const int16_t *samples, unsigned frames)
{
	if (!queue || !take_back(next_block))
		return lost();
	unsigned many;
	in_flight(&many);
	if (running && !many)
	{
		pthread_mutex_lock(&queue_op_lock);
		pthread_mutex_lock(&lock);
		int should_underrun = running && !host_paused && queue != NULL;
		AudioQueueRef q = queue;
		if (should_underrun)
			running = 0;
		pthread_mutex_unlock(&lock);
		if (should_underrun)
		{
			sound_host_underrun();
			if (AudioQueuePause(q) != noErr)
			{
				pthread_mutex_unlock(&queue_op_lock);
				return lost();
			}
		}
		pthread_mutex_unlock(&queue_op_lock);
	}
	AudioQueueBufferRef block = blocks[next_block];
	block->mAudioDataByteSize = frames * 2 * width;
	memcpy(block->mAudioData, samples, block->mAudioDataByteSize);
	if (capture_file)
	{
		if (!capture_started)
		{
			capture_started = 1;
			fprintf(stderr, "[HaloPad-H2] AUDIO_CAPTURE_START ns=%llu rate=%u ch=%u\n",
				(unsigned long long)clock_gettime_nsec_np(CLOCK_MONOTONIC),
				(unsigned)sound_output_rate, width);
		}
		fwrite(samples, 1, block->mAudioDataByteSize, capture_file);
	}
	pthread_mutex_lock(&queue_op_lock);
	pthread_mutex_lock(&lock);
	AudioQueueRef q = queue;
	if (q)
		frames_in[next_block] = frames;
	pthread_mutex_unlock(&lock);
	if (!q || AudioQueueEnqueueBuffer(q, block, 0, NULL) != noErr)
	{
		pthread_mutex_lock(&lock);
		frames_in[next_block] = 0;
		pthread_mutex_unlock(&lock);
		pthread_mutex_unlock(&queue_op_lock);
		return lost();
	}
	next_block = (next_block + 1) % block_count;
	in_flight(&many);
	if (!running && many >= sound_host_first_writes())
	{
		pthread_mutex_lock(&lock);
		int paused_now = host_paused;
		running = 1;
		pthread_mutex_unlock(&lock);
		if (!paused_now && AudioQueueStart(q, NULL) != noErr)
		{
			pthread_mutex_unlock(&queue_op_lock);
			return lost();
		}
	}
	pthread_mutex_unlock(&queue_op_lock);
	return 1;
}

static unsigned holding(void)
{
	return in_flight(NULL) + latency;
}

static void finish(int played)
{
	pthread_mutex_lock(&queue_op_lock);
	AudioQueueRef q = queue;
	if (!q)
	{
		pthread_mutex_unlock(&queue_op_lock);
		return;
	}
	unsigned many;
	in_flight(&many);
	if (played && many)
	{
		if (!running && AudioQueueStart(q, NULL) != noErr)
			played = 0;
		if (played)
			AudioQueueFlush(q);
	}
	pthread_mutex_unlock(&queue_op_lock);
	if (played && many)
	{
		for (unsigned i = 0; played && i < block_count; ++i)
			played = take_back((next_block + i) % block_count);
	}
	let_go();
}

const struct sound_host sound_coreaudio_host = {
	"coreaudio", play, finish, 0, sound_host_reserve, holding
};
