/* Insert a canvas node without rewriting unrelated JSON, including extension fields. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#if defined(__linux__)
#include <unistd.h>
#include <xcb/xcb.h>
#endif
#include "quickjs.h"

static _Thread_local char *result;
static _Thread_local size_t result_len;

static size_t ws(const char *s, size_t n, size_t i) {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    return i;
}
static size_t string_end(const char *s, size_t n, size_t i) {
    if (i >= n || s[i++] != '"') return n;
    while (i < n) {
        if (s[i] == '\\') { i += 2; continue; }
        if (s[i++] == '"') return i;
    }
    return n;
}
static size_t value_end(const char *s, size_t n, size_t i) {
    if (i >= n) return n;
    if (s[i] == '"') return string_end(s, n, i);
    if (s[i] == '{' || s[i] == '[') {
        int depth = 0;
        for (; i < n; i++) {
            if (s[i] == '"') { i = string_end(s, n, i); if (i >= n) return n; i--; continue; }
            if (s[i] == '{' || s[i] == '[') depth++;
            if (s[i] == '}' || s[i] == ']') { if (--depth == 0) return i + 1; }
        }
        return n;
    }
    while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\n' && s[i] != '\r' && s[i] != '\t') i++;
    return i;
}

/* Returns zero on success. The validated result stays available until the next call. */
int32_t bv_canvas_append(const uint8_t *raw, size_t n, const uint8_t *node, size_t nn) {
    free(result); result = NULL; result_len = 0;
    if (n > 16u * 1024u * 1024u || nn > 65536u) return -1;
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) return -1;
    JS_SetMemoryLimit(rt, 128u * 1024u * 1024u);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) { JS_FreeRuntime(rt); return -1; }
    char *raw_text = malloc(n + 1), *node_text = malloc(nn + 1);
    if (!raw_text || !node_text) { free(raw_text); free(node_text); JS_FreeContext(ctx); JS_FreeRuntime(rt); return -1; }
    memcpy(raw_text, raw, n); raw_text[n] = 0;
    memcpy(node_text, node, nn); node_text[nn] = 0;
    JSValue obj = JS_ParseJSON(ctx, raw_text, n, "canvas");
    JSValue new_node = JS_ParseJSON(ctx, node_text, nn, "node");
    int ok = !JS_IsException(obj) && JS_IsObject(obj) && !JS_IsArray(obj) && !JS_IsException(new_node) && JS_IsObject(new_node) && !JS_IsArray(new_node);
    const char *s = (const char *)raw;
    size_t i = ws(s, n, 0), insert = 0;
    int found = 0, comma = 0;
    if (!ok || i >= n || s[i++] != '{') goto done;
    i = ws(s, n, i);
    while (i < n && s[i] != '}') {
        size_t start = i, end = string_end(s, n, i);
        if (end <= start || end > n) goto done;
        size_t key_len = end - start;
        char *key_text = malloc(key_len + 1);
        if (!key_text) goto done;
        memcpy(key_text, s + start, key_len);
        key_text[key_len] = 0;
        JSValue key = JS_ParseJSON(ctx, key_text, key_len, "key");
        free(key_text);
        size_t klen = 0;
        const char *k = JS_ToCStringLen(ctx, &klen, key);
        int nodes = k && klen == 5 && memcmp(k, "nodes", 5) == 0;
        if (k) JS_FreeCString(ctx, k);
        JS_FreeValue(ctx, key);
        i = ws(s, n, end);
        if (i >= n || s[i++] != ':') goto done;
        i = ws(s, n, i);
        size_t end_value = value_end(s, n, i);
        if (end_value <= i || end_value > n) goto done;
        if (nodes) {
            if (found++ || s[i] != '[' || s[end_value - 1] != ']') goto done;
            insert = end_value - 1;
            comma = ws(s, insert, i + 1) != insert;
        }
        i = ws(s, n, end_value);
        if (i < n && s[i] == ',') { i = ws(s, n, i + 1); continue; }
        break;
    }
    if (i >= n || s[i] != '}') goto done;
    if (!found) { insert = i; comma = ws(s, i, ws(s, n, 0) + 1) != i; }
    const char *prefix = found ? (comma ? "," : "") : (comma ? ",\"nodes\":[" : "\"nodes\":[");
    const char *suffix = found ? "" : "]";
    size_t pn = strlen(prefix), sn = strlen(suffix);
    result_len = n + pn + nn + sn;
    result = malloc(result_len ? result_len : 1);
    if (!result) { result_len = 0; goto done; }
    memcpy(result, s, insert);
    memcpy(result + insert, prefix, pn);
    memcpy(result + insert + pn, node, nn);
    memcpy(result + insert + pn + nn, suffix, sn);
    memcpy(result + insert + pn + nn + sn, s + insert, n - insert);
