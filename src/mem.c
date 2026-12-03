#include "krill.h"

/* simple first-fit heap with coalescing, living in a static 4 MiB arena */
#define HEAP_SIZE (4u << 20)
static u8 arena[HEAP_SIZE] __attribute__((aligned(16)));

struct block { size_t size; int free; struct block *next; };
static struct block *first;
u32 mem_kb;

void heap_init(void) {
    first = (struct block *)arena;
    first->size = HEAP_SIZE - sizeof(struct block);
    first->free = 1;
    first->next = NULL;
}

void *kmalloc(size_t n) {
    n = (n + 15) & ~15u;
    for (struct block *b = first; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(struct block) + 16) {
            struct block *s = (struct block *)((u8 *)(b + 1) + n);
            s->size = b->size - n - sizeof(struct block);
            s->free = 1;
            s->next = b->next;
            b->next = s;
            b->size = n;
        }
        b->free = 0;
        return b + 1;
    }
    return NULL;
}

void kfree(void *p) {
    if (!p) return;
    ((struct block *)p - 1)->free = 1;
    for (struct block *b = first; b && b->next; ) {
        if (b->free && b->next->free) {
            b->size += sizeof(struct block) + b->next->size;
            b->next = b->next->next;
        } else b = b->next;
    }
}

size_t heap_used(void) {
    size_t u = 0;
    for (struct block *b = first; b; b = b->next) if (!b->free) u += b->size + sizeof(struct block);
    return u;
}
size_t heap_total(void) { return HEAP_SIZE; }

void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    size_t old = ((struct block *)p - 1)->size;
    if (old >= n) return p;
    void *q = kmalloc(n);
    if (!q) return NULL;
    memcpy(q, p, old);
    kfree(p);
    return q;
}

char *kstrdup(const char *s) {
    size_t l = strlen(s);
    char *d = kmalloc(l + 1);
    if (d) memcpy(d, s, l + 1);
    return d;
}
