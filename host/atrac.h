#pragma once
#include <stdint.h>
typedef struct AtracDecoder AtracDecoder;
AtracDecoder* atrac_decoder_create(int kind, int channels, int sampleRate, int blockAlign);
void atrac_decoder_free(AtracDecoder* d);
void atrac_decoder_flush(AtracDecoder* d);
int atrac_decoder_decode(AtracDecoder* d, const uint8_t* packet, int packetSize,
                         int16_t* out, int outChannels, int outCapFrames);
