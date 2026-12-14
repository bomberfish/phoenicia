#include "msvc_compat.h"
/*
 * view_tree.c — In-memory view tree from Phoenix ops batches.
 *
 * Maintains a hash table of ViewNodes keyed by int32_t id.
 * Ops are walked via wire_walk_ops() and applied to the tree:
 *   CREATE(1): insert node with kind, props, children
 *   UPDATE(2): merge new props into existing node
 *   CHILDREN(3): replace children list
 *   DELETE(4): remove node and unlink from all parents
 *   ROOT(5): set root node id
 *   FOCUS(6): set focused node id
 *   REQUESTFRAME(8): signal frame request
 *   CHILDEDITS(10): splice children (keep/delete/insert)
 */
#include "view_tree.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* The nodes, by id: open addressing with linear probing over pointers to
 * the nodes, so a node keeps its address for as long as it lives.  A
 * removal shifts the entries behind it back instead of leaving a
 * tombstone: ids come and go by the thousand as screens and rows are made
 * and dropped, and with tombstones every slot was soon one, a lookup that
 * missed walked the whole table and so did every insert.  The table
 * doubles when it is half full. */
typedef struct {
    ViewNode  node;
} HtSlot;

static HtSlot **s_tab;
static uint32_t s_cap;             /* a power of two, or 0 */
static uint32_t s_used;
static int32_t  s_root;
static int32_t  s_focused;
static int       s_node_count;
static int       s_frame_requested;
static int32_t   s_focus_request;
static uint32_t  s_rev;            /* source of gen / props_rev / children_rev */

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION s_lock;
static CRITICAL_SECTION s_pend_lock;    /* the list of what waited (below) */
static volatile LONG    s_lock_state;   /* 0 none, 1 being made, 2 ready */
static void lock_ready(void)
{
    if (s_lock_state == 2) return;
    if (InterlockedCompareExchange(&s_lock_state, 1, 0) == 0) {
        InitializeCriticalSectionEx(&s_lock, 0, 0);
        InitializeCriticalSectionEx(&s_pend_lock, 0, 0);
        InterlockedExchange(&s_lock_state, 2);
    } else {
        while (s_lock_state != 2) { /* spin: the other thread is a few instructions away */ }
    }
}

/*
 * The host thread never waits for the UI thread.  The renderer holds the
 * lock for a whole render pass, tens of milliseconds of XAML work when a
 * screen changes, and an ops batch or a frame's motion writes that came
 * then used to wait it out: the guest's thread, its frame clock and every
 * animation stood still for as long as the UI was busy.  Now what cannot
 * have the lock at once is copied, in order, onto a list, and whoever next
 * holds the lock (the renderer as it starts its pass, or the host at its
 * next batch) applies the list before anything else.  The renderer is
 * told of the change as before, so a pass that comes after it shows it.
 */
typedef struct Pend {
    struct Pend *next;
    int          kind;          /* 1 ops batch, 2 motion writes (triples) */
    size_t       len;           /* bytes */
    uint8_t      data[1];
} Pend;
static Pend *s_pend_head, *s_pend_tail;
static int   s_depth;           /* of the tree lock, by its holder */
static int   s_draining;
static unsigned long s_deferred, s_deferred_bytes;

static void apply_ops_now(const uint8_t *batch, size_t len);
static void motion_writes_now(const int32_t *w, int32_t n);
extern void host_log(const char *msg);

static void pend_drain(void)    /* tree lock held */
{
    if (s_draining) return;
    s_draining = 1;
    for (;;) {
        Pend *p;
        EnterCriticalSection(&s_pend_lock);
        p = s_pend_head;
        s_pend_head = s_pend_tail = NULL;
        LeaveCriticalSection(&s_pend_lock);
        if (!p) break;
        while (p) {
            Pend *next = p->next;
            if (p->kind == 1) apply_ops_now(p->data, p->len);
            else motion_writes_now((const int32_t *)p->data, (int32_t)(p->len / 12));
            free(p);
            p = next;
        }
    }
    s_draining = 0;
}

static int pend_add(int kind, const void *data, size_t len)
{
    Pend *p = (Pend *)malloc(sizeof(Pend) + len);
    if (!p) return 0;
    p->next = NULL;
    p->kind = kind;
    p->len = len;
    memcpy(p->data, data, len);
    EnterCriticalSection(&s_pend_lock);
    if (s_pend_tail) s_pend_tail->next = p; else s_pend_head = p;
    s_pend_tail = p;
    s_deferred++;
    s_deferred_bytes += (unsigned long)len;
    LeaveCriticalSection(&s_pend_lock);
    if (s_deferred == 1 || s_deferred % 1000 == 0) {
        char lb[160];
        snprintf(lb, sizeof(lb), "[view_tree] %lu writes (%lu KB) have not waited for a render pass",
                 s_deferred, s_deferred_bytes / 1024);
        host_log(lb);
    }
    return 1;
}

/* The lock if it is free, the list (1) otherwise; or 0 when there is no
   memory for the list either, and the caller has to wait after all. */
static int lock_or_defer(int kind, const void *data, size_t len)
{
    lock_ready();
    if (TryEnterCriticalSection(&s_lock)) {
        s_depth++;
        pend_drain();
        return 0;
    }
    if (pend_add(kind, data, len)) return 1;
    view_tree_lock();
    return 0;
}

extern const char *volatile g_ui_phase;     /* azimuth.cpp: the stall watch */
extern DWORD g_ui_tid;

void view_tree_lock(void)
{
    lock_ready();
    if (g_ui_tid && GetCurrentThreadId() == g_ui_tid && !TryEnterCriticalSection(&s_lock)) {
        const char *was = g_ui_phase;
        g_ui_phase = "lock-wait";
        EnterCriticalSection(&s_lock);
        g_ui_phase = was;
    } else if (!(g_ui_tid && GetCurrentThreadId() == g_ui_tid)) {
        EnterCriticalSection(&s_lock);
    }
    if (++s_depth == 1) pend_drain();
}

void view_tree_unlock(void)
{
    /* what came while it was held is not left until somebody next asks */
    if (s_depth == 1) pend_drain();
    s_depth--;
    LeaveCriticalSection(&s_lock);
}
#else
void view_tree_lock(void)   { }
void view_tree_unlock(void) { }
#endif

int32_t view_tree_take_focus_request(void)
{
    int32_t id;
    view_tree_lock();
    id = s_focus_request;
    s_focus_request = 0;
    view_tree_unlock();
    return id;
}

