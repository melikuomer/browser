// Runs one JS file under the vendored QuickJS-ng with print() and now() and
// nothing else: the QuickJS side of the engine comparison (run.sh). Plain libc
// malloc, not the page arena; the browser's allocator differs, the interpreter
// does not.
//   qjs_run <file.js>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "quickjs.h"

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
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return JS_NewFloat64(context, (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1e6);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: qjs_run <file.js>\n");
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file) {
        perror(argv[1]);
        return 2;
    }
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *source = malloc((size_t)length + 1);
    if (fread(source, 1, (size_t)length, file) != (size_t)length) {
        perror("read");
        return 2;
    }
    source[length] = 0;
    fclose(file);

    JSRuntime *runtime = JS_NewRuntime();
    JSContext *context = JS_NewContext(runtime);
    JSValue global = JS_GetGlobalObject(context);
    JS_SetPropertyStr(context, global, "print", JS_NewCFunction(context, js_print, "print", 1));
    JS_SetPropertyStr(context, global, "now", JS_NewCFunction(context, js_now, "now", 0));
    JS_FreeValue(context, global);

    JSValue result = JS_Eval(context, source, (size_t)length, argv[1], JS_EVAL_TYPE_GLOBAL);
    int status = 0;
    if (JS_IsException(result)) {
        JSValue exception = JS_GetException(context);
        const char *text = JS_ToCString(context, exception);
        JSValue stack = JS_GetPropertyStr(context, exception, "stack");
        const char *stack_text = JS_ToCString(context, stack);
        fprintf(stderr, "uncaught: %s\n%s\n", text ? text : "?", stack_text ? stack_text : "");
        status = 1;
    }
    JS_FreeValue(context, result);
    JSContext *job_context;
    while (JS_ExecutePendingJob(runtime, &job_context) > 0) {
    }
    free(source);
    return status;
}
