#pragma once

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <time.h>

#include "config.h"
#include "commons.h"

typedef struct LINKEDLIST_NODE {
    void *data;
    struct LINKEDLIST_NODE *next;
} LINKEDLIST_NODE;

typedef struct LINKEDLIST {
    LINKEDLIST_NODE *list;
    LINKEDLIST_NODE *tail;
    LINKEDLIST_NODE *node;
    size_t count;
} LINKEDLIST;

LINKEDLIST *LINKEDLIST_CREATE(void);
void LINKEDLIST_DESTROY(LINKEDLIST *v);
int LINKEDLIST_INSERT(LINKEDLIST *v, void *data);
LINKEDLIST *LINKEDLIST_REVERT(LINKEDLIST *v);
BOOL LINKEDLIST_WALK(LINKEDLIST *v);
void *LINKEDLIST_GET(LINKEDLIST *v);
void LINKEDLIST_RESET(LINKEDLIST *v);
size_t LINKEDLIST_COUNT(const LINKEDLIST *v);
void LIKEDLIST_FREEOBJECT(LINKEDLIST *v, void *object, void (*freeData)(void *object, void *data));
void LINKEDLIST_FREE(LINKEDLIST *v, void (*freeData)(void *data));
void LINKEDLIST_FREEFUN(void *data);
void *LINKEDLIST_POPOLDEST(LINKEDLIST *v);
