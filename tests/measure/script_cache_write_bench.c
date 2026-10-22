// Where the bytecode cache's first-visit cost goes (#65), per script: compile, JS_WriteObject
// with source text, without it, and with it as offsets into the script (the cache's format),
// the copy into a file buffer, the source hash, the checksum, the file write + rename, and
// reading each form back. Medians of n runs, each piece timed
// alone. Decides what must stay on the JS thread and whether keeping source text pays.
//   script_cache_write_bench <n> <directory for files> [m:]<script.js>...   (m: compile as a module)
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "quickjs.h"

static double now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1e3 + time.tv_nsec / 1e6;
}

// Same as script_cache.c's hash.
static uint64_t mix(uint64_t lane, uint64_t word)
{
    lane ^= word * 0xFF51AFD7ED558CCDull;
    lane = (lane << 31) | (lane >> 33);
    return lane * 0xC4CEB9FE1A85EC53ull;
}

static uint64_t hash_bytes(const void *data, size_t length, uint64_t seed)
{
    const unsigned char *bytes = data;
    uint64_t lanes[4] = {seed, seed ^ 0x9E3779B97F4A7C15ull, seed ^ 0xBF58476D1CE4E5B9ull, seed ^ 0x94D049BB133111EBull};
    size_t position = 0;
    while (position + 32 <= length) {
        uint64_t words[4];
        memcpy(words, bytes + position, 32);
        lanes[0] = mix(lanes[0], words[0]);
        lanes[1] = mix(lanes[1], words[1]);
        lanes[2] = mix(lanes[2], words[2]);
        lanes[3] = mix(lanes[3], words[3]);
        position += 32;
    }
    uint64_t hash = lanes[0] ^ (lanes[1] * 3) ^ (lanes[2] * 5) ^ (lanes[3] * 7) ^ (uint64_t)length;
    while (position < length) {
        uint64_t word = 0;
        size_t take = length - position < 8 ? length - position : 8;
        memcpy(&word, bytes + position, take);
        hash = mix(hash, word);
        position += take;
    }
    return hash;
}