/* ---- Hash table ---- */

static uint32_t hash_id(int32_t id)
{
    uint32_t h = (uint32_t)id;
    h ^= h >> 16;
    h *= 0x45d9f3b;
    h ^= h >> 16;
    return h;
}

static HtSlot *ht_find(int32_t id)
{
    uint32_t mask, i;
    if (!s_tab)
        return NULL;
    mask = s_cap - 1;
    for (i = hash_id(id) & mask; s_tab[i]; i = (i + 1) & mask)
        if (s_tab[i]->node.id == id)
            return s_tab[i];
    return NULL;
}

static void arr_free(VtProp *p)
{
    int32_t ai;
    for (ai = 0; ai < p->v.arr.count; ai++)
        free(p->v.arr.strings[ai]);
    free(p->v.arr.strings);
    free(p->v.arr.words);
    for (ai = 0; ai < p->v.arr.nspans; ai++) {
        free(p->v.arr.spans[ai].text);
        free(p->v.arr.spans[ai].link);
    }
    free(p->v.arr.spans);
}

static void obj_free(VtProp *p)
{
    free(p->v.obj.keys);
    free(p->v.obj.nums);
    p->v.obj.keys = NULL;
    p->v.obj.nums = NULL;
    p->v.obj.n = 0;
}

static void node_free_props(ViewNode *n)
{
    int32_t i;
    for (i = 0; i < n->prop_count; i++) {
        if (n->props[i].tag == WV_STR && n->props[i].v.str.data) {
            free(n->props[i].v.str.data);
        } else if (n->props[i].tag == WV_ARR) {
            arr_free(&n->props[i]);
        } else if (n->props[i].tag == WV_OBJ) {
            obj_free(&n->props[i]);
        }
    }
    free(n->props);
    n->props = NULL;
    n->prop_count = 0;
    n->prop_cap = 0;
}

static void node_free(ViewNode *n)
{
    node_free_props(n);
    free(n->children);
    n->children = NULL;
    n->nchildren = 0;
    n->cap_children = 0;
    if (n->force_value.text) {
        free(n->force_value.text);
        n->force_value.text = NULL;
    }
    n->force_value.valid = 0;
    free(n->motion);
    n->motion = NULL;
    n->motion_rev = 0;
    n->motion_dirty = 0;
    /* "touched" stays: a node that is in the list is not put there twice */
}

static int ht_grow(void)
{
    uint32_t cap = s_cap ? s_cap * 2 : 2048, mask = cap - 1, i;
    HtSlot **tab = (HtSlot **)calloc(cap, sizeof(HtSlot *));
    if (!tab)
        return -1;
    for (i = 0; i < s_cap; i++) {
        uint32_t j;
        if (!s_tab[i])
            continue;
        for (j = hash_id(s_tab[i]->node.id) & mask; tab[j]; j = (j + 1) & mask)
            ;
        tab[j] = s_tab[i];
    }
    free(s_tab);
    s_tab = tab;
    s_cap = cap;
    return 0;
}

/* The node for id, emptied if there was one already. */
static HtSlot *ht_insert(int32_t id)
{
    HtSlot *s = ht_find(id);
    uint32_t mask, i;
    if (s) {
        node_free(&s->node);
        return s;
    }
    if ((s_used + 1) * 2 > s_cap && ht_grow() != 0 && s_used + 1 >= s_cap)
        return NULL;
    s = (HtSlot *)calloc(1, sizeof(HtSlot));
    if (!s)
        return NULL;
    s->node.id = id;
    mask = s_cap - 1;
    for (i = hash_id(id) & mask; s_tab[i]; i = (i + 1) & mask)
        ;
    s_tab[i] = s;
    s_used++;
    s_node_count++;
    return s;
}

static void ht_remove(int32_t id)
{
    uint32_t mask, i, j;
    if (!s_tab)
        return;
    mask = s_cap - 1;
    for (i = hash_id(id) & mask; s_tab[i]; i = (i + 1) & mask)
        if (s_tab[i]->node.id == id)
            break;
    if (!s_tab[i])
        return;
    node_free(&s_tab[i]->node);
    free(s_tab[i]);
    /* close the gap: an entry further on moves back into it unless its own
       place lies after the gap */
    for (j = i;;) {
        uint32_t home;
        j = (j + 1) & mask;
        if (!s_tab[j])
            break;
        home = hash_id(s_tab[j]->node.id) & mask;
        if (i <= j ? (i < home && home <= j) : (i < home || home <= j))
            continue;
        s_tab[i] = s_tab[j];
        i = j;
    }
    s_tab[i] = NULL;
    s_used--;
    s_node_count--;
}

/* ---- Who lists whom ----
 * A child's parent, by the child's id, whether or not the child exists yet
 * (a parent may list a node before the node is made).  It is the parent
 * that listed the id last.  With it a removed node leaves its parent's
 * list without a search through every node, and the renderer finds the
 * way from a changed node up to the root. */
typedef struct { int32_t child, parent; } PLink;     /* child 0: free */
static PLink   *s_links;
static uint32_t s_links_cap, s_links_used;

static PLink *link_find(int32_t child)
{
    uint32_t mask, i;
    if (!s_links || !child)
        return NULL;
    mask = s_links_cap - 1;
    for (i = hash_id(child) & mask; s_links[i].child; i = (i + 1) & mask)
        if (s_links[i].child == child)
            return &s_links[i];
    return NULL;
}

static void link_set(int32_t child, int32_t parent)
{
    PLink *l = link_find(child);
    uint32_t mask, i;
    if (!child)
        return;
    if (l) {
        l->parent = parent;
        return;
    }
    if ((s_links_used + 1) * 2 > s_links_cap) {
        uint32_t cap = s_links_cap ? s_links_cap * 2 : 2048, k;
        PLink *links = (PLink *)calloc(cap, sizeof(PLink));
        if (!links)
            return;
        for (k = 0; k < s_links_cap; k++) {
            uint32_t j;
            if (!s_links[k].child)
                continue;
            for (j = hash_id(s_links[k].child) & (cap - 1); links[j].child; j = (j + 1) & (cap - 1))
                ;
            links[j] = s_links[k];
        }
        free(s_links);
        s_links = links;
        s_links_cap = cap;
    }
    mask = s_links_cap - 1;
    for (i = hash_id(child) & mask; s_links[i].child; i = (i + 1) & mask)
        ;
    s_links[i].child = child;
    s_links[i].parent = parent;
    s_links_used++;
}

