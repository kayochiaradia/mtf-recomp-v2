// The settings file's format: a subset of TOML 1.0, read line by line and written back.
// doc: docs/dev/reference/settings.md#the-file-format
#pragma once
#include <stddef.h>

typedef enum { CFG_TOML_STRING, CFG_TOML_INT, CFG_TOML_BOOL } CfgTomlType;

// One `key = value` line. text: the string unescaped, the integer's digits, or "1"/"0" for true/false.
typedef struct {
    int line;
    const char *table;   // the [table] it is under; "" at the top
    const char *key;
    CfgTomlType type;
    const char *text;
    long long num;       // CFG_TOML_INT, CFG_TOML_BOOL
    const char *raw;     // the line as written, without its line break
} CfgTomlEntry;

typedef struct {
    void (*entry)(void *ctx, const CfgTomlEntry *e);
    void (*table)(void *ctx, int line, const char *name, const char *raw);   // a [name] header
    // A line that is not blank, a comment, a header or a key = value of the subset; why says what is wrong.
    void (*bad)(void *ctx, int line, const char *table, const char *raw, const char *why);
    void *ctx;
} CfgTomlSink;

// Reads text (UTF-8, n bytes, a byte-order mark skipped; LF or CRLF) and calls the sink for each line in order.
void cfg_toml_parse(const char *text, size_t n, const CfgTomlSink *sink);
// 1 when key can be written bare (letters, digits, '-' and '_'); else it must be quoted.
int cfg_toml_bare_key(const char *key);

// A growing text, for writing the file. On running out of memory failed is set and further adds do nothing.
typedef struct {
    char *p;
    size_t n, cap;
    int failed;
} CfgText;
void cfg_text_add(CfgText *t, const char *s);
void cfg_text_addn(CfgText *t, const char *s, size_t n);
void cfg_text_free(CfgText *t);
// s as a TOML basic string: quoted, with \" \\ and control characters escaped.
void cfg_text_add_quoted(CfgText *t, const char *s);
