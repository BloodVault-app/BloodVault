/* A JavaScript engine that only speaks text: a message goes in, a reply comes out.
 * quickjs-libc is left out, so no file, network or process access exists inside it. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "quickjs.h"
#include "bv_prelude.h"

#define MEMORY_LIMIT (64u * 1024u * 1024u)
#define RUN_SECONDS 2

/* One engine per thread, so tests that run side by side do not share it. */
static _Thread_local JSRuntime *rt;
static _Thread_local JSContext *ctx;
static _Thread_local char *reply;
static _Thread_local size_t reply_len;
static _Thread_local clock_t deadline;

static int out_of_time(JSContext *c, void *unused) {
    (void)c;
    (void)unused;
    return clock() > deadline;
}

static void keep(const char *text, size_t len) {
    free(reply);
    reply = malloc(len ? len : 1);
    reply_len = reply ? len : 0;
    if (reply) memcpy(reply, text, len);
}

/* Keeps the pending exception as the reply. Always returns -1. */
static int32_t failed(void) {
    JSValue e = JS_GetException(ctx);
    size_t n = 0;
    const char *s = JS_ToCStringLen(ctx, &n, e);
    if (s) keep(s, n);
    else keep("unknown error", 13);
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, e);
    return -1;
}

static int32_t settle(void) {
    JSContext *done;
    int more;
    while ((more = JS_ExecutePendingJob(rt, &done)) > 0) {}
    return more < 0 ? failed() : 0;
}

static void start_clock(void) {
    JS_UpdateStackTop(rt);
    deadline = clock() + RUN_SECONDS * CLOCKS_PER_SEC;
}

/* `src` must end in a zero at src[len]. */
static int32_t eval(const char *src, size_t len) {
    start_clock();
    JSValue v = JS_Eval(ctx, src, len, "plugin", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) return failed();
    JS_FreeValue(ctx, v);
    return settle();
}

void bv_js_close(void) {
    if (ctx) JS_FreeContext(ctx);
    if (rt) JS_FreeRuntime(rt);
    ctx = NULL;
    rt = NULL;
    free(reply);
    reply = NULL;
    reply_len = 0;
}

int32_t bv_js_open(void) {
    bv_js_close();
    rt = JS_NewRuntime();
    if (!rt) return -1;
    JS_SetMemoryLimit(rt, MEMORY_LIMIT);
    JS_SetMaxStackSize(rt, 512 * 1024);
    JS_SetInterruptHandler(rt, out_of_time, NULL);
    ctx = JS_NewContext(rt);
    if (!ctx) return -1;
    return eval(BV_PRELUDE, sizeof(BV_PRELUDE) - 1);
}

int32_t bv_js_eval(const uint8_t *code, size_t len) {
    if (!ctx) return -1;
    char *src = malloc(len + 1);
    if (!src) return -1;
    memcpy(src, code, len);
    src[len] = 0;
    int32_t got = eval(src, len);
    free(src);
    return got;
}

static JSValue call(const char *name, int argc, JSValue *argv) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue f = JS_GetPropertyStr(ctx, global, name);
    JSValue v = JS_Call(ctx, f, global, argc, argv);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, global);
    return v;
}

/* Hands one message to bvSend, runs what it left pending, keeps what bvTake answers. */
int32_t bv_js_send(const uint8_t *msg, size_t len) {
    if (!ctx) return -1;
    start_clock();
    JSValue arg = JS_NewStringLen(ctx, (const char *)msg, len);
    JSValue v = call("bvSend", 1, &arg);
    JS_FreeValue(ctx, arg);
    int32_t code = JS_IsException(v) ? failed() : settle();
    JS_FreeValue(ctx, v);
    if (code != 0) return code;
    JSValue got = call("bvTake", 0, NULL);
    if (JS_IsException(got)) {
        code = failed();
    } else {
        size_t n = 0;
        const char *s = JS_ToCStringLen(ctx, &n, got);
        if (s) {
            keep(s, n);
            JS_FreeCString(ctx, s);
        } else {
            code = failed();
        }
    }
    JS_FreeValue(ctx, got);
    return code;
}

uint64_t bv_js_reply_len(void) { return reply_len; }

uint64_t bv_js_reply(uint8_t *out, size_t cap) {
    size_t n = reply_len < cap ? reply_len : cap;
    if (n) memcpy(out, reply, n);
    return n;
}
