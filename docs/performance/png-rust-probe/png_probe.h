#ifndef PNG_PROBE_H
#define PNG_PROBE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
int32_t png_probe_decode_png(const uint8_t *input, size_t input_len, uint32_t *width, uint32_t *height,
                             uint32_t *channels, uint32_t *bit_depth, uint32_t *dots_per_meter_x, uint32_t *dots_per_meter_y,
                             bool *srgb, uint8_t **icc_profile, size_t *icc_profile_len,
                             uint8_t **output, size_t *output_len);
int32_t png_probe_decode_png_into(const uint8_t *input, size_t input_len, uint8_t *output, size_t output_len,
                                  uint32_t *width, uint32_t *height, uint32_t *channels,
                                  uint32_t *dots_per_meter_x, uint32_t *dots_per_meter_y, bool *srgb,
                                  uint8_t **icc_profile, size_t *icc_profile_len);
void png_probe_free(uint8_t *bytes, size_t len);
#endif