done:
    free(raw_text);
    free(node_text);
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, new_node);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return result ? 0 : -1;
}

typedef struct { char *p; size_t len, cap; } CBuf;
typedef struct { char *id; size_t idlen; int del; double x, y, w, h; } COp;

static int cbuf_reserve(CBuf *b, size_t add) {
    if (add > (size_t)-1 - b->len) return 0;
    size_t need = b->len + add;
    if (need <= b->cap) return 1;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) { cap = need; break; }
        cap *= 2;
    }
    char *p = realloc(b->p, cap);
    if (!p) return 0;
    b->p = p; b->cap = cap;
    return 1;
}
static int cbuf_put(CBuf *b, const char *s, size_t n) {
    if (!n) return 1;
    if (!cbuf_reserve(b, n)) return 0;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    return 1;
}
static int find_field(const char *s, size_t start, size_t end, const char *key, size_t klen, size_t *vs, size_t *ve) {
    size_t i = ws(s, end, start);
    if (i >= end || s[i] != '{') return 0;
    i++;
    while (i < end) {
        i = ws(s, end, i);
        if (i >= end || s[i] == '}') break;
        if (s[i] != '"') return 0;
        size_t ks = i;
        size_t ke = string_end(s, end, i);
        if (ke <= ks || ke > end) return 0;
        size_t clen = ke - ks - 2;
        int match = clen == klen && memcmp(s + ks + 1, key, klen) == 0;
        i = ws(s, end, ke);
        if (i >= end || s[i] != ':') return 0;
        i++;
        i = ws(s, end, i);
        size_t vstart = i;
        size_t vend = value_end(s, end, i);
        if (vend <= vstart || vend > end) return 0;
        if (match) { *vs = vstart; *ve = vend; return 1; }
        i = ws(s, end, vend);
        if (i < end && s[i] == ',') { i++; continue; }
        break;
    }
    return 0;
}
static int key_is(const char *s, size_t ks, size_t ke, const char *want) {
    size_t n = strlen(want);
    return ke >= ks + 2 && ke - ks - 2 == n && memcmp(s + ks + 1, want, n) == 0;
}
static int append_number_field(CBuf *out, int *count, const char *key, double value) {
    char tmp[96];
    if (*count) { if (!cbuf_put(out, ",", 1)) return 0; }
    int n = snprintf(tmp, sizeof(tmp), "\"%s\":%.9g", key, value);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return 0;
    if (!cbuf_put(out, tmp, (size_t)n)) return 0;
    (*count)++;
    return 1;
}
static int append_patched(CBuf *out, const char *s, size_t end, size_t start, COp *op) {
    if (!cbuf_put(out, "{", 1)) return 0;
    int count = 0;
    int seen_x = 0, seen_y = 0, seen_w = 0, seen_h = 0;
    size_t i = ws(s, end, start);
    if (i < end && s[i] == '{') i++;
    while (i < end) {
        i = ws(s, end, i);
        if (i >= end || s[i] == '}') break;
        if (s[i] != '"') return 0;
        size_t ks = i;
        size_t ke = string_end(s, end, i);
        if (ke <= ks || ke > end) return 0;
        int fx = key_is(s, ks, ke, "x");
        int fy = key_is(s, ks, ke, "y");
        int fw = key_is(s, ks, ke, "width");
        int fh = key_is(s, ks, ke, "height");
        i = ws(s, end, ke);
        if (i >= end || s[i] != ':') return 0;
        i++;
        i = ws(s, end, i);
        size_t vs = i;
        size_t ve = value_end(s, end, i);
        if (ve <= vs || ve > end) return 0;
        if (count) { if (!cbuf_put(out, ",", 1)) return 0; }
        if (fx) {
            char tmp[64];
            int n = snprintf(tmp, sizeof(tmp), "\"x\":%.9g", op->x);
            if (n < 0 || (size_t)n >= sizeof(tmp) || !cbuf_put(out, tmp, (size_t)n)) return 0;
            seen_x = 1;
        } else if (fy) {
            char tmp[64];
            int n = snprintf(tmp, sizeof(tmp), "\"y\":%.9g", op->y);
            if (n < 0 || (size_t)n >= sizeof(tmp) || !cbuf_put(out, tmp, (size_t)n)) return 0;
            seen_y = 1;
        } else if (fw) {
            char tmp[64];
            int n = snprintf(tmp, sizeof(tmp), "\"width\":%.9g", op->w);
            if (n < 0 || (size_t)n >= sizeof(tmp) || !cbuf_put(out, tmp, (size_t)n)) return 0;
            seen_w = 1;
        } else if (fh) {
            char tmp[64];
            int n = snprintf(tmp, sizeof(tmp), "\"height\":%.9g", op->h);
            if (n < 0 || (size_t)n >= sizeof(tmp) || !cbuf_put(out, tmp, (size_t)n)) return 0;
            seen_h = 1;
        } else {
            if (!cbuf_put(out, s + ks, ve - ks)) return 0;
        }
        count++;
        i = ws(s, end, ve);
        if (i < end && s[i] == ',') i++;
    }
    if (!seen_x && !append_number_field(out, &count, "x", op->x)) return 0;
    if (!seen_y && !append_number_field(out, &count, "y", op->y)) return 0;
    if (!seen_w && !append_number_field(out, &count, "width", op->w)) return 0;
    if (!seen_h && !append_number_field(out, &count, "height", op->h)) return 0;
    return cbuf_put(out, "}", 1);
}