static void link_drop(int32_t child)
{
    PLink *l = link_find(child);
    uint32_t mask, i, j;
    if (!l)
        return;
    mask = s_links_cap - 1;
    i = (uint32_t)(l - s_links);
    for (j = i;;) {
        uint32_t home;
        j = (j + 1) & mask;
        if (!s_links[j].child)
            break;
        home = hash_id(s_links[j].child) & mask;
        if (i <= j ? (i < home && home <= j) : (i < home || home <= j))
            continue;
        s_links[i] = s_links[j];
        i = j;
    }
    s_links[i].child = 0;
    s_links[i].parent = 0;
    s_links_used--;
}

int32_t view_tree_parent_of(int32_t id)
{
    PLink *l = link_find(id);
    return l ? l->parent : 0;
}

/* ---- What changed ----
 * The nodes made or changed since the renderer last asked, each once. */
static int32_t  *s_touched;
static int32_t   s_touched_n, s_touched_cap;

static void touch(ViewNode *n)
{
    if (n->touched)
        return;
    if (s_touched_n >= s_touched_cap) {
        int32_t cap = s_touched_cap ? s_touched_cap * 2 : 1024;
        int32_t *nd = (int32_t *)realloc(s_touched, (size_t)cap * sizeof(int32_t));
        if (!nd) return;
        s_touched = nd;
        s_touched_cap = cap;
    }
    s_touched[s_touched_n++] = n->id;
    n->touched = 1;
}

int32_t view_tree_take_touched(int32_t *ids, int32_t cap)
{
    int32_t n = 0;
    while (n < cap && s_touched_n > 0) {
        HtSlot *s = ht_find(s_touched[--s_touched_n]);
        if (s) s->node.touched = 0;
        ids[n++] = s_touched[s_touched_n];
    }
    return n;
}

/* ---- Prop deep copy ---- */

/* An array element as a 32-bit word.  The guest writes worklet words that
   do not fit an i32 as i64 (they are the bits of a u32) and floats as f64. */
static int32_t wv_word(const Wv *wv)
{
    switch (wv->tag) {
    case WV_BOOL: return wv->v.boolean ? 1 : 0;
    case WV_I32:  return wv->v.i32;
    case WV_I64:  return (int32_t)(uint32_t)wv->v.i64;
    case WV_F64: {
        float f = (float)wv->v.f64;
        int32_t w;
        memcpy(&w, &f, 4);
        return w;
    }
    default:      return 0;
    }
}

static char *wv_strdup(const Wv *v)
{
    char *s;
    if (!v || v->tag != WV_STR) return NULL;
    s = (char *)malloc((size_t)v->v.str.len + 1);
    if (!s) return NULL;
    memcpy(s, v->v.str.data, (size_t)v->v.str.len);
    s[v->v.str.len] = '\0';
    return s;
}

static int wv_truthy(const Wv *v)
{
    return v && ((v->tag == WV_BOOL && v->v.boolean) || (v->tag == WV_I32 && v->v.i32));
}

/* Span keys (guest_prop_names.inc). */
#define SK_BOLD       103
#define SK_CODE       128
#define SK_COLOR      129
#define SK_ITALIC     257
#define SK_STRIKE     487
#define SK_TEXT       499
#define SK_UNDERLINE  540
#define SK_WEIGHT     551
#define SK_LINK       598

static void span_from_wv(const Wv *o, VtSpan *sp)
{
    const Wv *v;
    sp->text = wv_strdup(wv_obj_get(o, SK_TEXT));
    sp->link = wv_strdup(wv_obj_get(o, SK_LINK));
    if (wv_truthy(wv_obj_get(o, SK_BOLD))) sp->flags |= VT_SPAN_BOLD;
    v = wv_obj_get(o, SK_WEIGHT);
    if (v && ((v->tag == WV_I32 && v->v.i32 >= 600) || (v->tag == WV_F64 && v->v.f64 >= 600)))
        sp->flags |= VT_SPAN_BOLD;
    if (wv_truthy(wv_obj_get(o, SK_ITALIC))) sp->flags |= VT_SPAN_ITALIC;
    if (wv_truthy(wv_obj_get(o, SK_UNDERLINE))) sp->flags |= VT_SPAN_UNDERLINE;
    if (wv_truthy(wv_obj_get(o, SK_STRIKE))) sp->flags |= VT_SPAN_STRIKE;
    if (wv_truthy(wv_obj_get(o, SK_CODE))) sp->flags |= VT_SPAN_CODE;
    v = wv_obj_get(o, SK_COLOR);
    if (v && (v->tag == WV_I64 || v->tag == WV_I32)) {
        sp->color = v->tag == WV_I64 ? (uint32_t)v->v.i64 : (uint32_t)v->v.i32;
        sp->flags |= VT_SPAN_HAS_COLOR;
    }
}

