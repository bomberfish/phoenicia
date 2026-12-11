#include "msvc_compat.h"
// Minimal JSON parser for Phoenix view trees.
// Day-1 implementation: uses a simple recursive descent parser.
// Production would use a proper JSON library (cJSON, rapidjson, etc.)

#include "tree_parser.h"
#include "props.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    const char *data;
    int pos;
    int len;
} parser_t;

static void skip_ws(parser_t *p)
{
    while (p->pos < p->len && isspace((unsigned char)p->data[p->pos]))
        p->pos++;
}

static int peek(parser_t *p)
{
    skip_ws(p);
    if (p->pos >= p->len) return -1;
    return p->data[p->pos];
}

static int consume(parser_t *p, char c)
{
    skip_ws(p);
    if (p->pos < p->len && p->data[p->pos] == c) {
        p->pos++;
        return 1;
    }
    return 0;
}

// Parse a JSON string value. Returns a malloc'd string or NULL.
static char *parse_string(parser_t *p)
{
    skip_ws(p);
    if (p->pos >= p->len || p->data[p->pos] != '"') return NULL;
    p->pos++;

    int start = p->pos;
    while (p->pos < p->len && p->data[p->pos] != '"') {
        if (p->data[p->pos] == '\\') p->pos++; // skip escape
        p->pos++;
    }
    int slen = p->pos - start;
    if (p->pos < p->len) p->pos++; // skip closing quote

    char *s = (char *)malloc(slen + 1);
    if (!s) return NULL;

    // Simple copy with escape handling
    int j = 0;
    for (int i = start; i < start + slen && j < slen; i++) {
        if (p->data[i] == '\\' && i + 1 < start + slen) {
            i++;
            switch (p->data[i]) {
            case 'n': s[j++] = '\n'; break;
            case 't': s[j++] = '\t'; break;
            case 'r': s[j++] = '\r'; break;
            case '"': s[j++] = '"'; break;
            case '\\': s[j++] = '\\'; break;
            default: s[j++] = p->data[i]; break;
            }
        } else {
            s[j++] = p->data[i];
        }
    }
    s[j] = '\0';
    return s;
}

static double parse_number(parser_t *p)
{
    skip_ws(p);
    int start = p->pos;
    if (p->pos < p->len && (p->data[p->pos] == '-' || p->data[p->pos] == '+'))
        p->pos++;
    while (p->pos < p->len && (isdigit((unsigned char)p->data[p->pos]) ||
           p->data[p->pos] == '.' || p->data[p->pos] == 'e' || p->data[p->pos] == 'E' ||
           p->data[p->pos] == '+' || p->data[p->pos] == '-'))
        p->pos++;
    char buf[64];
    int nlen = p->pos - start;
    if (nlen >= (int)sizeof(buf)) nlen = (int)sizeof(buf) - 1;
    memcpy(buf, &p->data[start], nlen);
    buf[nlen] = '\0';
    return atof(buf);
}

// Skip a JSON value (for props we don't understand)
static void skip_value(parser_t *p)
{
    skip_ws(p);
    if (p->pos >= p->len) return;

    char c = p->data[p->pos];
    if (c == '"') {
        char *s = parse_string(p);
        free(s);
    } else if (c == '{') {
        p->pos++;
        while (peek(p) != '}' && p->pos < p->len) {
            char *key = parse_string(p);
            free(key);
            consume(p, ':');
            skip_value(p);
            consume(p, ',');
        }
        consume(p, '}');
    } else if (c == '[') {
        p->pos++;
        while (peek(p) != ']' && p->pos < p->len) {
            skip_value(p);
            consume(p, ',');
        }
        consume(p, ']');
    } else if (c == 't' || c == 'f') {
        while (p->pos < p->len && isalpha((unsigned char)p->data[p->pos]))
            p->pos++;
    } else if (c == 'n') {
        while (p->pos < p->len && isalpha((unsigned char)p->data[p->pos]))
            p->pos++;
    } else {
        parse_number(p);
    }
}

