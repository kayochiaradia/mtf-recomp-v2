// The settings file's format: the subset of TOML 1.0 the settings need, read line by line, and the text writer.
// doc: docs/dev/reference/settings.md#the-file-format
// Hand-written rather than a TOML library: the file holds a few dozen `key = value` lines, and the subset (bare or
// quoted keys, basic and literal strings, integers, true/false, one level of [tables], comments) is all a player or the
// RecompLauncher writes there. What the subset leaves out is reported line by line, never guessed at.
#include "cfg_file.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_ws(char c) { return c == ' ' || c == '\t'; }
static int is_bare(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
static const char *skip_ws(const char *p) {
    while (is_ws(*p)) p++;
    return p;
}

int cfg_toml_bare_key(const char *key) {
    if (!*key) return 0;
    for (; *key; key++)
        if (!is_bare(*key)) return 0;
    return 1;
}

static size_t put_utf8(char *out, uint32_t cp) {
    if (cp < 0x80) return out[0] = (char)cp, 1;
    if (cp < 0x800) return out[0] = (char)(0xc0 | cp >> 6), out[1] = (char)(0x80 | (cp & 0x3f)), 2;
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | cp >> 12), out[1] = (char)(0x80 | ((cp >> 6) & 0x3f)), out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | cp >> 18), out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f)), out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

static int hex_digits(const char *p, int n, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return 1;
}

