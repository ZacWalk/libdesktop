// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the golden data for the audio mixer's tests. Each case is a set of voices - sounds decoded from
// the WAV bytes given, streams fed their blocks - rendered for a number of frames, and the bytes the mixer must produce
// for the same input, in the output's format. A case is
// rendered from fresh state with the voices added in the order given, so the sum order is the one held.
// Streams hold at most four blocks, so a mixer that makes them with four takes every block. C17 that also
// compiles as C++.

#ifndef PLATFORM_AUDIO_GOLDEN_H
#define PLATFORM_AUDIO_GOLDEN_H

#include "pf_audio_mix.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct pf_golden_block
{
	const int16_t* samples; /* interleaved */
	size_t count;           /* samples; a multiple of the channels */
} pf_golden_block;

typedef struct pf_golden_voice
{
	uint32_t kind; /* 1 sound, 2 stream */
	const uint8_t* wav;
	size_t wav_len;
	uint32_t hz;
	float volume;
	float pan;
	bool has_position;
	uint32_t position; /* bytes of the file's frames */
	bool loop;
	uint32_t sample_rate;
	uint32_t channels;
	const pf_golden_block* blocks;
	size_t block_count;
} pf_golden_voice;

typedef struct pf_golden_case
{
	const char* name;
	const pf_golden_voice* voices;
	size_t voice_count;
	uint32_t renders;
	uint32_t frames;
	uint32_t output_rate;
	uint32_t output_channels;
	pf_mix_kind output_kind;
	const uint8_t* expected; /* renders * frames * channels * bytes of the kind, in host order */
	size_t expected_len;
} pf_golden_case;

static const uint8_t pf_golden_c0_v0_wav[] = {
	82,  73,  70,  70,  100, 0,   0,   0,   87,  65,  86,  69,  102, 109, 116, 32,  16,  0,   0,   0,   1,  0,
	1,   0,   64,  31,  0,   0,   128, 62,  0,   0,   2,   0,   16,  0,   100, 97,  116, 97,  64,  0,   0,  0,
	208, 138, 141, 147, 74,  156, 7,   165, 196, 173, 129, 182, 62,  191, 251, 199, 184, 208, 117, 217, 50, 226,
	239, 234, 172, 243, 105, 252, 38,  5,   227, 13,  160, 22,  93,  31,  26,  40,  215, 48,  148, 57,  81, 66,
	14,  75,  203, 83,  136, 92,  69,  101, 2,   110, 95,  140, 28,  149, 217, 157, 150, 166, 83,  175,
};
static const pf_golden_voice pf_golden_c0_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c0_v0_wav,
     .wav_len = 108,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
};
static const uint8_t pf_golden_c0_expected[] = {
	209, 138, 209, 138, 142, 147, 142, 147, 75,  156, 75,  156, 8,   165, 8,   165, 197, 173, 197, 173,
	130, 182, 130, 182, 63,  191, 63,  191, 251, 199, 251, 199, 184, 208, 184, 208, 117, 217, 117, 217,
	50,  226, 50,  226, 239, 234, 239, 234, 172, 243, 172, 243, 105, 252, 105, 252, 38,  5,   38,  5,
	227, 13,  227, 13,  160, 22,  160, 22,  93,  31,  93,  31,  26,  40,  26,  40,  215, 48,  215, 48,
	148, 57,  148, 57,  80,  66,  80,  66,  13,  75,  13,  75,  202, 83,  202, 83,
};

static const uint8_t pf_golden_c1_v0_wav[] = {
	82,  73,  70,  70, 76,  0,   0,   0,   87,  65, 86,  69,  102, 109, 116, 32,  16,  0,   0,   0,  1,
	0,   1,   0,   64, 31,  0,   0,   64,  31,  0,  0,   1,   0,   8,   0,   100, 97,  116, 97,  40, 0,
	0,   0,   28,  65, 102, 139, 176, 213, 50,  87, 124, 161, 198, 35,  72,  109, 146, 183, 220, 57, 94,
	131, 168, 205, 42, 79,  116, 153, 190, 227, 64, 101, 138, 175, 212, 49,  86,  123, 160, 197, 34, 71,
};
static const pf_golden_voice pf_golden_c1_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c1_v0_wav,
     .wav_len = 84,
     .hz = 12000,
     .volume = 0.5f,
     .pan = -0.5f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
};
static const uint8_t pf_golden_c1_expected[] = {
	0, 0, 200, 190, 0, 0, 50,  190, 0, 0, 48,  61,  0, 0, 133, 62, 0, 0, 156, 190, 0, 0, 180, 189, 0, 0, 4,   62,
	0, 0, 56,  189, 0, 0, 96,  190, 0, 0, 0,   187, 0, 0, 92,  62, 0, 0, 40,  61,  0, 0, 8,   190, 0, 0, 172, 61,
	0, 0, 154, 62,  0, 0, 135, 190, 0, 0, 64,  189, 0, 0, 46,  62, 0, 0, 198, 62,  0, 0, 54,  190, 0, 0, 32,  61,
	0, 0, 131, 62,  0, 0, 158, 190, 0, 0, 188, 189, 0, 0, 0,   62, 0, 0, 72,  189, 0, 0, 100, 190, 0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,  0, 0, 0,   0,   0, 0, 0,   0,
};