static VtProp prop_from_wv(uint16_t key, const Wv *wv)
{
    VtProp p;
    memset(&p, 0, sizeof(p));
    p.key = key;
    p.tag = (uint8_t)wv->tag;
    switch (wv->tag) {
    case WV_NULL:
        break;
    case WV_BOOL:
        p.v.boolean = wv->v.boolean;
        break;
    case WV_I32:
        p.v.i32 = wv->v.i32;
        break;
    case WV_I64:
        p.v.i64 = wv->v.i64;
        break;
    case WV_F64:
        p.v.f64 = wv->v.f64;
        break;
    case WV_STR: {
        int32_t len = wv->v.str.len;
        char *copy = (char *)malloc(len + 1);
        if (copy) {
            memcpy(copy, wv->v.str.data, len);
            copy[len] = '\0';
        }
        p.v.str.data = copy;
        p.v.str.len = len;
        break;
    }
    case WV_ARR: {
        int32_t count = wv->v.arr.n;
        int32_t si;
        char **strings = NULL;
        int32_t scount = 0;
        if (count > 0) {
            strings = (char **)calloc(count, sizeof(char *));
            if (strings) {
                for (si = 0; si < count; si++) {
                    const Wv *elem = &wv->v.arr.items[si];
                    if (elem->tag == WV_STR) {
                        int32_t slen = elem->v.str.len;
                        char *sc = (char *)malloc(slen + 1);
                        if (sc) {
                            memcpy(sc, elem->v.str.data, slen);
                            sc[slen] = '\0';
                        }
                        strings[scount++] = sc;
                    }
                    /* Skip non-string array elements */
                }
            }
        }
        p.v.arr.strings = strings;
        p.v.arr.count = scount;
        for (si = 0; si < count; si++) {
            const Wv *elem = &wv->v.arr.items[si];
            if (elem->tag != WV_OBJ) continue;
            if (!p.v.arr.spans) {
                p.v.arr.spans = (VtSpan *)calloc(count, sizeof(VtSpan));
                if (!p.v.arr.spans) break;
            }
            span_from_wv(elem, &p.v.arr.spans[p.v.arr.nspans++]);
        }
        if (count > 0) {
            p.v.arr.words = (int32_t *)malloc((size_t)count * sizeof(int32_t));
            if (p.v.arr.words) {
                for (si = 0; si < count; si++)
                    p.v.arr.words[si] = wv_word(&wv->v.arr.items[si]);
                p.v.arr.nwords = count;
            }
        }
        break;
    }
    case WV_RECT:
        p.v.rect[0] = wv->v.rect[0];
        p.v.rect[1] = wv->v.rect[1];
        p.v.rect[2] = wv->v.rect[2];
        p.v.rect[3] = wv->v.rect[3];
        break;
    case WV_OBJ: {
        int32_t oi, n = wv->v.obj.n, k = 0;
        if (n > 0) {
            p.v.obj.keys = (uint16_t *)malloc((size_t)n * sizeof(uint16_t));
            p.v.obj.nums = (double *)malloc((size_t)n * sizeof(double));
            if (!p.v.obj.keys || !p.v.obj.nums) {
                free(p.v.obj.keys);
                free(p.v.obj.nums);
                p.v.obj.keys = NULL;
                p.v.obj.nums = NULL;
                break;
            }
            for (oi = 0; oi < n; oi++) {
                const Wv *f = &wv->v.obj.vals[oi];
                double d;
                if (f->tag == WV_BOOL) d = f->v.boolean ? 1 : 0;
                else if (f->tag == WV_I32) d = f->v.i32;
                else if (f->tag == WV_I64) d = (double)f->v.i64;
                else if (f->tag == WV_F64) d = f->v.f64;
                else continue;
                p.v.obj.keys[k] = wv->v.obj.keys[oi];
                p.v.obj.nums[k] = d;
                k++;
            }
        }
        p.v.obj.n = k;
        break;
    }
    default:
        break;
    }
    return p;
}

static void node_set_props(ViewNode *n, const Wv *props)
{
    int32_t i;
    if (!props || props->tag != WV_OBJ)
        return;
    node_free_props(n);
    if (props->v.obj.n == 0)
        return;
    n->prop_cap = props->v.obj.n;
    n->props = (VtProp *)calloc(n->prop_cap, sizeof(VtProp));
    if (!n->props)
        return;
    n->prop_count = props->v.obj.n;
    for (i = 0; i < props->v.obj.n; i++)
        n->props[i] = prop_from_wv(props->v.obj.keys[i], &props->v.obj.vals[i]);
}

static void node_merge_props(ViewNode *n, const Wv *props)
{
    int32_t i, j;
    if (!props || props->tag != WV_OBJ)
        return;
    for (i = 0; i < props->v.obj.n; i++) {
        uint16_t key = props->v.obj.keys[i];
        int found = 0;
        for (j = 0; j < n->prop_count; j++) {
            if (n->props[j].key == key) {
                if (n->props[j].tag == WV_STR && n->props[j].v.str.data) {
                    free(n->props[j].v.str.data);
                } else if (n->props[j].tag == WV_ARR) {
                    arr_free(&n->props[j]);
                } else if (n->props[j].tag == WV_OBJ) {
                    obj_free(&n->props[j]);
                }
                n->props[j] = prop_from_wv(key, &props->v.obj.vals[i]);
                found = 1;
                break;
            }
        }
        if (!found) {
            if (n->prop_count >= n->prop_cap) {
                int32_t new_cap = n->prop_cap ? n->prop_cap * 2 : 8;
                VtProp *new_props = (VtProp *)realloc(n->props, new_cap * sizeof(VtProp));
                if (!new_props)
                    continue;
                n->props = new_props;
                n->prop_cap = new_cap;
            }
            n->props[n->prop_count++] = prop_from_wv(key, &props->v.obj.vals[i]);
        }
    }
}

/* ---- ForceValue extraction ---- */

/* A number of whatever width the guest chose for it. */
static int fv_number(const Wv *val, int64_t *out)
{
    if (val->tag == WV_I32) { *out = val->v.i32; return 1; }
    if (val->tag == WV_I64) { *out = val->v.i64; return 1; }
    if (val->tag == WV_F64) { *out = (int64_t)val->v.f64; return 1; }
    return 0;
}

/*
 * Extract forceValue from props, if PROP_FORCE_VALUE is present: the text
 * the guest wants in an input, as Leyline's ph/z0.java reads it.
 *   seq (450)         a new number each time the guest writes
 *   text (499)        the text to show
 *   start, end        the selection to leave (474, 176); both optional
 *   eventCount (811)  the changeText the guest had seen when it wrote.
 *                     Left out when the write does not depend on what the
 *                     user typed (the composer emptied after a send): such
 *                     a write always goes through.
 */
static void extract_force_value(ViewNode *n, const Wv *props)
{
    const Wv *fv_wv;
    ForceValue *fv = &n->force_value;
    int64_t old_seq = fv->seq, num;
    int had_valid = fv->valid;
    int32_t i;

    if (!props || props->tag != WV_OBJ)
        return;

    fv_wv = wv_obj_get(props, PROP_FORCE_VALUE);
    if (!fv_wv || fv_wv->tag != WV_OBJ)
        return;

    if (fv->text) {
        free(fv->text);
        fv->text = NULL;
    }
    fv->seq = 0;
    fv->start = fv->end = -1;
    fv->event_count = 0;
    fv->has_event_count = 0;

    for (i = 0; i < fv_wv->v.obj.n; i++) {
        uint16_t key = fv_wv->v.obj.keys[i];
        const Wv *val = &fv_wv->v.obj.vals[i];

        if (key == PROP_TEXT && val->tag == WV_STR) {
            int32_t len = val->v.str.len;
            char *copy = (char *)malloc(len + 1);
            if (copy) {
                memcpy(copy, val->v.str.data, len);
                copy[len] = '\0';
            }
            fv->text = copy;
        } else if (key == 811 && fv_number(val, &num)) {
            fv->event_count = num;
            fv->has_event_count = 1;
        } else if (key == 450 && fv_number(val, &num)) {
            fv->seq = num;
        } else if (key == 474 && fv_number(val, &num)) {
            fv->start = (int32_t)num;
        } else if (key == 176 && fv_number(val, &num)) {
            fv->end = (int32_t)num;
        }
    }

    fv->valid = 1;
    if (!had_valid || fv->seq != old_seq) {
        fv->serial++;
        fprintf(stderr, "[view_tree] forceValue node=%d seq=%lld len=%d "
                "start=%d end=%d eventCount=%lld%s\n",
                (int)n->id, (long long)fv->seq,
                fv->text ? (int)strlen(fv->text) : -1,
                (int)fv->start, (int)fv->end, (long long)fv->event_count,
                fv->has_event_count ? "" : " (none)");
    }
}