/* Read decoded endpoints from the validated array, but copy surviving objects
 * verbatim. Edges may precede nodes and may include unknown extension fields. */
static int prune_edges(JSContext *ctx, JSValue root, CBuf *out, COp *ops, uint32_t count) {
    size_t start, end;
    if (!find_field(out->p, 0, out->len, "edges", 5, &start, &end)) return 1;
    if (out->p[start] != '[') return 1;
    JSValue edges = JS_GetPropertyStr(ctx, root, "edges");
    size_t read = start + 1, write = read;
    uint32_t index = 0;
    int ok = JS_IsArray(edges);
    while (ok) {
        read = ws(out->p, end, read);
        if (read >= end - 1) break;
        size_t past = value_end(out->p, end, read);
        if (past <= read || past >= end) { ok = 0; break; }
        JSValue edge = JS_GetPropertyUint32(ctx, edges, index++);
        int drop = 0;
        if (JS_IsException(edge)) ok = 0;
        for (int side = 0; ok && !drop && JS_IsObject(edge) && side < 2; side++) {
            JSValue id = JS_GetPropertyStr(ctx, edge, side ? "toNode" : "fromNode");
            if (JS_IsException(id)) ok = 0;
            if (JS_IsString(id)) {
                size_t len;
                const char *s = JS_ToCStringLen(ctx, &len, id);
                if (!s) ok = 0;
                for (uint32_t j = 0; ok && j < count; j++) {
                    if (ops[j].del && ops[j].idlen == len && !memcmp(ops[j].id, s, len)) {
                        drop = 1;
                        break;
                    }
                }
                if (s) JS_FreeCString(ctx, s);
            }
            JS_FreeValue(ctx, id);
        }
        JS_FreeValue(ctx, edge);
        if (!drop) {
            if (write > start + 1) out->p[write++] = ',';
            memmove(out->p + write, out->p + read, past - read);
            write += past - read;
        }
        read = ws(out->p, end, past);
        if (read < end - 1 && out->p[read] == ',') read++;
    }
    JS_FreeValue(ctx, edges);
    if (!ok) return 0;
    memmove(out->p + write, out->p + end - 1, out->len - end + 1);
    out->len -= end - 1 - write;
    return 1;
}

