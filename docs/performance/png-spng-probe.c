#include <spng.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_ms(void) {
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec * 1000.0 + value.tv_nsec / 1000000.0;
}

static uint64_t checksum(const unsigned char *bytes, size_t length) {
    uint64_t value = UINT64_C(1469598103934665603);
    for(size_t i = 0; i < length; ++i)
        value = (value ^ bytes[i]) * UINT64_C(1099511628211);
    return value;
}

int main(int argc, char **argv) {
    if(argc < 2)
        return 2;
    FILE *file = fopen(argv[1], "rb");
    if(!file)
        return 3;
    if(fseek(file, 0, SEEK_END) != 0)
        return 4;
    const long file_size = ftell(file);
    rewind(file);
    if(file_size <= 0)
        return 5;
    unsigned char *input = malloc((size_t)file_size);
    if(!input || fread(input, 1, (size_t)file_size, file) != (size_t)file_size)
        return 6;
    fclose(file);

    for(int repeat = 0; repeat < 20; ++repeat) {
        spng_ctx *context = spng_ctx_new(0);
        if(!context)
            return 7;
        spng_set_crc_action(context, SPNG_CRC_USE, SPNG_CRC_USE);
        spng_set_chunk_limits(context, 64 * 1024 * 1024, 64 * 1024 * 1024);
        if(spng_set_png_buffer(context, input, (size_t)file_size))
            return 8;
        struct spng_ihdr header;
        if(spng_get_ihdr(context, &header))
            return 9;
        size_t output_size = 0;
        if(spng_decoded_image_size(context, SPNG_FMT_RGBA8, &output_size))
            return 10;
        unsigned char *output = malloc(output_size);
        if(!output)
            return 11;

        const double started = now_ms();
        const int status = spng_decode_image(context, output, output_size, SPNG_FMT_RGBA8, 0);
        const double elapsed = now_ms() - started;
        if(status) {
            fprintf(stderr, "decode failed: %s\n", spng_strerror(status));
            return 12;
        }
        printf("{\"repeat\":%d,\"ms\":%.6f,\"width\":%u,\"height\":%u,\"bytes\":%zu,"
               "\"checksum\":%llu}\n",
               repeat, elapsed, header.width, header.height, output_size,
               (unsigned long long)checksum(output, output_size));
        free(output);
        spng_ctx_free(context);
    }
    free(input);
    return 0;
}
