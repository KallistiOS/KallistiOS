/*
    aica adpcm <-> wave converter;

    Copyright (C) 2002 BERO <bero@geocities.co.jp>
    Copyright (C) 2024, 2026 Andress Barajas
    Copyright (C) 2024 Stefanos Kornilios Mitsis Poiitidis

    AICA adpcm seems same as YMZ280B adpcm. The only difference
    between YMZ280B and AICA adpcm is that the nibbles are swapped.

    The original encode and decode algorithm for AICA adpcm - 2019 by superctr.
    Made two changes so it decodes exactly how a Dreamcast does: the step size
    is rounded differently (see ymz_step), and history is no longer scaled by
    254 / 256 on every sample.

    This code is for little endian machine.

    Originally modified by Megan Potter to read/write ADPCM WAV files,
    and to handle stereo (non-interleaved).

    Modified by Andress Barajas to replace the GPL MAME encoding/decoding
    code with public domain code written by superctr. This version also
    handles interleaved stereo thanks to SKMP and can output headerless
    audio data.

    Public domain code source:
    https://github.com/superctr/adpcm/blob/master/ymz_codec.c
*/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

/* WAV Header */
typedef struct wavhdr {
    uint8_t hdr1[4];
    uint32_t totalsize;

    uint8_t hdr2[8];
    uint32_t hdrsize;
    uint16_t format;
    uint16_t channels;
    uint32_t freq;
    uint32_t byte_per_sec;
    uint16_t block_align;
    uint16_t bits_per_sample;
} wavhdr_t;

/* Header chunk */
typedef struct wavhdr_chunk {
    char hdr3[4];
    uint32_t datasize;
} wavhdr_chunk_t;

/* Holds flags */
static int interleaved = 0;
static int no_header = 0;

/* How hard to try to hide the noise behind the sound (-s option), from 0 (off)
   to 1 (strongest). 0.25 sounded better than 0 in a blind test. */
static double noise_shape = 0.25;

/* Output Formats */
#define WAVE_FMT_PCM                   0x01 /* PCM */
#define WAVE_FMT_YAMAHA_ADPCM_ITU_G723 0x14 /* ITU G.723 Yamaha ADPCM (KallistiOS) */
#define WAVE_FMT_YAMAHA_ADPCM          0x20 /* Yamaha ADPCM (interleaved) */

#define CLAMP(x, low, high)  (((x) > (high)) ? (high) : (((x) < (low)) ? (low) : (x)))

static inline int16_t ymz_step(uint8_t step, int16_t *history, int16_t *step_size) {
    static const int step_table[8] = {
        230, 230, 230, 230, 307, 409, 512, 614
    };

    int sign = step & 8;
    int delta = step & 7;
    int diff = *step_size >> 3;
    int newval = *history;
    int nstep = (step_table[delta] * *step_size) >> 8;

    /* Don't turn this into one multiply and shift. The AICA rounds each part down
       on its own, and rounding once at the end gives different samples. */
    if(delta & 1) diff += *step_size >> 2;
    if(delta & 2) diff += *step_size >> 1;
    if(delta & 4) diff += *step_size;

    /* Only found in the official AICA encoder
       but it's possible all chips (including ADPCM-B) does this. */
    diff = CLAMP(diff, 0, 32767);
    if(sign > 0)
        newval -= diff;
    else
        newval += diff;

    *step_size = CLAMP(nstep, 127, 24576);
    *history = newval = CLAMP(newval, -32768, 32767);
    return newval;
}

void adpcm2pcm(int16_t *outbuffer, uint8_t *buffer, size_t bytes) {
    long i;
    int16_t step_size = 127;
    int16_t history = 0;
    uint8_t nibble = 4;
    size_t num_samples = bytes * 2;  /* Each ADPCM byte contains two 4-bit samples */

    for(i = 0; i < num_samples; i++) {
        int8_t step = (*(int8_t *)buffer) << nibble;
        step >>= 4;
        if(!nibble)
            buffer++;
        nibble ^= 4;
        *outbuffer++ = ymz_step(step, &history, &step_size);
    }
}

/* Hearing model.

   A sound covers up noise at nearby frequencies. For each block of samples,
   work out how much noise each frequency can cover and make a filter from it.
   The encoder uses the filter to put its noise where it is hard to hear. */
#define FILTER_ORDER    16
#define FILTER_BLOCK    512     /* Samples that use the same filter */
#define FFT_SIZE        2048    /* Samples to look at to make a filter */
#define NUM_BANDS       64      /* Half a bark each, at most 52 are used */
#define PI              3.14159265358979323846