int32_t bv_canvas_edit(const uint8_t *raw, size_t n, const uint8_t *ops, size_t no) {
    free(result); result = NULL; result_len = 0;
    if (n > 16u * 1024u * 1024u || no > 4u * 1024u * 1024u) return -1;
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) return -1;
    JS_SetMemoryLimit(rt, 128u * 1024u * 1024u);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) { JS_FreeRuntime(rt); return -1; }
    JSValue rawv = JS_UNDEFINED, opsv = JS_UNDEFINED;
    char *raw_text = malloc(n + 1), *ops_text = malloc(no + 1);
    COp *parsed = NULL;
    uint32_t op_count = 0;
    CBuf out = {0};
    int ok = raw_text && ops_text;
    if (raw_text) { memcpy(raw_text, raw, n); raw_text[n] = 0; }
    if (ops_text) { memcpy(ops_text, ops, no); ops_text[no] = 0; }
    if (ok) {
        rawv = JS_ParseJSON(ctx, raw_text, n, "canvas");
        opsv = JS_ParseJSON(ctx, ops_text, no, "ops");
        ok = !JS_IsException(rawv) && JS_IsObject(rawv) && !JS_IsArray(rawv)
            && !JS_IsException(opsv) && JS_IsArray(opsv);
    }
    if (ok) {
        JSValue lenv = JS_GetPropertyStr(ctx, opsv, "length");
        if (JS_ToUint32(ctx, &op_count, lenv) != 0 || op_count > 4096) ok = 0;
        JS_FreeValue(ctx, lenv);
    }
    if (ok && op_count) {
        parsed = calloc(op_count, sizeof(COp));
        if (!parsed) ok = 0;
    }
    for (uint32_t j = 0; ok && j < op_count; j++) {
        JSValue item = JS_GetPropertyUint32(ctx, opsv, j);
        if (!JS_IsObject(item)) { JS_FreeValue(ctx, item); ok = 0; break; }
        JSValue idv = JS_GetPropertyStr(ctx, item, "id");
        size_t idlen = 0;
        const char *idc = JS_ToCStringLen(ctx, &idlen, idv);
        if (!idc) { JS_FreeValue(ctx, idv); JS_FreeValue(ctx, item); ok = 0; break; }
        parsed[j].id = malloc(idlen + 1);
        if (!parsed[j].id) { JS_FreeCString(ctx, idc); JS_FreeValue(ctx, idv); JS_FreeValue(ctx, item); ok = 0; break; }
        memcpy(parsed[j].id, idc, idlen); parsed[j].id[idlen] = 0;
        parsed[j].idlen = idlen;
        JS_FreeCString(ctx, idc);
        JS_FreeValue(ctx, idv);
        JSValue delv = JS_GetPropertyStr(ctx, item, "delete");
        parsed[j].del = JS_ToBool(ctx, delv) > 0;
        JS_FreeValue(ctx, delv);
        if (!parsed[j].del) {
            const char *keys[4] = {"x", "y", "width", "height"};
            double *vals[4] = {&parsed[j].x, &parsed[j].y, &parsed[j].w, &parsed[j].h};
            for (int k = 0; k < 4 && ok; k++) {
                JSValue fv = JS_GetPropertyStr(ctx, item, keys[k]);
                if (JS_ToFloat64(ctx, vals[k], fv) != 0) ok = 0;
                JS_FreeValue(ctx, fv);
            }
        }
        JS_FreeValue(ctx, item);
    }
    size_t root = ws(raw_text, n, 0);
    size_t nodes_s = 0, nodes_e = 0;
    if (ok && !find_field(raw_text, root, n, "nodes", 5, &nodes_s, &nodes_e)) ok = 0;
    if (ok && (nodes_s >= nodes_e || raw_text[nodes_s] != '[' || raw_text[nodes_e - 1] != ']')) ok = 0;
    if (ok) {
        if (!cbuf_put(&out, raw_text, nodes_s + 1)) ok = 0;
        size_t i = nodes_s + 1;
        size_t content_end = nodes_e - 1;
        int first_keep = 1;
        while (ok) {
            i = ws(raw_text, content_end, i);
            if (i >= content_end) break;
            if (raw_text[i] == ',') { i++; continue; }
            size_t vs = i;
            size_t ve = value_end(raw_text, content_end, i);
            if (ve <= vs || ve > content_end) { ok = 0; break; }
            COp *match = NULL;
            if (raw_text[vs] == '{') {
                size_t ids = 0, ide = 0;
                if (find_field(raw_text, vs, ve, "id", 2, &ids, &ide)) {
                    size_t ilen = ide - ids;
                    char *idbuf = malloc(ilen + 1);
                    if (idbuf) {
                        memcpy(idbuf, raw_text + ids, ilen); idbuf[ilen] = 0;
                        JSValue idv = JS_ParseJSON(ctx, idbuf, ilen, "id");
                        free(idbuf);
                        size_t idlen = 0;
                        const char *idc = JS_ToCStringLen(ctx, &idlen, idv);
                        if (idc) {
                            for (uint32_t j = 0; j < op_count; j++) {
                                if (parsed[j].idlen == idlen && memcmp(parsed[j].id, idc, idlen) == 0) { match = &parsed[j]; break; }
                            }
                            JS_FreeCString(ctx, idc);
                        }
                        JS_FreeValue(ctx, idv);
                    }
                }
            }
            if (!match || !match->del) {
                if (!first_keep && !cbuf_put(&out, ",", 1)) { ok = 0; break; }
                first_keep = 0;
                if (match) {
                    if (!append_patched(&out, raw_text, ve, vs, match)) { ok = 0; break; }
                } else {
                    if (!cbuf_put(&out, raw_text + vs, ve - vs)) { ok = 0; break; }
                }
            }
            i = ve;
        }
        if (ok) ok = cbuf_put(&out, "]", 1) && cbuf_put(&out, raw_text + nodes_e, n - nodes_e);
    }
    for (uint32_t j = 0; ok && j < op_count; j++) {
        if (parsed[j].del) {
            ok = prune_edges(ctx, rawv, &out, parsed, op_count);
            break;
        }
    }
    if (ok && out.p) {
        result = out.p; result_len = out.len; out.p = NULL;
    } else {
        free(out.p);
    }