/* ---- Children management ---- */

/* The children that were n's and are no longer lose their link; the ones
   listed now get theirs. */
static void links_before(const ViewNode *n)
{
    int32_t i;
    for (i = 0; i < n->nchildren; i++) {
        PLink *l = link_find(n->children[i]);
        if (l && l->parent == n->id)
            l->parent = 0;
    }
}

static void links_after(const ViewNode *n)
{
    int32_t i;
    for (i = 0; i < n->nchildren; i++)
        link_set(n->children[i], n->id);
}

static void links_sweep(const int32_t *old, int32_t nold)
{
    int32_t i;
    for (i = 0; i < nold; i++) {
        PLink *l = link_find(old[i]);
        if (l && l->parent == 0)
            link_drop(old[i]);
    }
}

static void node_set_children(ViewNode *n, const int32_t *kids, int32_t nkids)
{
    int32_t *old = n->children, nold = n->nchildren;
    links_before(n);
    n->children = NULL;
    n->nchildren = 0;
    n->cap_children = 0;
    if (nkids > 0 && kids) {
        n->children = (int32_t *)malloc(nkids * sizeof(int32_t));
        if (n->children) {
            memcpy(n->children, kids, nkids * sizeof(int32_t));
            n->nchildren = nkids;
            n->cap_children = nkids;
        }
    }
    links_after(n);
    links_sweep(old, nold);
    free(old);
}

static void node_apply_child_edits(ViewNode *n, const OpEdit *edits, int32_t nedits)
{
    int32_t *result;
    int32_t  rcount = 0;
    int32_t  rcap;
    int32_t  at = 0;
    int32_t  i;

    int32_t *old, nold;

    rcap = n->nchildren + 64;
    result = (int32_t *)malloc(rcap * sizeof(int32_t));
    if (!result)
        return;

    for (i = 0; i < nedits; i++) {
        int32_t keep = edits[i].keep;
        int32_t del  = edits[i].del;
        int32_t nins = edits[i].nins;

        if (keep < 0) keep = 0;
        if (del < 0)  del = 0;
        if (keep > n->nchildren - at)
            keep = n->nchildren - at;

        /* grow result if needed */
        while (rcount + keep + nins > rcap) {
            rcap *= 2;
            result = (int32_t *)realloc(result, rcap * sizeof(int32_t));
            if (!result)
                return;
        }

        /* copy kept children */
        if (keep > 0) {
            memcpy(result + rcount, n->children + at, keep * sizeof(int32_t));
            rcount += keep;
            at += keep;
        }

        /* skip deleted */
        if (del > n->nchildren - at)
            del = n->nchildren - at;
        at += del;

        /* insert new */
        if (nins > 0 && edits[i].ins) {
            memcpy(result + rcount, edits[i].ins, nins * sizeof(int32_t));
            rcount += nins;
        }
    }

    /* copy remaining children after all edits */
    if (at < n->nchildren) {
        int32_t remaining = n->nchildren - at;
        while (rcount + remaining > rcap) {
            rcap *= 2;
            result = (int32_t *)realloc(result, rcap * sizeof(int32_t));
            if (!result)
                return;
        }
        memcpy(result + rcount, n->children + at, remaining * sizeof(int32_t));
        rcount += remaining;
    }

    old = n->children;
    nold = n->nchildren;
    links_before(n);
    n->children = result;
    n->nchildren = rcount;
    n->cap_children = rcap;
    links_after(n);
    links_sweep(old, nold);
    free(old);
}

/* ---- Detach: remove node and clean up references ---- */

static void detach_node(int32_t id)
{
    HtSlot *self = ht_find(id);
    int32_t parent = view_tree_parent_of(id);
    HtSlot *p = parent ? ht_find(parent) : NULL;

    /* its own children are nobody's now */
    if (self) {
        int32_t i;
        for (i = 0; i < self->node.nchildren; i++) {
            PLink *l = link_find(self->node.children[i]);
            if (l && l->parent == id)
                link_drop(self->node.children[i]);
        }
    }
    ht_remove(id);
    link_drop(id);

    /* out of the list of the parent that has it.  A list that names it and
       is not that parent's keeps a dead id, which readers skip. */
    if (p) {
        int32_t j, w = 0;
        for (j = 0; j < p->node.nchildren; j++) {
            if (p->node.children[j] != id)
                p->node.children[w++] = p->node.children[j];
        }
        if (w != p->node.nchildren) {
            p->node.children_rev = ++s_rev;
            touch(&p->node);
        }
        p->node.nchildren = w;
    }
}

/* ---- Motion ----
 * The tree does not run the guest's animations.  It hands the worklet
 * props and the MOTION ops to the motion engine through the sink, and
 * keeps what the engine writes back for the renderer (see view_tree.h). */

#define PROP_PAN_WORKLET    734
#define PROP_PINCH_WORKLET  738
#define PROP_VIEW_MOTION    740
#define PROP_TRANSLATE_X    535
#define PROP_TRANSLATE_Y    536
#define PROP_SCALE_FACTOR   429
#define PROP_SCALE_X        430
#define PROP_SCALE_Y        431
#define PROP_ROTATION       417

static const VtMotionSink *s_msink;
static uint32_t  s_motion_rev;
static int32_t  *s_mdirty;
static int32_t   s_mdirty_n, s_mdirty_cap;

void view_tree_set_motion_sink(const VtMotionSink *sink)
{
    s_msink = sink;
}

/* A list element as Leyline turns it into an int: (int) Number.longValue(),
   and 0 for anything that is not a number. */
