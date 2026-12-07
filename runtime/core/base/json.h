// A small JSON reader: the whole document parsed into a tree, for files this project writes itself (the shader
// interface descriptions, sm86-interface.md). doc: docs/dev/reference/vk-shaders.md#interface-files
#pragma once
#include <stddef.h>

typedef enum { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonKind;
typedef struct Json {
    JsonKind kind;
    const char *key;          // the member's name inside an object, else NULL
    const char *str;          // JSON_STRING
    double num;               // JSON_NUMBER
    struct Json *child, *next;   // arrays and objects: the first element; every node: the next sibling
} Json;

// Parses text (n bytes); NULL with why filled on a syntax error. One allocation: json_free frees all of it.
Json *json_parse(const char *text, size_t n, char *why, size_t cap);
void json_free(Json *root);
const Json *json_get(const Json *obj, const char *key);   // NULL when absent or obj is not an object
long json_int(const Json *obj, const char *key, long dflt);
const char *json_str(const Json *obj, const char *key);  // NULL when absent or not a string
int json_bool(const Json *obj, const char *key);         // 1 only for true