static const uint8_t pf_golden_c2_v0_wav[] = {
	82,  73,  70,  70,  96,  0,   0,   0,   87,  65,  86,  69,  102, 109, 116, 32,  16,  0,   0,   0,  1,
	0,   2,   0,   64,  31,  0,   0,   128, 187, 0,   0,   6,   0,   24,  0,   100, 97,  116, 97,  60, 0,
	0,   0,   0,   247, 194, 192, 198, 45,  135, 205, 213, 200, 24,  34,  14,  164, 232, 208, 106, 22, 149,
	122, 251, 216, 188, 10,  28,  81,  14,  224, 14,  255, 163, 39,  33,  232, 96,  243, 42,  254, 51, 240,
	178, 231, 177, 194, 204, 248, 4,   220, 56,  153, 223, 128, 228, 43,  191, 111, 242, 136, 54,  32,
};
static const pf_golden_voice pf_golden_c2_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c2_v0_wav,
     .wav_len = 104,
     .hz = 0,
     .volume = 0.800000012f,
     .pan = 0.699999988f,
     .has_position = false,
     .position = 0,
     .loop = true,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
};
static const uint8_t pf_golden_c2_expected[] = {
	0,   0,  44,  207, 0,   0,  159, 36,  128, 5,  62,  222, 96,  6,  71,  27,  32,  11, 80,  237, 224, 12, 239, 17,
	204, 16, 98,  252, 48,  19, 151, 8,   112, 22, 116, 11,  153, 25, 63,  255, 0,   28, 134, 26,  0,   32, 231, 245,
	192, 33, 152, 41,  96,  38, 143, 236, 64,  39, 2,   215, 192, 44, 55,  227, 192, 44, 20,  230, 64,  51, 29,  35,
	96,  50, 38,  245, 160, 57, 197, 25,  0,   0,  44,  207, 0,   0,  159, 36,  128, 5,  62,  222, 96,  6,  71,  27,
	32,  11, 80,  237, 224, 12, 239, 17,  204, 16, 98,  252, 48,  19, 151, 8,   112, 22, 116, 11,  153, 25, 63,  255,
	0,   28, 134, 26,  0,   32, 231, 245, 192, 33, 152, 41,  96,  38, 143, 236, 64,  39, 2,   215, 192, 44, 55,  227,
	192, 44, 20,  230, 64,  51, 29,  35,  96,  50, 38,  245, 160, 57, 197, 25,  0,   0,  44,  207, 0,   0,  159, 36,
	128, 5,  62,  222, 96,  6,  71,  27,  32,  11, 80,  237, 224, 12, 239, 17,  204, 16, 98,  252, 48,  19, 151, 8,
};

static const uint8_t pf_golden_c3_v0_wav[] = {
	82,  73,  70,  70,  100, 0,   0,   0,   87,  65,  86, 69,  102, 109, 116, 32,  16,  0,   0,   0,   3,   0,
	1,   0,   128, 62,  0,   0,   0,   250, 0,   0,   4,  0,   32,  0,   100, 97,  116, 97,  64,  0,   0,   0,
	102, 102, 102, 191, 153, 153, 73,  191, 204, 204, 44, 191, 0,   0,   16,  191, 102, 102, 230, 190, 204, 204,
	172, 190, 102, 102, 102, 190, 0,   0,   192, 127, 0,  0,   0,   0,   102, 102, 230, 61,  102, 102, 102, 62,
	204, 204, 172, 62,  102, 102, 230, 62,  0,   0,   16, 63,  204, 204, 44,  63,  153, 153, 73,  63,
};
static const pf_golden_voice pf_golden_c3_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c3_v0_wav,
     .wav_len = 108,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.25f,
     .has_position = true,
     .position = 20,
     .loop = false,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
};
static const uint8_t pf_golden_c3_expected[] = {
	153, 153, 129, 190, 204, 204, 172, 190, 0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,
	0,   0,   0,   0,   0,   0,   0,   0,   204, 204, 172, 61, 102, 102, 230, 61, 204, 204, 44,  62, 102, 102, 102, 62,
	153, 153, 129, 62,  204, 204, 172, 62,  204, 204, 172, 62, 102, 102, 230, 62, 0,   0,   216, 62, 0,   0,   16,  63,
	153, 153, 1,   63,  204, 204, 44,  63,  51,  51,  23,  63, 153, 153, 73,  63, 0,   0,   0,   0,  0,   0,   0,   0,
	0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,
	0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,
	0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,
	0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,  0,   0,   0,   0,
};