static int32_t wv_int(const Wv *wv)
{
    switch (wv->tag) {
    case WV_I32: return wv->v.i32;
    case WV_I64: return (int32_t)(uint32_t)(uint64_t)wv->v.i64;
    case WV_F64: {
        double d = wv->v.f64;
        if (d != d) return 0;
        if (d >= 9.2233720368547758e18) return -1;     /* low half of Long.MAX_VALUE */
        if (d <= -9.2233720368547758e18) return 0;     /* and of Long.MIN_VALUE */
        return (int32_t)(uint32_t)(uint64_t)(int64_t)d;
    }
    default: return 0;
    }
}

/* The words of a list value, malloc'd.  *n is -1 when it is not a list. */
static int32_t *wv_words(const Wv *v, int32_t *n)
{
    int32_t *w, i, count;
    *n = -1;
    if (v->tag == WV_ARR) count = v->v.arr.n;
    else if (v->tag == WV_WORDS) count = v->v.words.n;
    else return NULL;
    if (count < 0) return NULL;
    w = (int32_t *)malloc((size_t)(count ? count : 1) * sizeof(int32_t));
    if (!w) return NULL;
    for (i = 0; i < count; i++)
        w[i] = v->tag == WV_ARR ? wv_int(&v->v.arr.items[i]) : v->v.words.words[i];
    *n = count;
    return w;
}

static void motion_touch(ViewNode *n)
{
    n->motion_rev = ++s_motion_rev;
    if (!n->motion_rev)
        n->motion_rev = ++s_motion_rev;
    if (n->motion_dirty)
        return;
    if (s_mdirty_n >= s_mdirty_cap) {
        int32_t cap = s_mdirty_cap ? s_mdirty_cap * 2 : 256;
        int32_t *nd = (int32_t *)realloc(s_mdirty, (size_t)cap * sizeof(int32_t));
        if (!nd) return;
        s_mdirty = nd;
        s_mdirty_cap = cap;
    }
    s_mdirty[s_mdirty_n++] = n->id;
    n->motion_dirty = 1;
}

/* The motion-related props of one CREATE or UPDATE, to the engine. */
static void motion_feed(ViewNode *node, const Wv *props)
{
    int32_t i;
    if (!s_msink || !props || props->tag != WV_OBJ)
        return;
    for (i = 0; i < props->v.obj.n; i++) {
        const Wv *v = &props->v.obj.vals[i];
        int kind = -1, decl = 0;
        switch (props->v.obj.keys[i]) {
        case PROP_WORKLET:       kind = 0; break;
        case PROP_PAN_WORKLET:   kind = 1; break;
        case PROP_PINCH_WORKLET: kind = 2; break;
        case PROP_VIEW_MOTION:   kind = 3; break;
        case PROP_TRANSLATE_X:   decl = 1; break;
        case PROP_TRANSLATE_Y:   decl = 2; break;
        case PROP_SCALE_FACTOR:  decl = 3; break;
        case PROP_SCALE_X:       decl = 4; break;
        case PROP_SCALE_Y:       decl = 5; break;
        case PROP_ROTATION:      decl = 6; break;
        case PROP_OPACITY:       decl = 7; break;
        default: continue;
        }
        if (decl) {
            float f;
            if (v->tag == WV_F64)      f = (float)v->v.f64;
            else if (v->tag == WV_I32) f = (float)v->v.i32;
            else if (v->tag == WV_I64) f = (float)v->v.i64;
            else { uint32_t nan = 0x7fc00000u; memcpy(&f, &nan, 4); }
            if (s_msink->declare) s_msink->declare(node->id, decl, f);
        } else {
            int32_t n, *w = wv_words(v, &n);
            if (v->tag == WV_WPATCH) {
                static int s_warned;
                if (!s_warned++)
                    fprintf(stderr, "[motion] word patch for prop %u of view %d: not applied\n",
                            (unsigned)props->v.obj.keys[i], (int)node->id);
                continue;
            }
            if (kind == 3) {
                if (s_msink->view_motion) s_msink->view_motion(node->id, w, n);
            } else {
                if (s_msink->worklet) s_msink->worklet(node->id, kind, w, n > 0 ? n : 0);
                /* without its worklet the view is its own props again */
                if (kind == 0 && n <= 0 && node->motion && node->motion->has) {
                    node->motion->has = 0;
                    motion_touch(node);
                }
            }
            free(w);
        }
    }
}

void view_tree_motion_write(int32_t view, int32_t channel, int32_t bits)
{
    HtSlot *s;
    ViewNode *n;
    if (channel < 0 || channel >= VT_MOTION_CHANNELS)
        return;
    s = ht_find(view);
    if (!s)
        return;
    n = &s->node;
    if (!n->motion) {
        n->motion = (VtMotion *)calloc(1, sizeof(VtMotion));
        if (!n->motion) return;
    }
    if (((n->motion->has >> channel) & 1) && n->motion->bits[channel] == bits)
        return;
    n->motion->has |= 1u << channel;
    n->motion->bits[channel] = bits;
    motion_touch(n);
}

const VtMotion *view_tree_node_motion(const ViewNode *node)
{
    return node && node->motion && node->motion->has ? node->motion : NULL;
}

uint32_t view_tree_node_motion_rev(const ViewNode *node)
{
    return node ? node->motion_rev : 0;
}

int32_t view_tree_motion_take_dirty(int32_t *ids, int32_t cap)
{
    int32_t n = 0;
    while (n < cap && s_mdirty_n > 0) {
        HtSlot *s = ht_find(s_mdirty[--s_mdirty_n]);
        if (s) s->node.motion_dirty = 0;
        ids[n++] = s_mdirty[s_mdirty_n];
    }
    return n;
}

/* ---- Op callback ---- */

