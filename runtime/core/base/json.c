// A small JSON reader (json.h). Strings keep their escapes resolved except \u, which becomes '?' (the project's own
// files are ASCII). Depth is bounded by the C stack only through nesting, which these files keep shallow.
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p, *end, *start;
    char *arena;              // nodes and strings, bump-allocated
    size_t used, cap;
    char *why;
    size_t why_cap;
    int failed;
} P;

static void *take(P *p, size_t n) {
    n = (n + 7) & ~(size_t)7;
    if (p->used + n > p->cap) {
        p->failed = 1;
        return NULL;
    }
    void *r = p->arena + p->used;
    p->used += n;
    return r;
}

static void fail(P *p, const char *what) {
    if (!p->failed) snprintf(p->why, p->why_cap, "%s at byte %td", what, p->p - p->start);
    p->failed = 1;
}

static void ws(P *p) {
    while (p->p < p->end && (*p->p == ' ' || *p->p == '\n' || *p->p == '\r' || *p->p == '\t')) p->p++;
}

static const char *string(P *p) {
    if (p->p >= p->end || *p->p != '"') return fail(p, "a string expected"), NULL;
    p->p++;
    const char *s = p->p;
    size_t n = 0;
    while (s + n < p->end && s[n] != '"') n += s[n] == '\\' ? 2 : 1;
    char *o = take(p, n + 1);
    if (!o) return fail(p, "out of memory"), NULL;
    size_t k = 0;
    while (p->p < p->end && *p->p != '"') {
        char c = *p->p++;
        if (c == '\\' && p->p < p->end) {
            c = *p->p++;
            c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            if (c == 'u') c = '?', p->p += 4;
        }
        o[k++] = c;
    }
    o[k] = 0;
    if (p->p >= p->end) return fail(p, "an unterminated string"), NULL;
    p->p++;
    return o;
}

static Json *value(P *p);

static Json *container(P *p, Json *j, char close, int object) {
    p->p++;
    Json **tail = &j->child;
    ws(p);
    if (p->p < p->end && *p->p == close) return p->p++, j;
    for (;;) {
        ws(p);
        const char *key = NULL;
        if (object) {
            key = string(p);
            ws(p);
            if (p->failed || p->p >= p->end || *p->p++ != ':') return fail(p, "':' expected"), NULL;
        }
        Json *v = value(p);
        if (!v) return NULL;
        v->key = key, *tail = v, tail = &v->next;
        ws(p);
        if (p->p < p->end && *p->p == ',') {
            p->p++;
            continue;
        }
        if (p->p < p->end && *p->p == close) return p->p++, j;
        return fail(p, "',' or a closing bracket expected"), NULL;
    }
}

static Json *value(P *p) {
    ws(p);
    Json *j = take(p, sizeof *j);
    if (!j) return fail(p, "out of memory"), NULL;
    memset(j, 0, sizeof *j);
    if (p->p >= p->end) return fail(p, "a value expected"), NULL;
    char c = *p->p;
    if (c == '{') return j->kind = JSON_OBJECT, container(p, j, '}', 1);
    if (c == '[') return j->kind = JSON_ARRAY, container(p, j, ']', 0);
    if (c == '"') return j->kind = JSON_STRING, (j->str = string(p)) ? j : NULL;
    static const struct { const char *w; JsonKind k; } W[] = {{"null", JSON_NULL}, {"true", JSON_TRUE}, {"false", JSON_FALSE}};
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(W[i].w);
        if ((size_t)(p->end - p->p) >= n && !memcmp(p->p, W[i].w, n)) return p->p += n, j->kind = W[i].k, j;
    }
    char buf[64];
    size_t n = 0;
    while (p->p + n < p->end && n < sizeof buf - 1 && strchr("+-0123456789.eE", p->p[n])) buf[n] = p->p[n], n++;
    if (!n) return fail(p, "an unexpected character"), NULL;
    buf[n] = 0;
    j->kind = JSON_NUMBER, j->num = strtod(buf, NULL);
    p->p += n;
    return j;
}

Json *json_parse(const char *text, size_t n, char *why, size_t cap) {
    P p = {text, text + n, text, NULL, 0, n * 2 + 4096, why, cap, 0};
    p.cap += (n / 2 + 64) * sizeof(Json);   // every value is at least two bytes of text
    if (!(p.arena = malloc(p.cap))) return snprintf(why, cap, "out of memory"), NULL;
    Json *root = value(&p);
    if (!root || p.failed) {
        free(p.arena);
        return NULL;
    }
    return root;   // the arena starts with root: json_free(root) frees it
}

void json_free(Json *root) { free(root); }

const Json *json_get(const Json *o, const char *key) {
    if (!o || o->kind != JSON_OBJECT) return NULL;
    for (const Json *c = o->child; c; c = c->next)
        if (c->key && !strcmp(c->key, key)) return c;
    return NULL;
}

long json_int(const Json *o, const char *key, long dflt) {
    const Json *v = json_get(o, key);
    return v && v->kind == JSON_NUMBER ? (long)v->num : dflt;
}

const char *json_str(const Json *o, const char *key) {
    const Json *v = json_get(o, key);
    return v && v->kind == JSON_STRING ? v->str : NULL;
}

int json_bool(const Json *o, const char *key) {
    const Json *v = json_get(o, key);
    return v && v->kind == JSON_TRUE;
}