cleanup:
    if (parsed) {
        for (uint32_t j = 0; j < op_count; j++) free(parsed[j].id);
        free(parsed);
    }
    free(raw_text);
    free(ops_text);
    JS_FreeValue(ctx, rawv);
    JS_FreeValue(ctx, opsv);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return result ? 0 : -1;
}


#if defined(__linux__)
static xcb_connection_t *cur_conn;
static xcb_window_t cur_win;
static xcb_font_t cur_font;
static xcb_cursor_t cur_cursors[7];
static int cur_cur_kind = -1;

static int x11_get_u32_prop(xcb_connection_t *c, xcb_window_t w, xcb_atom_t atom, uint32_t *out) {
    xcb_get_property_cookie_t ck = xcb_get_property(c, 0, w, atom, XCB_ATOM_CARDINAL, 0, 1);
    xcb_get_property_reply_t *r = xcb_get_property_reply(c, ck, NULL);
    if (!r) return 0;
    int ok = 0;
    if (xcb_get_property_value_length(r) >= 4 && r->format == 32) {
        uint32_t *v = (uint32_t *)xcb_get_property_value(r);
        *out = v[0];
        ok = 1;
    }
    free(r);
    return ok;
}
static xcb_window_t x11_find_pid_window(xcb_connection_t *c, xcb_window_t win, uint32_t pid, xcb_atom_t atom, int depth) {
    uint32_t got = 0;
    if (x11_get_u32_prop(c, win, atom, &got) && got == pid) return win;
    if (depth <= 0) return 0;
    xcb_query_tree_cookie_t ck = xcb_query_tree(c, win);
    xcb_query_tree_reply_t *r = xcb_query_tree_reply(c, ck, NULL);
    if (!r) return 0;
    xcb_window_t *kids = xcb_query_tree_children(r);
    int n = xcb_query_tree_children_length(r);
    xcb_window_t found = 0;
    for (int i = 0; i < n && !found; i++) found = x11_find_pid_window(c, kids[i], pid, atom, depth - 1);
    free(r);
    return found;
}
static int x11_cursor_glyph_of(int kind) {
    switch (kind) {
        case 1: return 60;   /* hand2 */
        case 2: return 152;  /* xterm */
        case 3: return 108;  /* sb_h_double_arrow */
        case 4: return 116;  /* sb_v_double_arrow */
        case 5: return 134;  /* top_left_corner: NW-SE */
        case 6: return 136;  /* top_right_corner: NE-SW */
        default: return 0;
    }
}
int32_t bv_canvas_cursor(int32_t kind) {
    if (kind < 0 || kind > 6) return -1;
    if (!cur_conn) {
        cur_conn = xcb_connect(NULL, NULL);
        if (!cur_conn || xcb_connection_has_error(cur_conn)) { cur_conn = NULL; return -1; }
        xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(cur_conn)).data;
        if (!scr) return -1;
        xcb_intern_atom_cookie_t ac = xcb_intern_atom(cur_conn, 0, 11, "_NET_WM_PID");
        xcb_intern_atom_reply_t *ar = xcb_intern_atom_reply(cur_conn, ac, NULL);
        if (!ar) return -1;
        xcb_atom_t atom = ar->atom;
        free(ar);
        cur_win = x11_find_pid_window(cur_conn, scr->root, (uint32_t)getpid(), atom, 4);
        if (!cur_win) return -1;
        xcb_font_t font = xcb_generate_id(cur_conn);
        xcb_void_cookie_t fc = xcb_open_font_checked(cur_conn, font, 6, "cursor");
        xcb_generic_error_t *fe = xcb_request_check(cur_conn, fc);
        int fe_fail = fe != NULL;
        free(fe);
        if (fe_fail) return -1;
        cur_font = font;
        for (int i = 0; i < 7; i++) cur_cursors[i] = XCB_CURSOR_NONE;
    }
    if (cur_cur_kind == kind) return 0;
    xcb_cursor_t cid = XCB_CURSOR_NONE;
    if (kind != 0) {
        cid = cur_cursors[kind];
        if (cid == XCB_CURSOR_NONE) {
            int glyph = x11_cursor_glyph_of(kind);
            if (!glyph) return -1;
            cid = xcb_generate_id(cur_conn);
            xcb_void_cookie_t cc = xcb_create_glyph_cursor_checked(
                cur_conn, cid, cur_font, cur_font,
                (uint16_t)glyph, (uint16_t)(glyph + 1), 0, 0, 0, 0xFFFF, 0xFFFF, 0xFFFF);
            xcb_generic_error_t *ce = xcb_request_check(cur_conn, cc);
            int ce_fail = ce != NULL;
            free(ce);
            if (ce_fail) return -1;
            cur_cursors[kind] = cid;
        }
    }
    uint32_t val = cid;
    xcb_void_cookie_t ch = xcb_change_window_attributes_checked(cur_conn, cur_win, XCB_CW_CURSOR, &val);
    xcb_generic_error_t *che = xcb_request_check(cur_conn, ch);
    int che_fail = che != NULL;
    free(che);
    if (che_fail) return -1;
    xcb_flush(cur_conn);
    cur_cur_kind = kind;
    return 0;
}
#else
int32_t bv_canvas_cursor(int32_t kind) { (void)kind; return -1; }
#endif