static const uint8_t pf_golden_c4_v0_wav[] = {
	82,  73,  70,  70,  140, 0,   0,   0,   87,  65,  86,  69,  102, 109, 116, 32,  40,  0,   0,   0,   254, 255,
	2,   0,   64,  31,  0,   0,   0,   125, 0,   0,   4,   0,   16,  0,   22,  0,   16,  0,   3,   0,   0,   0,
	1,   0,   0,   0,   0,   0,   16,  0,   128, 0,   0,   170, 0,   56,  155, 113, 100, 97,  116, 97,  80,  0,
	0,   0,   168, 228, 0,   0,   100, 231, 124, 252, 32,  234, 248, 248, 220, 236, 116, 245, 152, 239, 240, 241,
	84,  242, 108, 238, 16,  245, 232, 234, 204, 247, 100, 231, 136, 250, 224, 227, 68,  253, 92,  224, 0,   0,
	216, 220, 188, 2,   84,  217, 120, 5,   208, 213, 52,  8,   76,  210, 240, 10,  200, 206, 172, 13,  68,  203,
	104, 16,  192, 199, 36,  19,  60,  196, 224, 21,  184, 192, 156, 24,  52,  189,
};
static const pf_golden_voice pf_golden_c4_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c4_v0_wav,
     .wav_len = 148,
     .hz = 4000,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
};
static const uint8_t pf_golden_c4_expected[] = {
	168, 228, 0,   0,   6,   230, 62,  254, 100, 231, 124, 252, 194, 232, 186, 250, 32,  234, 248, 248,
	126, 235, 54,  247, 220, 236, 116, 245, 58,  238, 178, 243, 152, 239, 240, 241, 246, 240, 46,  240,
	84,  242, 108, 238, 178, 243, 170, 236, 16,  245, 232, 234, 110, 246, 38,  233, 204, 247, 100, 231,
	42,  249, 162, 229, 136, 250, 224, 227, 230, 251, 30,  226, 68,  253, 92,  224, 162, 254, 154, 222,
	0,   0,   216, 220, 94,  1,   22,  219, 188, 2,   84,  217, 26,  4,   146, 215,
};

static const int16_t pf_golden_c5_v0_b0[] = {
	-15000, -13500, -12000, -10500, -9000, -7500, -6000, -4500, -3000, -1500, 0, 1500,
};
static const int16_t pf_golden_c5_v0_b1[] = {
	-9000, -11000, -13000, -15000, -17000, -19000, -21000, -23000,
};
static const pf_golden_block pf_golden_c5_v0_blocks[] = {
	{pf_golden_c5_v0_b0, 12},
	{pf_golden_c5_v0_b1, 8},
};
static const pf_golden_voice pf_golden_c5_voices[] = {
	{.kind = 2,
     .wav = NULL,
     .wav_len = 0,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 8000,
     .channels = 1,
     .blocks = pf_golden_c5_v0_blocks,
     .block_count = 2},
};
static const uint8_t pf_golden_c5_expected[] = {
	0,   0,   0,   0,   104, 197, 104, 197, 68,  203, 68,  203, 32,  209, 32,  209, 252, 214, 252, 214,
	216, 220, 216, 220, 180, 226, 180, 226, 144, 232, 144, 232, 108, 238, 108, 238, 72,  244, 72,  244,
	36,  250, 36,  250, 0,   0,   0,   0,   220, 5,   220, 5,   216, 220, 216, 220, 8,   213, 8,   213,
	56,  205, 56,  205, 104, 197, 104, 197, 153, 189, 153, 189, 201, 181, 201, 181, 249, 173, 249, 173,
	41,  166, 41,  166, 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
};

