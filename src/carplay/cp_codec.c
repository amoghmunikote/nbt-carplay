/* nbt_carplay: the audio format bits.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Format bits (APAudioFormatIndex): LPCM 2-11 (8-44.1 kHz mono / stereo), 14 / 15 (48 kHz).
 */
#include "cp.h"

int audio_format(unsigned long long format, int* codec, int* rate, int* channels)
{
    static const int rates[5] = {8000, 16000, 24000, 32000, 44100};
    int bit;
    for (bit = 0; bit < 64; ++bit)
        if (format >> bit & 1)
            break;
    *codec = CODEC_NONE;
    *rate = *channels = 0;
    if (bit >= 2 && bit <= 11) {
        *codec = CODEC_LPCM;
        *channels = bit % 2 ? 2 : 1;
        *rate = rates[(bit - 2) / 2];
    } else if (bit == 14 || bit == 15) {
        *codec = CODEC_LPCM;
        *channels = bit == 15 ? 2 : 1;
        *rate = 48000;
    }
    return *codec == CODEC_NONE ? -1 : 0;
}

const char* codec_name(int codec)
{
    return codec == CODEC_LPCM ? "LPCM" : "?";
}