/* Split FFT_SIZE complex values into frequencies, in place */
static void fft(double *re, double *im) {
    int i, j, k, bit, len;

    for(i = 1, j = 0; i < FFT_SIZE; i++) {
        for(bit = FFT_SIZE >> 1; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;

        if(i < j) {
            double tmp = re[i];
            re[i] = re[j];
            re[j] = tmp;
            tmp = im[i];
            im[i] = im[j];
            im[j] = tmp;
        }
    }

    for(len = 2; len <= FFT_SIZE; len <<= 1) {
        for(k = 0; k < len / 2; k++) {
            double c = cos(2 * PI * k / len), s = -sin(2 * PI * k / len);

            for(i = k; i < FFT_SIZE; i += len) {
                double a, b;

                j = i + len / 2;
                a = re[j] * c - im[j] * s;
                b = re[j] * s + im[j] * c;
                re[j] = re[i] - a;
                im[j] = im[i] - b;
                re[i] += a;
                im[i] += b;
            }
        }
    }
}

/* Convert Hz to half barks. Barks measure pitch the way the ear hears it. */
static double half_barks(double hz) {
    return 26 * atan(0.00076 * hz) + 7 * atan(hz / 7500 * hz / 7500);
}

/* The quietest sound the ear can hear at a frequency, in dB. This assumes that
   the loudest possible sine plays at 90 dB. */
static double quiet_threshold(double hz) {
    double khz = hz < 50 ? 0.05 : hz / 1000;
    double db = 3.64 * pow(khz, -0.8) - 6.5 * exp(-0.6 * (khz - 3.3) * (khz - 3.3))
                + 0.001 * pow(khz, 4);

    return db > 90 ? 90 : db;
}

/* Make the filter for the block at `start`. Its first value is always 1, so that
   one is not stored. */
static void hearing_filter(const int16_t *buffer, size_t num_samples, size_t start,
                           double freq, float *filter) {
    static double re[FFT_SIZE], im[FFT_SIZE];
    double power[NUM_BANDS] = { 0 }, hidden[NUM_BANDS] = { 0 };
    double lpc[FILTER_ORDER + 1] = { 1 }, prev[FILTER_ORDER + 1];
    double full_scale = 32768.0 * FFT_SIZE / 4, error;
    int count[NUM_BANDS] = { 0 };
    int num_bands = (int)(half_barks(freq / 2) + 0.5) + 1;
    int i, j;

    for(i = 0; i < FFT_SIZE; i++) {
        long long pos = (long long)start + FILTER_BLOCK / 2 - FFT_SIZE / 2 + i;

        re[i] = im[i] = 0;
        if(pos >= 0 && pos < (long long)num_samples)
            re[i] = buffer[pos] * (0.5 - 0.5 * cos(2 * PI * i / FFT_SIZE));
    }

    fft(re, im);

    for(i = 0; i <= FFT_SIZE / 2; i++) {
        int band = (int)(half_barks(i * freq / FFT_SIZE) + 0.5);

        power[band] += re[i] * re[i] + im[i] * im[i];
        count[band]++;
    }

    /* A band also covers noise in the bands around it, but less the further away
       they are: 27 dB less per bark below it, 10 dB less per bark above it */
    for(i = 0; i < num_bands; i++) {
        for(j = 0; j < num_bands; j++) {
            double barks = (i - j) * 0.5;

            if(count[j])
                hidden[i] += power[j] / count[j]
                             * pow(10, (barks < 0 ? 2.7 : -1.0) * barks);
        }
    }

    for(i = 0; i <= FFT_SIZE / 2; i++) {
        double hz = i * freq / FFT_SIZE, pos = half_barks(hz);
        int band = (int)pos;
        double low = hidden[band];
        double high = band + 1 < num_bands ? hidden[band + 1] : low;
        double quiet = 0.15 * full_scale * full_scale
                       * pow(10, (quiet_threshold(hz) - 90) / 10);

        re[i] = pow((low + (high - low) * (pos - band)) * 0.03 + quiet, noise_shape);
        re[(FFT_SIZE - i) % FFT_SIZE] = re[i];
    }

    /* Turn the noise levels into a filter. This is standard linear prediction
       (Levinson-Durbin). The FFT gives the autocorrelation that it needs. */
    memset(im, 0, sizeof(im));
    fft(re, im);
    re[0] *= 1.00001;
    error = re[0];

    for(i = 1; i <= FILTER_ORDER; i++) {
        double k = re[i];

        for(j = 1; j < i; j++)
            k += lpc[j] * re[i - j];
        k = -k / error;

        memcpy(prev, lpc, sizeof(prev));
        for(j = 1; j < i; j++)
            lpc[j] = prev[j] + k * prev[i - j];
        lpc[i] = k;
        error *= 1 - k * k;
    }

    for(i = 0; i < FILTER_ORDER; i++)
        filter[i] = lpc[i + 1] * pow(0.995, i + 1);
}

/* Encoder search.

   Each nibble also changes the step size, so the best nibble for this sample can
   make the next samples worse. Instead of picking one nibble at a time, keep the
   SEARCH_PATHS best encodings so far. For each sample, try a few nibbles on all
   of them and keep the best ones again.

   More paths are slower and barely help: 64 takes twice as long and is only
   about 0.1 dB better. */
#define SEARCH_PATHS    32
#define SEARCH_REACH    2                   /* Nibbles to try above and below the nearest */
#define SEARCH_CANDS    (SEARCH_PATHS * (2 * SEARCH_REACH + 1))
#define SEARCH_WINDOW   8192                /* Samples to remember, must be even */
#define SEARCH_HASH     1024                /* Must be a power of 2, > SEARCH_CANDS */

/* One possible encoding of everything so far */
typedef struct path {
    double cost;        /* Total filtered error, lower is better */
    float error;        /* Error of the last sample, not filtered */
    int16_t history;    /* Decoder state after the last nibble */
    int16_t step_size;
    uint8_t parent;     /* Index of the path that this one continues */
    uint8_t nibble;
} path_t;

/* How a path got to a sample. Used to read its nibbles back. */
typedef struct trace {
    uint8_t parent;
    uint8_t nibble;
} trace_t;

typedef trace_t trace_row_t[SEARCH_PATHS];

/* Move the `keep` best paths to the front. They are not sorted. */
static void select_best(path_t *paths, int count, int keep) {
    int low = 0, high = count - 1;

    while(low < high) {
        double pivot = paths[(low + high) / 2].cost;
        int i = low, j = high;

        while(i <= j) {
            while(paths[i].cost < pivot) i++;
            while(paths[j].cost > pivot) j--;
            if(i <= j) {
                path_t tmp = paths[i];
                paths[i++] = paths[j];
                paths[j--] = tmp;
            }
        }

        if(keep - 1 <= j)
            high = j;
        else if(keep - 1 >= i)
            low = i;
        else
            break;
    }
}

/* Errors of the last few samples, newest first */
typedef float errors_t[FILTER_ORDER];

/* Add one sample to every path, in a few different ways. Returns how many new
   paths that made. */
static int extend_paths(const path_t *paths, const errors_t *errors, int count,
                        const float *filter, int sample, path_t *cands) {
    int16_t slots[SEARCH_HASH];
    int i, j, num_cands = 0;

    memset(slots, -1, sizeof(slots));

    for(i = 0; i < count; i++) {
        int diff = sample - paths[i].history;
        int sign = diff < 0 ? 8 : 0;
        int nearest = CLAMP((abs(diff) << 2) / paths[i].step_size, 0, 7);
        int first = CLAMP(nearest - SEARCH_REACH, 0, 7);
        int last = CLAMP(nearest + SEARCH_REACH, 0, 7);
        float past = 0;

        if(noise_shape > 0)
            for(j = 0; j < FILTER_ORDER; j++)
                past += filter[j] * errors[i][j];

        for(j = first; j <= last; j++) {
            path_t next = paths[i];
            uint32_t slot;
            double weighted;

            next.parent = i;
            next.nibble = sign | j;
            ymz_step(next.nibble, &next.history, &next.step_size);
            next.error = sample - next.history;
            weighted = (double)next.error + past;
            next.cost += weighted * weighted;

            /* If two paths end in the same decoder state, only keep the better one.
               Anything that can follow one can follow the other. */
            slot = ((uint16_t)next.history * 31u + (uint16_t)next.step_size * 17u)
                   & (SEARCH_HASH - 1);
            while(slots[slot] >= 0 &&
                  (cands[slots[slot]].history != next.history ||
                   cands[slots[slot]].step_size != next.step_size))
                slot = (slot + 1) & (SEARCH_HASH - 1);

            if(slots[slot] < 0) {
                slots[slot] = num_cands;
                cands[num_cands++] = next;
            }
            else if(next.cost < cands[slots[slot]].cost)
                cands[slots[slot]] = next;
        }
    }

    return num_cands;
}

/* Writes (samples + 1) / 2 bytes to outbuffer. The AICA plays the low nibble of
   each byte first. */
void pcm2adpcm(uint8_t *outbuffer, const int16_t *buffer, size_t bytes, double freq) {
    errors_t errors_a[SEARCH_PATHS] = { { 0 } }, errors_b[SEARCH_PATHS];
    errors_t *errors = errors_a, *new_errors = errors_b, *tmp;
    float filter[FILTER_ORDER] = { 0 };
    path_t paths[SEARCH_PATHS], cands[SEARCH_CANDS];
    trace_row_t *trace;
    size_t num_samples = bytes / 2; /* Divide by 2 to get the number of 16-bit samples */
    size_t total = (num_samples + 1) & ~(size_t)1;
    size_t i, start = 0;    /* First sample not written yet */
    int j, count = 1;

    if(!num_samples)
        return;

    trace = malloc(SEARCH_WINDOW * sizeof(*trace));
    if(!trace) {
        fprintf(stderr, "pcm2adpcm: Memory allocation failed.\n");
        exit(EXIT_FAILURE);
    }

    memset(outbuffer, 0, total / 2);

    /* The AICA starts every sound with these values */
    memset(paths, 0, sizeof(paths));
    paths[0].step_size = 127;

    for(i = 0; i < total; i++) {
        /* If the number of samples is odd, repeat the last one to fill the byte */
        int sample = buffer[i < num_samples ? i : num_samples - 1];
        size_t used = i + 1 - start;
        int num_cands;

        if(noise_shape > 0 && i % FILTER_BLOCK == 0)
            hearing_filter(buffer, num_samples, i, freq, filter);

        num_cands = extend_paths(paths, errors, count, filter, sample, cands);
        count = num_cands < SEARCH_PATHS ? num_cands : SEARCH_PATHS;
        select_best(cands, num_cands, count);
        memcpy(paths, cands, count * sizeof(path_t));

        for(j = 0; j < count; j++) {
            trace[used - 1][j].parent = paths[j].parent;
            trace[used - 1][j].nibble = paths[j].nibble;
            new_errors[j][0] = paths[j].error;
            memcpy(new_errors[j] + 1, errors[paths[j].parent],
                   sizeof(errors_t) - sizeof(float));
        }

        tmp = errors;
        errors = new_errors;
        new_errors = tmp;

        if(i + 1 == total || used == SEARCH_WINDOW) {
            /* Write the best path. If this is not the end, only write the older
               half, because the newer half can still change. */
            size_t done = i + 1 == total ? used : used / 2;
            uint8_t origin[SEARCH_PATHS];
            size_t k;
            int best = 0, kept = 0;

            for(j = 0; j < count; j++) {
                origin[j] = j;
                if(paths[j].cost < paths[best].cost)
                    best = j;
            }

            /* Find where each path was at the last sample to write */
            for(k = used; k-- > done; )
                for(j = 0; j < count; j++)
                    origin[j] = trace[k][origin[j]].parent;

            for(j = origin[best], k = done; k-- > 0; j = trace[k][j].parent) {
                size_t pos = start + k;
                outbuffer[pos / 2] |= trace[k][j].nibble << ((pos & 1) * 4);
            }

            /* Drop the paths that don't match what was written */
            for(j = 0; j < count; j++) {
                if(origin[j] == origin[best]) {
                    paths[kept] = paths[j];
                    memmove(errors[kept], errors[j], sizeof(errors_t));
                    trace[used - 1][kept++] = trace[used - 1][j];
                }
            }
            count = kept;

            memmove(trace, trace + done, (used - done) * sizeof(*trace));
            start += done;
        }
    }

    free(trace);
}

void deinterleave(void *buffer, size_t bytes) {
    uint16_t *buf;
    uint16_t *left, *right;
    int i;

    buf = (uint16_t *)buffer;
    left = malloc(bytes);
    if(!left) {
        fprintf(stderr, "deinterleave: Memory allocation failed.\n");
        exit(EXIT_FAILURE);
    }
    right = left + bytes / 4;

    for(i = 0; i < bytes / 4; i++) {
        left[i] = buf[i * 2 + 0];
        right[i] = buf[i * 2 + 1];
    }

    memcpy(buf, left, bytes / 2);
    memcpy(buf + bytes / 4, right, bytes / 2);

    free(left);
}

void deinterleave_adpcm(void *buffer, size_t bytes) {
    uint8_t *buf;
    uint8_t *left, *right;
    int i;

    buf = (uint8_t *)buffer;
    left = malloc(bytes);
    if(!left) {
        fprintf(stderr, "deinterleave_adpcm: Memory allocation failed.\n");
        exit(EXIT_FAILURE);
    }
    right = left + bytes / 2;

    /* Each input byte has a left sample (high nibble) and a right sample (low
       nibble). In the output, the earlier sample goes in the low nibble. */
    for(i = 0; i < bytes; i++) {
        if(i % 2 == 0) { /* Set low nibble */
            left[i / 2] = (buf[i] >> 4) & 0x0F;
            right[i / 2] = buf[i] & 0x0F;
        } else { /* Set high nibble to complete the byte */
            left[i / 2] |= buf[i] & 0xF0;
            right[i / 2] |= (buf[i] & 0x0F) << 4;
        }
    }

    memcpy(buf, left, bytes);

    free(left);
}

void interleave(void *buffer, size_t bytes) {
    uint16_t *buf;
    uint16_t *left, *right;
    int i;

    buf = malloc(bytes);
    if(!buf) {
        fprintf(stderr, "interleave: Memory allocation failed.\n");
        exit(EXIT_FAILURE);
    }
    left = (uint16_t *)buffer;
    right = left + bytes / 4;

    for(i = 0; i < bytes / 4; i++) {
        buf[i * 2 + 0] = left[i];
        buf[i * 2 + 1] = right[i];
    }

    memcpy(buffer, buf, bytes);

    free(buf);
}

void interleave_adpcm(void *buffer, size_t bytes) {
    uint8_t *buf;
    uint8_t *left, *right;
    int i;

    buf = malloc(bytes);
    if(!buf) {
        fprintf(stderr, "interleave_adpcm: Memory allocation failed.\n");
        exit(EXIT_FAILURE);
    }
    left = (uint8_t *)buffer;
    right = left + bytes / 2;

    for(i = 0; i < bytes; i++) {
        buf[i] = (right[i/2] >> (i%2*4)) & 0xF;
        buf[i] |= ((left[i/2] >> (i%2*4)) & 0XF) << 4;
    }

    memcpy(buffer, buf, bytes);

    free(buf);
}

int validate_wav_header(wavhdr_t *wavhdr, wavhdr_chunk_t *wavhdr3, int format_mask, int bits_per_sample, FILE *in) {
    int result = 0;

    if(memcmp(wavhdr->hdr1, "RIFF", 4)) {
        fprintf(stderr, "Invalid RIFF header.\n");
        result = -1;
    }

    if(memcmp(wavhdr->hdr2, "WAVEfmt ", 8)) {
        fprintf(stderr, "Invalid WAVEfmt header.\n");
        result = -1;
    }

    if(wavhdr->hdrsize < 0x10) {
        fprintf(stderr, "Invalid header size, %d bytes\n", wavhdr->hdrsize);
        result = -1;
    } else if(wavhdr->hdrsize > 0x10) {
        /*fprintf(stderr, "Unique header size, %d bytes\n", wavhdr->hdrsize); */
        fseek(in, wavhdr->hdrsize - 0x10, SEEK_CUR);
    }

    if(!(wavhdr->format & format_mask)) {
        fprintf(stderr, "Unsupported format: %#x\n", wavhdr->format);
        result = -1;
    }

    if(wavhdr->channels != 1 && wavhdr->channels != 2) {
        fprintf(stderr, "Unsupported number of channels: %d\n", wavhdr->channels);
        result = -1;
    }

    if(wavhdr->bits_per_sample != bits_per_sample) {
        fprintf(stderr, "Unsupported bit depth: %d\n", wavhdr->bits_per_sample);
        result = -1;
    }

    for(;;) {
        /* Read the next chunk header */
        if(fread(wavhdr3->hdr3, 1, 4, in) != 4) {
            fprintf(stderr, "Failed to read next chunk header!\n");
            result = -1;
            break;
        }

        /* Read the chunk size */
        if(fread(&wavhdr3->datasize, 1, 4, in) != 4) {
            fprintf(stderr, "Failed to read chunk size!\n");
            result = -1;
            break;
        }

        /* Skip the chunk if it's not the "data" chunk. */
        if(memcmp(wavhdr3->hdr3, "data", 4))
            fseek(in, wavhdr3->datasize, SEEK_CUR);
        else
            break;
    }

    return result;
}

/* Do a straight copy of the input to output file */
int straight_copy(FILE *in, const char *outfile) {
    FILE *out = NULL;
    size_t filesize;
    char *buffer = NULL;
    int result = 0;

    fseek(in, 0, SEEK_END);
    filesize = ftell(in);
    rewind(in);

    buffer = malloc(filesize);
    if(!buffer) {
        fprintf(stderr, "Memory allocation failed.\n");
        result = -1;
        goto cleanup;
    }

    if(fread(buffer, filesize, 1, in) != 1) {
        fprintf(stderr, "Cannot read file.\n");
        result = -1;
        goto cleanup;
    }

    out = fopen(outfile, "wb");
    if(!out) {
        fprintf(stderr, "Cannot open %s for writing.\n", outfile);
        result = -1;
        goto cleanup;
    }

    if(fwrite(buffer, filesize, 1, out) != 1) {
        fprintf(stderr, "Cannot write to output file.\n");
        result = -1;
        goto cleanup;
    }

cleanup:
    if(in) fclose(in);
    if(out) fclose(out);
    if(buffer) free(buffer);

    return result;
}

int wav2adpcm(const char *infile, const char *outfile) {
    wavhdr_t wavhdr;
    wavhdr_chunk_t wavhdr_chunk;
    FILE *in, *out = NULL;
    size_t pcmsize, adpcmsize;
    int16_t *pcmbuf = NULL;
    uint8_t *adpcmbuf = NULL;
    int result = 0;

    in = fopen(infile, "rb");
    if(!in) {
        printf("Cannot open %s\n", infile);
        return -1;
    }

    if(fread(&wavhdr, sizeof(wavhdr), 1, in) != 1) {
        fprintf(stderr, "Cannot read header.\n");
        fclose(in);
        return -1;
    }

    // printf("Header size, %d bytes\n", wavhdr.hdrsize);
    // printf("Format: %#x\n", wavhdr.format);
    // printf("Channels: %d\n", wavhdr.channels);
    // printf("Freq: %d\n", wavhdr.freq);
    // printf("Bit depth: %d\n", wavhdr.bits_per_sample);

    /* If the input is the desired output format, just copy */
    if(wavhdr.format == WAVE_FMT_YAMAHA_ADPCM ||
       wavhdr.format == WAVE_FMT_YAMAHA_ADPCM_ITU_G723) {
        return straight_copy(in, outfile);
    }

    if(validate_wav_header(&wavhdr, &wavhdr_chunk, WAVE_FMT_PCM, 16, in)) {
        fclose(in);
        return -1;
    }

    pcmsize = wavhdr_chunk.datasize;
    /* Two samples per byte. Each channel is rounded up to a whole byte. */
    adpcmsize = (pcmsize / (2 * wavhdr.channels) + 1) / 2 * wavhdr.channels;

    pcmbuf = malloc(pcmsize);
    adpcmbuf = malloc(adpcmsize);
    if(!pcmbuf || !adpcmbuf) {
        fprintf(stderr, "Memory allocation failed.\n");
        result = -1;
        goto cleanup;
    }

    if(fread(pcmbuf, pcmsize, 1, in) != 1) {
        fprintf(stderr, "Cannot read data.\n");
        result = -1;
        goto cleanup;
    }
    fclose(in);
    in = NULL;

    /* Ignore an incomplete sample at the end */
    pcmsize -= pcmsize % (2 * wavhdr.channels);

    if(wavhdr.channels == 1)
        pcm2adpcm(adpcmbuf, pcmbuf, pcmsize, wavhdr.freq);
    else {
        /* For stereo we just deinterleave the input and store the
           left and right channel of the ADPCM data separately. */
        deinterleave(pcmbuf, pcmsize);
        pcm2adpcm(adpcmbuf, pcmbuf, pcmsize / 2, wavhdr.freq);
        pcm2adpcm(adpcmbuf + adpcmsize / 2, pcmbuf + pcmsize / 4, pcmsize / 2, wavhdr.freq);

        if(interleaved)
            interleave_adpcm(adpcmbuf, adpcmsize);
    }

    out = fopen(outfile, "wb");
    if(!out) {
        fprintf(stderr, "Cannot open output file for writing.\n");
        result = -1;
        goto cleanup;
    }

    if(no_header) {
        /* Just write the body */
        if(fwrite(adpcmbuf, adpcmsize, 1, out) != 1) {
            fprintf(stderr, "Cannot write ADPCM data.\n");
            result = -1;
            goto cleanup;
        }
    }
    else {
        /* Build header */
        wavhdr.hdrsize = 0x10;
        wavhdr.format = interleaved ? WAVE_FMT_YAMAHA_ADPCM : WAVE_FMT_YAMAHA_ADPCM_ITU_G723;
        wavhdr.bits_per_sample = 4;
        wavhdr.block_align = (wavhdr.channels * wavhdr.bits_per_sample) / 8;
        wavhdr.byte_per_sec = (wavhdr.freq * wavhdr.channels * wavhdr.bits_per_sample) / 8;
        wavhdr.totalsize = adpcmsize + sizeof(wavhdr) + sizeof(wavhdr_chunk) - 8;

        memcpy(wavhdr_chunk.hdr3, "data", 4);
        wavhdr_chunk.datasize = adpcmsize;

        /* Write the whole file */
        if(fwrite(&wavhdr, sizeof(wavhdr), 1, out) != 1 ||
           fwrite(&wavhdr_chunk, sizeof(wavhdr_chunk), 1, out) != 1 ||
           fwrite(adpcmbuf, adpcmsize, 1, out) != 1) {
            fprintf(stderr, "Cannot write ADPCM data.\n");
            result = -1;
            goto cleanup;
        }
    }

cleanup:
    if(in) fclose(in);
    if(out) fclose(out);
    if(adpcmbuf) free(adpcmbuf);
    if(pcmbuf) free(pcmbuf);

    return result;
}

int adpcm2wav(const char *infile, const char *outfile) {
    wavhdr_t wavhdr;
    wavhdr_chunk_t wavhdr_chunk;
    FILE *in, *out = NULL;
    size_t pcmsize, adpcmsize;
    int16_t *pcmbuf = NULL;
    uint8_t *adpcmbuf = NULL;
    int result = 0;

    in = fopen(infile, "rb");

    if(!in) {
        fprintf(stderr, "Cannot open %s\n", infile);
        return -1;
    }

    if(fread(&wavhdr, sizeof(wavhdr), 1, in) != 1) {
        fprintf(stderr, "Cannot read header.\n");
        fclose(in);
        return -1;
    }

    // printf("Header size, %d bytes\n", wavhdr.hdrsize);
    // printf("Format: %#x\n", wavhdr.format);
    // printf("Channels: %d\n", wavhdr.channels);
    // printf("Freq: %d\n", wavhdr.freq);
    // printf("Bit depth: %d\n", wavhdr.bits_per_sample);

    /* If the input is the desired output format, just copy */
    if(wavhdr.format == WAVE_FMT_PCM)
        return straight_copy(in, outfile);

    if(validate_wav_header(&wavhdr, &wavhdr_chunk, WAVE_FMT_YAMAHA_ADPCM | WAVE_FMT_YAMAHA_ADPCM_ITU_G723, 4, in)) {
        fclose(in);
        return -1;
    }

    adpcmsize = wavhdr_chunk.datasize;
    pcmsize = adpcmsize * 4;

    adpcmbuf = malloc(adpcmsize);
    pcmbuf = malloc(pcmsize);
    if(!adpcmbuf || !pcmbuf) {
        fprintf(stderr, "Memory allocation failed.\n");
        result = -1;
        goto cleanup;
    }

    if(fread(adpcmbuf, adpcmsize, 1, in) != 1) {
        fprintf(stderr, "Cannot read data.\n");
        result = -1;
        goto cleanup;
    }
    fclose(in);
    in = NULL;

    if(wavhdr.channels == 1)
        adpcm2pcm(pcmbuf, adpcmbuf, adpcmsize);
    else {
        if(wavhdr.format == WAVE_FMT_YAMAHA_ADPCM)
            deinterleave_adpcm(adpcmbuf, adpcmsize);

        adpcm2pcm(pcmbuf, adpcmbuf, adpcmsize / 2);
        adpcm2pcm(pcmbuf + pcmsize / 4, adpcmbuf + adpcmsize / 2, adpcmsize / 2);
        interleave(pcmbuf, pcmsize);
    }

    out = fopen(outfile, "wb");
    if(!out) {
        fprintf(stderr, "Cannot open output file for writing.\n");
        result = -1;
        goto cleanup;
    }

    if(no_header) {
        /* Just write the body */
        if(fwrite(pcmbuf, pcmsize, 1, out) != 1) {
            fprintf(stderr, "Cannot write WAV data.\n");
            result = -1;
            goto cleanup;
        }
    }
    else {
        /* Build header */
        wavhdr.hdrsize = 0x10;
        wavhdr.format = WAVE_FMT_PCM;
        wavhdr.bits_per_sample = 16;
        wavhdr.block_align = (wavhdr.channels * wavhdr.bits_per_sample) / 8;
        wavhdr.byte_per_sec = (wavhdr.freq * wavhdr.channels * wavhdr.bits_per_sample) / 8;
        wavhdr.totalsize = pcmsize + sizeof(wavhdr) + sizeof(wavhdr_chunk) - 8;

        memcpy(wavhdr_chunk.hdr3, "data", 4);
        wavhdr_chunk.datasize = pcmsize;

        /* Write the whole file */
        if(fwrite(&wavhdr, sizeof(wavhdr), 1, out) != 1 ||
           fwrite(&wavhdr_chunk, sizeof(wavhdr_chunk), 1, out) != 1 ||
           fwrite(pcmbuf, pcmsize, 1, out) != 1) {
            fprintf(stderr, "Cannot write WAV data.\n");
            result = -1;
            goto cleanup;
        }
    }

cleanup:
    if(in) fclose(in);
    if(out) fclose(out);
    if(adpcmbuf) free(adpcmbuf);
    if(pcmbuf) free(pcmbuf);

    return result;
}

void usage() {
    printf("wav2adpcm: Convert 16-bit WAV to AICA ADPCM and vice-versa\n"
           "Copyright (C) 2002 BERO\n"
           "Copyright (C) 2024 Andress Barajas\n"
           "Copyright (C) 2024 SKMP\n\n"

           "Usage:\n"
           "    wav2adpcm -t <infile.wav> <outfile.wav>       (To ADPCM)\n"
           "    wav2adpcm -i -t <infile.wav> <outfile.wav>    (To ADPCM with interleaved data)\n"
           "    wav2adpcm -f <infile.wav> <outfile.wav>       (From ADPCM)\n"
           "    wav2adpcm -n -i -t <infile.wav> <outfile.wav> (To ADPCM interleaved without a header)\n"
           "    wav2adpcm -n -f <infile.wav> <outfile.wav>    (From ADPCM without a header)\n"
           "\n"
           "Options:\n"
           "    -t    Convert 16-bit WAV to AICA ADPCM.\n"
           "    -f    Convert AICA ADPCM back to 16-bit WAV.\n"
           "    -i    Optional parameter to output interleaved adpcm data (use with -t).\n"
           "    -n    Optional parameter to output headerless pcm/adpcm data (use with -t or -f).\n"
           "    -s N  Optional parameter to hide the encoding noise behind the sound (use with -t).\n"
           "          N is a number from 0 (off) to 1 (strongest). The default is 0.25.\n"
           "    -h    Prints this usage information.\n"
           "\n"
           "Note:\n"
           "If you are having trouble with your input WAV file, you can preprocess it using ffmpeg:\n"
           "    ffmpeg -i input.wav -ac 1 -acodec pcm_s16le output.wav\n"
          );
}

int main(int argc, char **argv) {
    int t_flag_pos = 0;

    /* Check for help flag first */
    for(int i = 1; i < argc; i++) {
        if(!strcmp(argv[i], "-h")) {
            usage();
            return 0;
        }
    }

    /* Parse flags */
    for(int i = 1; i < argc; i++) {
        if(!strcmp(argv[i], "-n")) {
            if(t_flag_pos) {
                fprintf(stderr, "-n flag must come before -t or -f\n");
                usage();
                return -1;
            }
            no_header = 1;
        }
        else if(!strcmp(argv[i], "-i")) {
            if(t_flag_pos) {
                fprintf(stderr, "-i flag must come before -t\n");
                usage();
                return -1;
            }
            interleaved = 1;
        }
        else if(!t_flag_pos && !strcmp(argv[i], "-s")) {
            char *end = NULL;

            if(i + 1 < argc)
                noise_shape = strtod(argv[++i], &end);

            if(!end || end == argv[i] || *end || !(noise_shape >= 0 && noise_shape <= 1)) {
                fprintf(stderr, "-s flag needs a number from 0 to 1\n");
                usage();
                return -1;
            }
        }
        else if(!strcmp(argv[i], "-t") || !strcmp(argv[i], "-f")) {
            if(t_flag_pos) {
                fprintf(stderr, "Only one of -t or -f is allowed\n");
                usage();
                return -1;
            }
            t_flag_pos = i;
        }
    }

    /* Check for required number of arguments */
    if(t_flag_pos == 0 || argc < t_flag_pos + 3) {
        usage();
        return -1;
    }

    /* Ensure -i is only used with -t */
    if(interleaved && strcmp(argv[t_flag_pos], "-t") != 0) {
        fprintf(stderr, "-i flag can only be used with -t\n");
        usage();
        return -1;
    }

    /* Handle conversion based on -t or -f */
    if(!strcmp(argv[t_flag_pos], "-t")) {
        /* Convert WAV to ADPCM */
        return wav2adpcm(argv[t_flag_pos + 1], argv[t_flag_pos + 2]);
    }
    else if(!strcmp(argv[t_flag_pos], "-f")) {
        /* Convert ADPCM to WAV */
        return adpcm2wav(argv[t_flag_pos + 1], argv[t_flag_pos + 2]);
    }
    else {
        usage();
        return -1;
    }
}
