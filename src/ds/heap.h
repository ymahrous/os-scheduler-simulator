/*
 * Generic binary min-heap. set_index tells each element its position, so
 * heap_update moves it in O(log n).
 */
#ifndef HEAP_H
#define HEAP_H

typedef int  (*heap_cmp_fn)(const void *a, const void *b);
typedef void (*heap_index_fn)(void *elem, int index);

typedef struct Heap {
    void **data;
    int size;
    int capacity;
    heap_cmp_fn cmp;
    heap_index_fn set_index;
} Heap;

Heap *heap_create(int initial_capacity, heap_cmp_fn cmp, heap_index_fn set_index);

void heap_destroy(Heap *h);

int heap_insert(Heap *h, void *elem);

void *heap_extract_min(Heap *h);

void *heap_peek(const Heap *h);

/* Restore heap order after the element at index changed its key. */
int heap_update(Heap *h, int index);

void *heap_remove_at(Heap *h, int index);

int heap_find(const Heap *h, const void *elem);

int heap_size(const Heap *h);
int heap_is_empty(const Heap *h);

int heap_is_valid(const Heap *h);

#endif
