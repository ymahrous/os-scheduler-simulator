/* FIFO queue on a circular buffer that doubles when full. */
#ifndef QUEUE_H
#define QUEUE_H

typedef struct Queue {
    void **items;
    int capacity;
    int head;
    int size;
} Queue;

Queue *queue_create(int initial_capacity);

void queue_destroy(Queue *q);

int queue_enqueue(Queue *q, void *item);

void *queue_dequeue(Queue *q);

void *queue_peek(const Queue *q);

int queue_size(const Queue *q);

int queue_is_empty(const Queue *q);

int queue_remove(Queue *q, const void *item);

/* Item at position i (0 = head), or NULL. Does not remove it. */
void *queue_at(const Queue *q, int i);

#endif