static void ops_cb(uint8_t op, int32_t id,
                   const char *kind, size_t kind_len,
                   const Wv *props,
                   const int32_t *kids, int32_t nkids,
                   const OpEdit *edits, int32_t nedits,
                   void *ctx)
{
    HtSlot *slot;
    (void)ctx;

    switch (op) {
    case OP_CREATE: {
        /* made again under the same id: its old children are not its own */
        slot = ht_find(id);
        if (slot) {
            links_before(&slot->node);
            links_sweep(slot->node.children, slot->node.nchildren);
        }
        slot = ht_insert(id);
        if (!slot)
            return;
        if (kind && kind_len > 0) {
            size_t copy_len = kind_len < 63 ? kind_len : 63;
            memcpy(slot->node.kind, kind, copy_len);
            slot->node.kind[copy_len] = '\0';
        }
        node_set_props(&slot->node, props);
        extract_force_value(&slot->node, props);
        motion_feed(&slot->node, props);
        node_set_children(&slot->node, kids, nkids);
        slot->node.gen = ++s_rev;
        slot->node.props_rev = slot->node.gen;
        slot->node.children_rev = slot->node.gen;
        touch(&slot->node);
        break;
    }
    case OP_UPDATE: {
        slot = ht_find(id);
        if (!slot)
            return;
        node_merge_props(&slot->node, props);
        extract_force_value(&slot->node, props);
        motion_feed(&slot->node, props);
        slot->node.props_rev = ++s_rev;
        touch(&slot->node);
        break;
    }
    case OP_CHILDREN: {
        slot = ht_find(id);
        if (!slot)
            return;
        node_set_children(&slot->node, kids, nkids);
        slot->node.children_rev = ++s_rev;
        touch(&slot->node);
        break;
    }
    case OP_DELETE: {
        /* DELETE op: kids list contains ids to remove */
        int32_t i;
        for (i = 0; i < nkids; i++) {
            if (s_msink && s_msink->drop_view)
                s_msink->drop_view(kids[i]);
            detach_node(kids[i]);
        }
        break;
    }
    case OP_ROOT:
        s_root = id;
        break;
    case OP_FOCUS:
        s_focused = id;
        s_focus_request = id;
        break;
    case OP_SCROLLTO: {
        /* Leyline's list spec (modules/zm.java): index, align, offset,
           endOffset, animated, by the view props' key numbers */
        int32_t i;
        slot = ht_find(id);
        if (!slot || !props || props->tag != WV_OBJ)
            return;
        slot->node.scroll_to.index = -1;
        slot->node.scroll_to.offset = 0;
        slot->node.scroll_to.end_offset = 0;
        slot->node.scroll_to.align = 0;
        slot->node.scroll_to.animated = 0;
        for (i = 0; i < props->v.obj.n; i++) {
            const Wv *v = &props->v.obj.vals[i];
            int64_t num = 0;
            switch (props->v.obj.keys[i]) {
            case 252: if (fv_number(v, &num)) slot->node.scroll_to.index = (int32_t)num; break;
            case 317: if (v->tag == WV_F64) slot->node.scroll_to.offset = (float)v->v.f64;
                      else if (fv_number(v, &num)) slot->node.scroll_to.offset = (float)num;
                      break;
            case 582: if (v->tag == WV_F64) slot->node.scroll_to.end_offset = (float)v->v.f64;
                      else if (fv_number(v, &num)) slot->node.scroll_to.end_offset = (float)num;
                      break;
            case 73:  slot->node.scroll_to.animated = wv_truthy(v) ? 1 : 0; break;
            case 63:
                if (v->tag == WV_STR && v->v.str.len > 0) {
                    char c0 = (char)v->v.str.data[0];
                    slot->node.scroll_to.align = c0 == 'c' ? 1 : c0 == 'e' ? 2 : c0 == 'v' ? 3 : 0;
                }
                break;
            default: break;
            }
        }
        if (!++slot->node.scroll_to.serial)
            slot->node.scroll_to.serial = 1;
        fprintf(stderr, "[view_tree] scrollTo node=%d index=%d align=%d offset=%g animated=%d (%d fields)\n",
                (int)id, (int)slot->node.scroll_to.index, (int)slot->node.scroll_to.align,
                (double)slot->node.scroll_to.offset, (int)slot->node.scroll_to.animated,
                (int)props->v.obj.n);
        touch(&slot->node);
        break;
    }
    case OP_REQUESTFRAME:
        s_frame_requested = 1;
        break;
    case OP_MOTION:
        if (s_msink && s_msink->apply)
            s_msink->apply(kids, nkids);
        break;
    case OP_CHILDEDITS: {
        slot = ht_find(id);
        if (!slot || nedits <= 0)
            return;
        node_apply_child_edits(&slot->node, edits, nedits);
        slot->node.children_rev = ++s_rev;
        touch(&slot->node);
        break;
    }
    default:
        break;
    }
}

/* ---- Public API ---- */

void view_tree_init(void)
{
    s_tab = NULL;
    s_cap = s_used = 0;
    s_root = 0;
    s_focused = 0;
    s_node_count = 0;
    s_frame_requested = 0;
}

void view_tree_destroy(void)
{
    if (s_tab) {
        uint32_t i;
        for (i = 0; i < s_cap; i++) {
            if (!s_tab[i])
                continue;
            node_free(&s_tab[i]->node);
            free(s_tab[i]);
        }
        free(s_tab);
        s_tab = NULL;
    }
    s_cap = s_used = 0;
    free(s_links);
    s_links = NULL;
    s_links_cap = s_links_used = 0;
    free(s_touched);
    s_touched = NULL;
    s_touched_n = s_touched_cap = 0;
    s_root = 0;
    s_focused = 0;
    s_node_count = 0;
    free(s_mdirty);
    s_mdirty = NULL;
    s_mdirty_n = s_mdirty_cap = 0;
}

static void apply_ops_now(const uint8_t *batch, size_t len)
{
    s_frame_requested = 0;
    wire_walk_ops(batch, len, ops_cb, NULL);
}

static void motion_writes_now(const int32_t *w, int32_t n)
{
    int32_t k;
    for (k = 0; k < n; k++, w += 3)
        view_tree_motion_write(w[0], w[1], w[2]);
}

void view_tree_apply_ops(const uint8_t *batch, size_t len)
{
#ifdef _WIN32
    if (lock_or_defer(1, batch, len)) return;
#else
    view_tree_lock();
#endif
    apply_ops_now(batch, len);
    view_tree_unlock();
}

void view_tree_motion_writes(const int32_t *triples, int32_t n)
{
    if (n <= 0) return;
#ifdef _WIN32
    if (lock_or_defer(2, triples, (size_t)n * 12)) return;
#else
    view_tree_lock();
#endif
    motion_writes_now(triples, n);
    view_tree_unlock();
}

int32_t view_tree_root(void)
{
    return s_root;
}

const ViewNode *view_tree_get(int32_t id)
{
    HtSlot *s = ht_find(id);
    return s ? &s->node : NULL;
}

const char *view_tree_node_str(const ViewNode *node, uint16_t key)
{
    int32_t i;
    if (!node)
        return NULL;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == key && node->props[i].tag == WV_STR)
            return node->props[i].v.str.data;
    }
    return NULL;
}