static void parse_props(parser_t *p, view_node_t *node)
{
    if (!consume(p, '{')) return;

    while (peek(p) != '}' && p->pos < p->len) {
        char *key = parse_string(p);
        if (!key) break;
        consume(p, ':');

        prop_type_t ptype = prop_classify(key);

        if (ptype == PROP_RECT && peek(p) == '[') {
            // Parse [l, t, r, b]
            p->pos++;
            double l = parse_number(p); consume(p, ',');
            double t = parse_number(p); consume(p, ',');
            double r = parse_number(p); consume(p, ',');
            double b = parse_number(p);
            consume(p, ']');
            view_node_set_prop_rect(node, key, l, t, r, b);
        } else if (ptype == PROP_FLOAT) {
            double v = parse_number(p);
            view_node_set_prop_float(node, key, v);
        } else if (ptype == PROP_COLOR) {
            // Color comes as a signed or unsigned integer
            double v = parse_number(p);
            view_node_set_prop_color(node, key, (unsigned int)(long long)v);
        } else if (ptype == PROP_INT) {
            double v = parse_number(p);
            view_node_set_prop_int(node, key, (int)v);
        } else if (ptype == PROP_BOOL) {
            skip_ws(p);
            if (p->data[p->pos] == 't') {
                view_node_set_prop_bool(node, key, 1);
                while (p->pos < p->len && isalpha((unsigned char)p->data[p->pos])) p->pos++;
            } else if (p->data[p->pos] == 'f') {
                view_node_set_prop_bool(node, key, 0);
                while (p->pos < p->len && isalpha((unsigned char)p->data[p->pos])) p->pos++;
            } else {
                double v = parse_number(p);
                view_node_set_prop_bool(node, key, v != 0);
            }
        } else {
            // String or unknown — try string first, then skip
            skip_ws(p);
            if (peek(p) == '"') {
                char *val = parse_string(p);
                if (val) {
                    view_node_set_prop_string(node, key, val);
                    free(val);
                }
            } else {
                skip_value(p);
            }
        }

        free(key);
        consume(p, ',');
    }

    consume(p, '}');
}

static view_node_t *parse_node(parser_t *p);

static void parse_children(parser_t *p, view_node_t *parent)
{
    if (!consume(p, '[')) return;

    while (peek(p) != ']' && p->pos < p->len) {
        view_node_t *child = parse_node(p);
        if (child)
            view_node_add_child(parent, child);
        consume(p, ',');
    }

    consume(p, ']');
}

static view_node_t *parse_node(parser_t *p)
{
    if (!consume(p, '{')) return NULL;

    char *kind_str = NULL;
    char *key_str = NULL;
    view_node_t *node = NULL;
    int had_props = 0;
    int had_children = 0;

    // First pass: find kind and key
    int save_pos = p->pos;

    while (peek(p) != '}' && p->pos < p->len) {
        char *field = parse_string(p);
        if (!field) break;
        consume(p, ':');

        if (strcmp(field, "kind") == 0) {
            kind_str = parse_string(p);
        } else if (strcmp(field, "key") == 0) {
            key_str = parse_string(p);
        } else {
            skip_value(p);
        }
        free(field);
        consume(p, ',');
    }

    if (!kind_str) {
        free(key_str);
        consume(p, '}');
        return NULL;
    }

    viewkind_t kind = viewkind_from_string(kind_str);
    node = view_node_create(kind, key_str);
    free(kind_str);
    free(key_str);

    if (!node) {
        consume(p, '}');
        return NULL;
    }

    // Second pass: parse props and children
    p->pos = save_pos;

    while (peek(p) != '}' && p->pos < p->len) {
        char *field = parse_string(p);
        if (!field) break;
        consume(p, ':');

        if (strcmp(field, "props") == 0) {
            parse_props(p, node);
            had_props = 1;
        } else if (strcmp(field, "children") == 0) {
            parse_children(p, node);
            had_children = 1;
        } else {
            skip_value(p);
        }
        free(field);
        consume(p, ',');
    }

    consume(p, '}');
    return node;
}

view_node_t *tree_parse(const char *json, int len)
{
    if (!json || len <= 0) return NULL;
    parser_t p = { json, 0, len };
    return parse_node(&p);
}

int tree_diff(view_node_t *old_tree, view_node_t *new_tree)
{
    // Day-1: always report as different, forcing full re-render.
    // A proper diff would compare keys and props recursively.
    (void)old_tree;
    (void)new_tree;
    return 1;
}