static int by_value(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

static double median(double *values, int count)
{
    qsort(values, (size_t)count, sizeof *values, by_value);
    return values[count / 2];
}

#define RUNS_MAX 101

int main(int argument_count, char **arguments)
{
    int runs = atoi(arguments[1]);
    if (runs < 1 || runs > RUNS_MAX)
        return 2;
    const char *directory = arguments[2];
    printf("script | source B | compile | write+src B / ms | write-stripped B / ms | write-offsets B / ms | copy | source hash | checksum | "
           "file write+rename | read+src | read-stripped | read-offsets (ms, medians of %d)\n",
           runs);
    for (int index = 3; index < argument_count; index++) {
        const char *name = arguments[index];
        int eval_type = JS_EVAL_TYPE_GLOBAL;
        if (strncmp(name, "m:", 2) == 0) {
            eval_type = JS_EVAL_TYPE_MODULE;
            name += 2;
        }
        FILE *file = fopen(name, "rb");
        if (!file)
            return 1;
        fseek(file, 0, SEEK_END);
        long length = ftell(file);
        fseek(file, 0, SEEK_SET);
        char *source = malloc((size_t)length + 1);
        if (fread(source, 1, (size_t)length, file) != (size_t)length)
            return 1;
        source[length] = 0;
        fclose(file);
        double compile[RUNS_MAX];
        double write_full[RUNS_MAX];
        double write_stripped[RUNS_MAX];
        double copy[RUNS_MAX];
        double source_hash[RUNS_MAX];
        double checksum[RUNS_MAX];
        double file_write[RUNS_MAX];
        double read_full[RUNS_MAX];
        double read_stripped[RUNS_MAX];
        double write_offsets[RUNS_MAX];
        double read_offsets[RUNS_MAX];
        size_t full_length = 0;
        size_t stripped_length = 0;
        size_t offsets_length = 0;
        for (int run = 0; run < runs; run++) {
            // A fresh runtime per run, as a page gets: a module name may be compiled once per realm.
            JSRuntime *runtime = JS_NewRuntime();
            JSContext *context = JS_NewContext(runtime);
            double started = now_ms();
            JSValue compiled = JS_Eval(context, source, (size_t)length, name, eval_type | JS_EVAL_FLAG_COMPILE_ONLY);
            compile[run] = now_ms() - started;
            if (JS_IsException(compiled)) {
                JSValue exception = JS_GetException(context);
                const char *message = JS_ToCString(context, exception);
                fprintf(stderr, "%s does not compile: %s\n", name, message ? message : "?");
                return 1;
            }
            started = now_ms();
            uint8_t *full = JS_WriteObject(context, &full_length, compiled, JS_WRITE_OBJ_BYTECODE);
            write_full[run] = now_ms() - started;
            started = now_ms();
            uint8_t *stripped = JS_WriteObject(context, &stripped_length, compiled, JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_SOURCE);
            write_stripped[run] = now_ms() - started;
            started = now_ms();
            uint8_t *offsets = JS_WriteObjectWithSourceOffsets(context, &offsets_length, compiled, JS_WRITE_OBJ_BYTECODE, source, (size_t)length);
            write_offsets[run] = now_ms() - started;
            started = now_ms();
            unsigned char *buffer = malloc(full_length + 256);
            memcpy(buffer + 256, full, full_length);
            copy[run] = now_ms() - started;
            started = now_ms();
            volatile uint64_t hash = hash_bytes(source, (size_t)length, 1);
            source_hash[run] = now_ms() - started;
            started = now_ms();
            hash = hash_bytes(buffer, full_length + 256, 2);
            checksum[run] = now_ms() - started;
            (void)hash;
            char path[1024];
            char temporary[1100];
            snprintf(path, sizeof path, "%s/bench.bc", directory);
            snprintf(temporary, sizeof temporary, "%s.tmp", path);
            started = now_ms();
            int descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            size_t done = 0;
            while (done < full_length + 256) {
                ssize_t wrote = write(descriptor, buffer + done, full_length + 256 - done);
                if (wrote <= 0)
                    return 1;
                done += (size_t)wrote;
            }
            close(descriptor);
            rename(temporary, path);
            file_write[run] = now_ms() - started;
            free(buffer);
            // The module path below swaps runtimes: keep both forms in plain memory.
            uint8_t *full_copy = malloc(full_length);
            memcpy(full_copy, full, full_length);
            js_free(context, full);
            full = full_copy;
            uint8_t *stripped_copy = malloc(stripped_length);
            memcpy(stripped_copy, stripped, stripped_length);
            js_free(context, stripped);
            stripped = stripped_copy;
            uint8_t *offsets_copy = malloc(offsets_length);
            memcpy(offsets_copy, offsets, offsets_length);
            js_free(context, offsets);
            offsets = offsets_copy;
            if (eval_type == JS_EVAL_TYPE_MODULE) {
                // A module read back joins the realm's module list under its name: read each
                // form into its own runtime.
                JS_FreeValue(context, compiled);
                JS_FreeContext(context);
                JS_FreeRuntime(runtime);
                runtime = JS_NewRuntime();
                context = JS_NewContext(runtime);
                compiled = JS_UNDEFINED;
            }
            started = now_ms();
            JSValue value = JS_ReadObject(context, full, full_length, JS_READ_OBJ_BYTECODE);
            read_full[run] = now_ms() - started;
            JS_FreeValue(context, value);
            if (eval_type == JS_EVAL_TYPE_MODULE) {
                JS_FreeContext(context);
                JS_FreeRuntime(runtime);
                runtime = JS_NewRuntime();
                context = JS_NewContext(runtime);
            }
            started = now_ms();
            value = JS_ReadObject(context, stripped, stripped_length, JS_READ_OBJ_BYTECODE);
            read_stripped[run] = now_ms() - started;
            JS_FreeValue(context, value);
            if (eval_type == JS_EVAL_TYPE_MODULE) {
                JS_FreeContext(context);
                JS_FreeRuntime(runtime);
                runtime = JS_NewRuntime();
                context = JS_NewContext(runtime);
            }
            started = now_ms();
            value = JS_ReadObjectWithSource(context, offsets, offsets_length, JS_READ_OBJ_BYTECODE, source, (size_t)length);
            read_offsets[run] = now_ms() - started;
            JS_FreeValue(context, value);
            free(offsets);
            free(full);
            free(stripped);
            JS_FreeValue(context, compiled);
            JS_FreeContext(context);
            JS_FreeRuntime(runtime);
        }
        const char *slash = strrchr(name, '/');
        printf("%s | %ld | %.2f | %zu / %.2f | %zu / %.2f | %zu / %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f\n", slash ? slash + 1 : name,
               length, median(compile, runs), full_length, median(write_full, runs), stripped_length, median(write_stripped, runs), offsets_length,
               median(write_offsets, runs), median(copy, runs), median(source_hash, runs), median(checksum, runs), median(file_write, runs),
               median(read_full, runs), median(read_stripped, runs), median(read_offsets, runs));
        free(source);
    }
    return 0;
}
