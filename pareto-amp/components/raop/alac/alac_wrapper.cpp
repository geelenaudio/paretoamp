// SPDX-License-Identifier: MIT
// Lightweight C wrapper over Apple's open-source ALACDecoder for RAOP.

#include "alac_wrapper.h"
#include "ALACDecoder.h"
#include "ALACBitUtilities.h"
#include "esp_log.h"

#include <cstdlib>
#include <new>

struct alac_codec_s {
  ALACDecoder decoder;
};

extern "C" struct alac_codec_s *alac_create_decoder(
    int magic_cookie_size, unsigned char *magic_cookie,
    unsigned char *sample_size, unsigned *sample_rate,
    unsigned char *channels, unsigned int *block_size) {
  if (!magic_cookie || magic_cookie_size <= 0) {
    ESP_LOGE("raop-alac", "invalid magic cookie (%p, %d)", magic_cookie, magic_cookie_size);
    return nullptr;
  }

  alac_codec_s *codec = new (std::nothrow) alac_codec_s();
  if (!codec) {
    ESP_LOGE("raop-alac", "OOM allocating alac_codec_s");
    return nullptr;
  }

  int32_t rc = codec->decoder.Init(magic_cookie, (uint32_t)magic_cookie_size);
  if (rc != ALAC_noErr) {
    ESP_LOGE("raop-alac", "ALACDecoder::Init failed rc=%ld (size=%d, sizeof(cfg)=%u)",
             (long)rc, magic_cookie_size, (unsigned)sizeof(ALACSpecificConfig));
    delete codec;
    return nullptr;
  }

  if (sample_size) *sample_size = codec->decoder.mConfig.bitDepth;
  if (sample_rate) *sample_rate = codec->decoder.mConfig.sampleRate;
  if (channels) *channels = codec->decoder.mConfig.numChannels;
  if (block_size) *block_size = codec->decoder.mConfig.frameLength;
  return codec;
}

extern "C" void alac_delete_decoder(struct alac_codec_s *codec) {
  delete codec;
}

extern "C" bool alac_to_pcm(struct alac_codec_s *codec, unsigned char *input,
                            size_t input_len, unsigned char *output,
                            char channels, unsigned *out_frames) {
  if (!codec || !input || !output || !out_frames || input_len == 0) {
    if (out_frames) *out_frames = 0;
    return false;
  }

  BitBuffer bits;
  BitBufferInit(&bits, input, (uint32_t)input_len);

  uint32_t decoded_frames = 0;
  int32_t status = codec->decoder.Decode(
      &bits, output, codec->decoder.mConfig.frameLength,
      (uint32_t)(unsigned char)channels, &decoded_frames);
  *out_frames = (unsigned)decoded_frames;
  return status == ALAC_noErr;
}