// A quoted string at p ('"' or '\''), unescaped into out (never longer than the source). Returns the character after
// the closing quote, NULL with why on an error.
static const char *read_string(const char *p, char *out, const char **why) {
    char q = *p++;
    if (p[0] == q && p[1] == q) return *why = "multi-line strings are not in the subset", NULL;
    size_t n = 0;
    for (;;) {
        unsigned char c = (unsigned char)*p;
        if (!c) return *why = "the string has no closing quote", NULL;
        if (c == (unsigned char)q) break;
        if ((c < 0x20 && c != '\t') || c == 0x7f) return *why = "a control character in a string (write it escaped)", NULL;
        if (c != '\\' || q == '\'') {
            out[n++] = (char)c, p++;
            continue;
        }
        char e = p[1];
        const char *simple = strchr("btnfr\"\\", e);
        if (e && simple) {
            static const char REAL[] = "\b\t\n\f\r\"\\";
            out[n++] = REAL[simple - "btnfr\"\\"], p += 2;
            continue;
        }
        int digits = e == 'u' ? 4 : e == 'U' ? 8 : 0;
        uint32_t cp;
        if (!digits || !hex_digits(p + 2, digits, &cp) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return *why = "an escape TOML does not have (\\b \\t \\n \\f \\r \\\" \\\\ \\uXXXX \\UXXXXXXXX)", NULL;
        n += put_utf8(out + n, cp), p += 2 + digits;
    }
    out[n] = 0;
    return p + 1;
}

// An integer as TOML writes one in decimal: an optional sign, no leading zero, '_' only between digits.
static const char *read_int(const char *p, char *digits, long long *out, const char **why) {
    int neg = *p == '-';
    if (*p == '+' || *p == '-') p++;
    if (*p < '0' || *p > '9') return *why = "only strings, integers and true/false are in the subset", NULL;
    if (*p == '0' && (p[1] >= '0' && p[1] <= '9')) return *why = "an integer with a leading zero", NULL;
    unsigned long long v = 0, limit = neg ? (unsigned long long)LLONG_MAX + 1 : (unsigned long long)LLONG_MAX;
    size_t n = 0;
    if (neg) digits[n++] = '-';
    for (; (*p >= '0' && *p <= '9') || *p == '_'; p++) {
        if (*p == '_') {
            if (!(p[1] >= '0' && p[1] <= '9') || !(p[-1] >= '0' && p[-1] <= '9'))
                return *why = "'_' in an integer goes only between two digits", NULL;
            continue;
        }
        unsigned d = (unsigned)(*p - '0');
        if (v > (limit - d) / 10) return *why = "the integer is too large", NULL;
        v = v * 10 + d;
        digits[n++] = *p;
    }
    if (*p == '.' || *p == 'e' || *p == 'E' || *p == 'x' || *p == 'o' || *p == 'b' || *p == ':' || *p == '-')
        return *why = "only decimal integers are in the subset (no floats, dates, hex)", NULL;
    digits[n] = 0;
    *out = neg ? (long long)(0 - v) : (long long)v;
    return p;
}

// A key at p: bare, or a basic or literal string. Returns the character after it, NULL with why.
static const char *read_key(const char *p, char *out, const char **why) {
    if (*p == '"' || *p == '\'') {
        const char *e = read_string(p, out, why);
        if (e && !*out) return *why = "an empty key", NULL;
        return e;
    }
    size_t n = 0;
    while (is_bare(*p)) out[n++] = *p++;
    out[n] = 0;
    if (!n) return *why = "not a key = value line, a [table] or a comment", NULL;
    return p;
}

static const char *after_value(const char *p, const char **why) {
    p = skip_ws(p);
    if (*p && *p != '#') return *why = "text after the value", NULL;
    return p;
}

typedef struct {
    const CfgTomlSink *sink;
    char table[256];
} Parse;

static void parse_line(Parse *ps, int lineno, char *line) {
    const CfgTomlSink *k = ps->sink;
    const char *why = NULL, *p = skip_ws(line);
    if (!*p || *p == '#') return;
    size_t len = strlen(line);
    char *key = malloc(len + 1), *val = malloc(len + 1), *digits = malloc(len + 2);
    if (!key || !val || !digits) {
        why = "out of memory";
        goto bad;
    }
    if (*p == '[') {
        if (p[1] == '[') {
            why = "arrays of tables ([[...]]) are not in the subset";
            goto bad;
        }
        p = read_key(skip_ws(p + 1), key, &why);
        if (!p) goto bad;
        p = skip_ws(p);
        if (*p == '.') {
            why = "nested tables ([a.b]) are not in the subset";
            goto bad;
        }
        if (*p != ']') {
            why = "a table header without its ']'";
            goto bad;
        }
        if (!after_value(p + 1, &why)) goto bad;
        snprintf(ps->table, sizeof ps->table, "%s", key);
        if (k->table) k->table(k->ctx, lineno, key, line);
        goto done;
    }
    p = read_key(p, key, &why);
    if (!p) goto bad;
    p = skip_ws(p);
    if (*p == '.') {
        why = "dotted keys (a.b = ...) are not in the subset";
        goto bad;
    }
    if (*p != '=') {
        why = "a key without '= value'";
        goto bad;
    }
    p = skip_ws(p + 1);
    CfgTomlEntry e = {lineno, ps->table, key, CFG_TOML_STRING, val, 0, line};
    if (*p == '"' || *p == '\'') {
        p = read_string(p, val, &why);
    } else if (!strncmp(p, "true", 4) || !strncmp(p, "false", 5)) {
        e.type = CFG_TOML_BOOL;
        e.num = p[0] == 't';
        snprintf(val, len + 1, "%d", (int)e.num);
        p += e.num ? 4 : 5;
    } else {
        e.type = CFG_TOML_INT;
        p = read_int(p, digits, &e.num, &why);
        e.text = digits;
    }
    if (!p || !after_value(p, &why)) goto bad;
    if (k->entry) k->entry(k->ctx, &e);
    goto done;
bad:
    if (k->bad) k->bad(k->ctx, lineno, ps->table, line, why);
done:
    free(key), free(val), free(digits);
}

void cfg_toml_parse(const char *text, size_t n, const CfgTomlSink *sink) {
    Parse ps = {sink, ""};
    size_t i = 0;
    if (n >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) i = 3;
    for (int lineno = 1; i < n; lineno++) {
        size_t end = i;
        while (end < n && text[end] != '\n') end++;
        size_t len = end - i;
        if (len && text[i + len - 1] == '\r') len--;
        char *line = malloc(len + 1);
        if (!line) {
            if (sink->bad) sink->bad(sink->ctx, lineno, ps.table, "", "out of memory");
            return;
        }
        memcpy(line, text + i, len);
        line[len] = 0;
        if (memchr(line, 0, len)) {
            if (sink->bad) sink->bad(sink->ctx, lineno, ps.table, "", "a NUL byte (not a text file)");
        } else {
            parse_line(&ps, lineno, line);
        }
        free(line);
        i = end + 1;
    }
}

void cfg_text_addn(CfgText *t, const char *s, size_t n) {
    if (t->failed) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 1024;
        while (cap < t->n + n + 1) cap *= 2;
        char *p = realloc(t->p, cap);
        if (!p) {
            t->failed = 1;
            return;
        }
        t->p = p, t->cap = cap;
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}

void cfg_text_add(CfgText *t, const char *s) { cfg_text_addn(t, s, strlen(s)); }

void cfg_text_free(CfgText *t) {
    free(t->p);
    *t = (CfgText){0};
}

void cfg_text_add_quoted(CfgText *t, const char *s) {
    cfg_text_add(t, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        if (c == '"' || c == '\\') {
            esc[0] = '\\', esc[1] = (char)c;
            cfg_text_addn(t, esc, 2);
        } else if (c < 0x20 || c == 0x7f) {
            snprintf(esc, sizeof esc, "\\u%04x", c);
            cfg_text_add(t, esc);
        } else {
            cfg_text_addn(t, s, 1);
        }
    }
    cfg_text_add(t, "\"");
}