static const int16_t pf_golden_c6_v0_b0[] = {
	-20500, -19400, -18300, -17200, -16100, -15000, -13900, -12800,
	-11700, -10600, -9500,  -8400,  -7300,  -6200,  -5100,  -4000,
};
static const int16_t pf_golden_c6_v0_b1[] = {
	-19300, -20200, -21100, -22000, -22900, -23800, -24700, -25600,
	-26500, -27400, -28300, -29200, -30100, -31000, -31900, 32736,
};
static const pf_golden_block pf_golden_c6_v0_blocks[] = {
	{pf_golden_c6_v0_b0, 16},
	{pf_golden_c6_v0_b1, 16},
};
static const pf_golden_voice pf_golden_c6_voices[] = {
	{.kind = 2,
     .wav = NULL,
     .wav_len = 0,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 22050,
     .channels = 2,
     .blocks = pf_golden_c6_v0_blocks,
     .block_count = 2},
};
static const uint8_t pf_golden_c6_expected[] = {
	0,   0,   52,  220, 103, 184, 82,  181, 69,  185, 56,  189, 42,  193, 29,  197,
	15,  201, 2,   205, 245, 208, 231, 212, 218, 216, 204, 220, 191, 224, 178, 228,
	164, 232, 151, 236, 69,  222, 255, 194, 137, 177, 78,  174, 19,  171, 217, 167,
};

static const uint8_t pf_golden_c7_v0_wav[] = {
	82,  73,  70,  70,  84,  0,   0,   0,   87,  65,  86,  69,  102, 109, 116, 32,  16,  0,   0,   0,   1,   0,   1,
	0,   64,  31,  0,   0,   128, 62,  0,   0,   2,   0,   16,  0,   100, 97,  116, 97,  48,  0,   0,   0,   0,   125,
	232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,
	125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134, 0,   125, 232, 134,
};
static const int16_t pf_golden_c7_v1_b0[] = {
	-32768, 32767, 32767, -32768, 32767, 32767, -32768, 32767, 32767, -32768, 32767, 32767,
	-32768, 32767, 32767, -32768, 32767, 32767, -32768, 32767, 32767, -32768, 32767, 32767,
};
static const pf_golden_block pf_golden_c7_v1_blocks[] = {
	{pf_golden_c7_v1_b0, 24},
};
static const pf_golden_voice pf_golden_c7_voices[] = {
	{.kind = 1,
     .wav = pf_golden_c7_v0_wav,
     .wav_len = 92,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 0,
     .channels = 0,
     .blocks = NULL,
     .block_count = 0},
	{.kind = 2,
     .wav = NULL,
     .wav_len = 0,
     .hz = 0,
     .volume = 1.0f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 8000,
     .channels = 1,
     .blocks = pf_golden_c7_v1_blocks,
     .block_count = 1},
};
static const uint8_t pf_golden_c7_expected[] = {
	0, 0,   122, 63, 0, 0,   122, 63, 0, 0, 128, 191, 0, 0, 128, 191, 0, 0,   128, 63, 0, 0,   128, 63,
	0, 224, 92,  61, 0, 224, 92,  61, 0, 0, 192, 188, 0, 0, 192, 188, 0, 224, 92,  61, 0, 224, 92,  61,
	0, 0,   128, 63, 0, 0,   128, 63, 0, 0, 128, 191, 0, 0, 128, 191, 0, 0,   128, 63, 0, 0,   128, 63,
	0, 224, 92,  61, 0, 224, 92,  61, 0, 0, 192, 188, 0, 0, 192, 188, 0, 224, 92,  61, 0, 224, 92,  61,
	0, 0,   128, 63, 0, 0,   128, 63, 0, 0, 128, 191, 0, 0, 128, 191, 0, 0,   128, 63, 0, 0,   128, 63,
	0, 224, 92,  61, 0, 224, 92,  61, 0, 0, 192, 188, 0, 0, 192, 188, 0, 224, 92,  61, 0, 224, 92,  61,
	0, 0,   128, 63, 0, 0,   128, 63, 0, 0, 128, 191, 0, 0, 128, 191, 0, 0,   128, 63, 0, 0,   128, 63,
	0, 224, 92,  61, 0, 224, 92,  61, 0, 0, 192, 188, 0, 0, 192, 188, 0, 224, 92,  61, 0, 224, 92,  61,
	0, 254, 127, 63, 0, 254, 127, 63, 0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
	0, 0,   0,   0,  0, 0,   0,   0,  0, 0, 0,   0,   0, 0, 0,   0,   0, 0,   0,   0,  0, 0,   0,   0,
};