uint64_t bv_canvas_result_len(void) { return result_len; }
uint64_t bv_canvas_result(uint8_t *out, size_t cap) {
    if (cap < result_len) return 0;
    memcpy(out, result, result_len);
    return result_len;
}

/* Linux's desktop host currently has no image clipboard API. Use the desktop's
 * clipboard utility as a bounded fallback; native hosts use ui.desktop instead. */
int32_t bv_canvas_clipboard(void) {
    free(result); result = NULL; result_len = 0;
#if defined(__linux__)
    const char *wayland = getenv("WAYLAND_DISPLAY");
    const char *command = wayland && *wayland
        ? "timeout 3s wl-paste --no-newline --type image/png 2>/dev/null"
        : "timeout 3s xclip -selection clipboard -target image/png -out 2>/dev/null";
    FILE *f = popen(command, "r");
    if (!f) return -1;
    const size_t limit = 32u * 1024u * 1024u;
    size_t cap = 65536;
    result = malloc(cap);
    if (!result) { pclose(f); return -1; }
    while (result_len < limit) {
        if (result_len == cap) {
            size_t next = cap * 2;
            if (next > limit) next = limit;
            char *p = realloc(result, next);
            if (!p) { free(result); result = NULL; result_len = 0; pclose(f); return -1; }
            result = p; cap = next;
        }
        size_t got = fread(result + result_len, 1, cap - result_len, f);
        result_len += got;
        if (!got) break;
    }
    int status = pclose(f);
    if (status != 0 || result_len == 0 || result_len == limit) {
        free(result); result = NULL; result_len = 0; return -1;
    }
    return 0;
#else
    return -1;
#endif
}