int view_tree_node_obj_num(const ViewNode *node, uint16_t key, uint16_t field, double *out)
{
    int32_t i, k;
    if (!node)
        return 0;
    for (i = 0; i < node->prop_count; i++) {
        const VtProp *p = &node->props[i];
        if (p->key != key) continue;
        if (p->tag != WV_OBJ) return 0;
        for (k = 0; k < p->v.obj.n; k++)
            if (p->v.obj.keys[k] == field) { *out = p->v.obj.nums[k]; return 1; }
        return 0;
    }
    return 0;
}

int view_tree_node_bool(const ViewNode *node, uint16_t key)
{
    int32_t i;
    if (!node)
        return 0;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == key) {
            if (node->props[i].tag == WV_BOOL)
                return node->props[i].v.boolean;
            if (node->props[i].tag == WV_I32)
                return node->props[i].v.i32 != 0;
            return 0;
        }
    }
    return 0;
}

const ForceValue *view_tree_node_force_value(const ViewNode *node)
{
    if (!node || !node->force_value.valid)
        return NULL;
    return &node->force_value;
}

int view_tree_node_has_event(const ViewNode *node, const char *event_name)
{
    int32_t i, j;
    if (!node || !event_name)
        return 0;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_ON && node->props[i].tag == WV_ARR) {
            for (j = 0; j < node->props[i].v.arr.count; j++) {
                if (node->props[i].v.arr.strings[j] &&
                    strcmp(node->props[i].v.arr.strings[j], event_name) == 0)
                    return 1;
            }
            return 0;
        }
    }
    return 0;
}

int view_tree_find_text(int32_t id, char *buf, size_t bufsz)
{
    const ViewNode *node;
    const char *text;
    size_t len;

    if (!buf || bufsz == 0)
        return 0;
    buf[0] = '\0';

    node = view_tree_get(id);
    if (!node)
        return 0;

    text = view_tree_node_str(node, PROP_TEXT);
    if (text) {
        len = strlen(text);
        if (len >= bufsz)
            len = bufsz - 1;
        memcpy(buf, text, len);
        buf[len] = '\0';
        return (int)len;
    }

    /* Walk children looking for text nodes */
    {
        int32_t i;
        int written = 0;
        for (i = 0; i < node->nchildren && (size_t)written < bufsz - 1; i++) {
            int n = view_tree_find_text(node->children[i],
                                         buf + written,
                                         bufsz - written);
            written += n;
        }
        return written;
    }
}

int view_tree_node_count(void)
{
    return s_node_count;
}

/* ---- Tree dump ---- */

static void dump_node(FILE *out, int32_t id, int depth, int max_depth)
{
    const ViewNode *node;
    const char *text;
    const char *uri;
    int i;

    if (depth > max_depth)
        return;

    node = view_tree_get(id);
    if (!node)
        return;

    for (i = 0; i < depth * 2; i++)
        fputc(' ', out);

    fprintf(out, "%d %s", id, node->kind);

    text = view_tree_node_str(node, PROP_TEXT);
    if (text) {
        fprintf(out, " \"%.60s\"", text);
    }

    text = view_tree_node_str(node, PROP_VALUE);
    if (text) {
        fprintf(out, " value=\"%.60s\"", text);
    }

    uri = view_tree_node_str(node, PROP_URI);
    if (uri) {
        fprintf(out, " <%.80s>", uri);
    }

    /* raw props: key:tag=value (see guest_prop_names.inc for the keys) */
    {
        int32_t pi;
        fprintf(out, " {");
        for (pi = 0; pi < node->prop_count; pi++) {
            const VtProp *p = &node->props[pi];
            if (p->key == PROP_TEXT || p->key == PROP_URI) continue;
            if (p->tag == WV_I32)      fprintf(out, " %u:i=%d", p->key, (int)p->v.i32);
            else if (p->tag == WV_I64) fprintf(out, " %u:l=%d", p->key, (int)p->v.i64);
            else if (p->tag == WV_BOOL) fprintf(out, " %u:b=%d", p->key, p->v.boolean);
            else if (p->tag == WV_F64) fprintf(out, " %u:f=%g", p->key, p->v.f64);
            else if (p->tag == WV_STR) fprintf(out, " %u:s=%.24s", p->key, p->v.str.data ? p->v.str.data : "");
            else if (p->tag == WV_RECT) fprintf(out, " %u:r=%g,%g,%g,%g", p->key, p->v.rect[0], p->v.rect[1], p->v.rect[2], p->v.rect[3]);
            else if (p->tag == WV_ARR) {
                int32_t si;
                fprintf(out, " %u:a[%d", p->key, (int)p->v.arr.count);
                for (si = 0; si < p->v.arr.count && (si < 4 || p->key == PROP_ON); si++)
                    if (p->v.arr.strings && p->v.arr.strings[si]) fprintf(out, ",%.24s", p->v.arr.strings[si]);
                if (p->v.arr.nwords > 0 && p->v.arr.words) {
                    fprintf(out, "|%d:", (int)p->v.arr.nwords);
                    for (si = 0; si < p->v.arr.nwords && si < 6; si++) fprintf(out, "%s%x", si ? "," : "", (unsigned)p->v.arr.words[si]);
                }
                fprintf(out, "]");
            }
            else if (p->tag == WV_OBJ) {
                int32_t oi;
                fprintf(out, " %u:o{", p->key);
                for (oi = 0; oi < p->v.obj.n; oi++)
                    fprintf(out, "%s%u=%g", oi ? "," : "", p->v.obj.keys[oi], p->v.obj.nums[oi]);
                fprintf(out, "}");
            }
            else                  fprintf(out, " %u:t%u", p->key, p->tag);
        }
        fprintf(out, " }");
    }

    if (view_tree_node_has_event(node, "press"))
        fprintf(out, " [press]");
    if (view_tree_node_has_event(node, "changeText"))
        fprintf(out, " [input]");
    if (view_tree_node_has_event(node, "submit"))
        fprintf(out, " [submit]");

    fputc('\n', out);

    for (i = 0; i < node->nchildren; i++)
        dump_node(out, node->children[i], depth + 1, max_depth);
}

void view_tree_dump(FILE *out)
{
    if (!out)
        out = stderr;
    if (s_root == 0 || !view_tree_get(s_root)) {
        fprintf(out, "TREE-EMPTY\n");
        return;
    }
    fprintf(out, "--- View Tree (%d nodes, root=%d) ---\n",
            s_node_count, s_root);
    dump_node(out, s_root, 0, 64);
    fprintf(out, "--- End Tree ---\n");
}