static const int16_t pf_golden_c8_v0_b0[] = {
	-32000, -28000, -24000, -20000, -16000, -12000, -8000, -4000,
};
static const int16_t pf_golden_c8_v0_b1[] = {
	-11000, -14000, -17000, -20000, -23000, -26000, -29000, -32000,
};
static const int16_t pf_golden_c8_v0_b2[] = {
	-24000, -21500, -19000, -16500, -14000, -11500, -9000, -6500,
};
static const pf_golden_block pf_golden_c8_v0_blocks[] = {
	{pf_golden_c8_v0_b0, 8},
	{pf_golden_c8_v0_b1, 8},
	{pf_golden_c8_v0_b2, 8},
};
static const pf_golden_voice pf_golden_c8_voices[] = {
	{.kind = 2,
     .wav = NULL,
     .wav_len = 0,
     .hz = 0,
     .volume = 0.5f,
     .pan = 0.0f,
     .has_position = false,
     .position = 0,
     .loop = false,
     .sample_rate = 8000,
     .channels = 1,
     .blocks = pf_golden_c8_v0_blocks,
     .block_count = 3},
};
static const uint8_t pf_golden_c8_expected[] = {
	0, 0, 0,   0,   0, 0, 128, 193, 0, 0, 80,  201, 0, 0, 32,  209, 0, 0, 240, 216, 0, 0, 192, 224, 0, 0, 144, 232,
	0, 0, 96,  240, 0, 0, 48,  248, 0, 0, 132, 234, 0, 0, 168, 228, 0, 0, 204, 222, 0, 0, 240, 216, 0, 0, 20,  211,
	0, 0, 56,  205, 0, 0, 92,  199, 0, 0, 128, 193, 0, 0, 32,  209, 0, 0, 2,   214, 0, 0, 228, 218, 0, 0, 198, 223,
	0, 0, 168, 228, 0, 0, 138, 233, 0, 0, 108, 238, 0, 0, 78,  243, 0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
	0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,   0, 0, 0,   0,
};

static const pf_golden_case pf_golden_cases[] = {
	{.name = "sound_pcm16_mono_pass_through_stereo_s16",
     .voices = pf_golden_c0_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 2,
     .output_kind = PF_MIX_S16,
     .expected = pf_golden_c0_expected,
     .expected_len = 96},
	{.name = "sound_pcm8_mono_pitched_mono_f32_two_renders",
     .voices = pf_golden_c1_voices,
     .voice_count = 1,
     .renders = 2,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 1,
     .output_kind = PF_MIX_F32,
     .expected = pf_golden_c1_expected,
     .expected_len = 192},
	{.name = "sound_pcm24_stereo_loop_stereo_s32",
     .voices = pf_golden_c2_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 2,
     .output_kind = PF_MIX_S32,
     .expected = pf_golden_c2_expected,
     .expected_len = 192},
	{.name = "sound_float32_mono_position_nan_stereo_f32",
     .voices = pf_golden_c3_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 16000,
     .output_channels = 2,
     .output_kind = PF_MIX_F32,
     .expected = pf_golden_c3_expected,
     .expected_len = 192},
	{.name = "sound_extensible16_stereo_half_pitch_stereo_s16",
     .voices = pf_golden_c4_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 2,
     .output_kind = PF_MIX_S16,
     .expected = pf_golden_c4_expected,
     .expected_len = 96},
	{.name = "stream_mono_blocks_run_out_stereo_s16",
     .voices = pf_golden_c5_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 2,
     .output_kind = PF_MIX_S16,
     .expected = pf_golden_c5_expected,
     .expected_len = 96},
	{.name = "stream_stereo_22050_to_mono_48000_s16",
     .voices = pf_golden_c6_voices,
     .voice_count = 1,
     .renders = 1,
     .frames = 24,
     .output_rate = 48000,
     .output_channels = 1,
     .output_kind = PF_MIX_S16,
     .expected = pf_golden_c6_expected,
     .expected_len = 48},
	{.name = "sound_and_stream_clamped_stereo_f32_two_renders",
     .voices = pf_golden_c7_voices,
     .voice_count = 2,
     .renders = 2,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 2,
     .output_kind = PF_MIX_F32,
     .expected = pf_golden_c7_expected,
     .expected_len = 384},
	{.name = "stream_mono_three_blocks_half_gain_mono_s32_two_renders",
     .voices = pf_golden_c8_voices,
     .voice_count = 1,
     .renders = 2,
     .frames = 24,
     .output_rate = 8000,
     .output_channels = 1,
     .output_kind = PF_MIX_S32,
     .expected = pf_golden_c8_expected,
     .expected_len = 192},
};

static const size_t pf_golden_case_count = sizeof pf_golden_cases / sizeof pf_golden_cases[0];

#endif
