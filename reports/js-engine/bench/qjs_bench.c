// Micro-benchmark host for the vendored QuickJS-ng, built privately in /tmp (bench/run.sh).
// Two jobs:
//   qjs_bench run <file.js>             evaluate a script with print() and now()
//   qjs_bench compile <file.js> <n>     source -> bytecode n times, then bytecode -> function
//                                        n times (JS_ReadObject): what a per-URL bytecode cache
//                                        would save on every page load after the first.
// Plain libc malloc, not the browser's page arena (src/c/js_seam.c): the interpreter is the
// same, allocation costs are not.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "quickjs.h"

static double now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1e6;
}

static JSValue js_print(JSContext *context, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    for (int index = 0; index < argc; index++) {
        const char *text = JS_ToCString(context, argv[index]);
        if (text) {
            fputs(text, stdout);
            JS_FreeCString(context, text);
        }
        fputc(index + 1 < argc ? ' ' : '\n', stdout);
    }
    fflush(stdout);
    return JS_UNDEFINED;
}

static JSValue js_now(JSContext *context, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    (void)argc;
    (void)argv;
    return JS_NewFloat64(context, now_ms());
}

static char *read_file(const char *path, size_t *length_out)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        perror(path);
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *source = malloc((size_t)length + 1);
    if (fread(source, 1, (size_t)length, file) != (size_t)length) {
        perror("read");
        fclose(file);
        free(source);
        return NULL;
    }
    source[length] = 0;
    fclose(file);
    *length_out = (size_t)length;
    return source;
}

static void print_exception(JSContext *context)
{
    JSValue exception = JS_GetException(context);
    const char *text = JS_ToCString(context, exception);
    fprintf(stderr, "uncaught: %s\n", text ? text : "?");
    JS_FreeCString(context, text);
    JS_FreeValue(context, exception);
}

// Imports of a module being compiled are loaded at compile time (quickjs.c js_resolve_module);
// the benchmark times this file alone, so every import resolves to an empty module.
static int empty_module_init(JSContext *context, JSModuleDef *module)
{
    (void)context;
    (void)module;
    return 0;
}

static JSModuleDef *empty_module_loader(JSContext *context, const char *name, void *opaque)
{
    (void)opaque;
    return JS_NewCModule(context, name, empty_module_init);
}

// Bundles are either classic scripts or ES modules; try classic first, the way a page's
// <script> without type=module would be compiled.
static JSValue compile_either(JSContext *context, const char *source, size_t length, const char *name, int *is_module)
{
    JSValue compiled = JS_Eval(context, source, length, name, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    *is_module = 0;
    if (JS_IsException(compiled)) {
        JS_FreeValue(context, JS_GetException(context));
        compiled = JS_Eval(context, source, length, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        *is_module = 1;
    }
    return compiled;
}

static int compile_mode(const char *path, int count)
{
    size_t length = 0;
    char *source = read_file(path, &length);
    if (!source)
        return 2;
    JSRuntime *runtime = JS_NewRuntime();
    JS_SetModuleLoaderFunc(runtime, NULL, empty_module_loader, NULL);
    JSContext *context = JS_NewContext(runtime);
    int is_module = 0;
    double compile_best = 1e30;
    double compile_total = 0;
    uint8_t *bytecode = NULL;
    size_t bytecode_length = 0;
    for (int iteration = 0; iteration < count; iteration++) {
        double start = now_ms();
        JSValue compiled = compile_either(context, source, length, path, &is_module);
        double elapsed = now_ms() - start;
        if (JS_IsException(compiled)) {
            print_exception(context);
            return 1;
        }
        if (elapsed < compile_best)
            compile_best = elapsed;
        compile_total += elapsed;
        if (!bytecode) {
            bytecode = JS_WriteObject(context, &bytecode_length, compiled, JS_WRITE_OBJ_BYTECODE);
        }
        JS_FreeValue(context, compiled);
    }
    // Stripped: what the browser's prelude cache stores (src/c/js_web.c), no source text kept.
    JSValue again = compile_either(context, source, length, path, &is_module);
    size_t stripped_length = 0;
    uint8_t *stripped = JS_WriteObject(context, &stripped_length, again, JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_SOURCE);
    JS_FreeValue(context, again);
    double read_best = 1e30;
    double read_total = 0;
    for (int iteration = 0; iteration < count; iteration++) {
        // A module of a given name can only be read once per context, so each read gets a
        // fresh context of the same runtime (context creation is outside the timed part).
        JSContext *reader = JS_NewContext(runtime);
        double start = now_ms();
        JSValue function = JS_ReadObject(reader, stripped, stripped_length, JS_READ_OBJ_BYTECODE);
        double elapsed = now_ms() - start;
        if (JS_IsException(function)) {
            print_exception(reader);
            return 1;
        }
        if (elapsed < read_best)
            read_best = elapsed;
        read_total += elapsed;
        JS_FreeValue(reader, function);
        JS_FreeContext(reader);
    }
    printf("{\"file\":\"%s\",\"module\":%d,\"source_bytes\":%zu,\"bytecode_bytes\":%zu,\"bytecode_stripped_bytes\":%zu,"
           "\"compile_ms_best\":%.3f,\"compile_ms_mean\":%.3f,\"read_ms_best\":%.3f,\"read_ms_mean\":%.3f,\"n\":%d}\n",
           path, is_module, length, bytecode_length, stripped_length, compile_best, compile_total / count, read_best,
           read_total / count, count);
    js_free(context, bytecode);
    js_free(context, stripped);
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    free(source);
    return 0;
}

static int run_mode(const char *path)
{
    size_t length = 0;
    char *source = read_file(path, &length);
    if (!source)
        return 2;
    JSRuntime *runtime = JS_NewRuntime();
    JSContext *context = JS_NewContext(runtime);
    JSValue global = JS_GetGlobalObject(context);
    JS_SetPropertyStr(context, global, "print", JS_NewCFunction(context, js_print, "print", 1));
    JS_SetPropertyStr(context, global, "now", JS_NewCFunction(context, js_now, "now", 0));
    JS_FreeValue(context, global);
    JSValue result = JS_Eval(context, source, length, path, JS_EVAL_TYPE_GLOBAL);
    int status = 0;
    if (JS_IsException(result)) {
        print_exception(context);
        status = 1;
    }
    JS_FreeValue(context, result);
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    free(source);
    return status;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "run") == 0)
        return run_mode(argv[2]);
    if (argc == 4 && strcmp(argv[1], "compile") == 0)
        return compile_mode(argv[2], atoi(argv[3]));
    fprintf(stderr, "usage: qjs_bench run <file.js> | qjs_bench compile <file.js> <n>\n");
    return 2;
}
