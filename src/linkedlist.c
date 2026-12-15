#include "linkedlist.h"

LINKEDLIST *LINKEDLIST_CREATE(void)
{
  LINKEDLIST *v = malloc(sizeof(LINKEDLIST));
  if(!v)
  {
    return NULL;
  }
  memset(v, 0, sizeof(LINKEDLIST));
  return v;
}

void LINKEDLIST_DESTROY(LINKEDLIST *v)
{
  if(!v)
  {
    return;
  }

  LINKEDLIST_NODE *node = v->list;
  while(node)
  {
    LINKEDLIST_NODE *next = node->next;
    free(node);
    node = next;
  }

  free(v);
}

int LINKEDLIST_INSERT(LINKEDLIST *v, void *data)
{
  if(!v)
  {
    return 0;
  }

  LINKEDLIST_NODE *node = malloc(sizeof(LINKEDLIST_NODE));
  if(!node)
  {
    return 0;
  }
  node->data = data;
  node->next = NULL;

  if(v->tail)
  {
    v->tail->next = node;
  }
  else
  {
    v->list = node;
  }
  v->tail = node;
  v->count++;

  return 1;
}

LINKEDLIST *LINKEDLIST_REVERT(LINKEDLIST *v)
{
  if(!v)
  {
    return NULL;
  }

  LINKEDLIST_NODE *prev = NULL;
  LINKEDLIST_NODE *node = v->list;
  v->tail = v->list;
  while(node)
  {
    LINKEDLIST_NODE *next = node->next;
    node->next = prev;
    prev = node;
    node = next;
  }
  v->list = prev;
  v->node = NULL;

  return v;
}

BOOL LINKEDLIST_WALK(LINKEDLIST *v)
{
  if(!v)
  {
    return FALSE;
  }

  if(!v->node)
  {
    v->node = v->list;
  }
  else
  {
    v->node = v->node->next;
  }

  return v->node != NULL;
}

void *LINKEDLIST_GET(LINKEDLIST *v)
{
  if(!v || !v->node)
  {
    return NULL;
  }

  return v->node->data;
}

void LINKEDLIST_RESET(LINKEDLIST *v)
{
  if(!v)
  {
    return;
  }

  v->node = NULL;
}

size_t LINKEDLIST_COUNT(const LINKEDLIST *v)
{
  if(!v)
  {
    return 0;
  }

  return v->count;
}

void LIKEDLIST_FREEOBJECT(LINKEDLIST *v, void *object, void (*freeData)(void *object, void *data))
{
  if(!v || !freeData)
  {
    return;
  }

  LINKEDLIST_NODE *prev = NULL;
  LINKEDLIST_NODE *node = v->list;
  while(node)
  {
    LINKEDLIST_NODE *next = node->next;
    if(node->data == object)
    {
      if(prev)
      {
        prev->next = next;
      }
      else
      {
        v->list = next;
      }
      if(v->tail == node)
      {
        v->tail = prev;
      }
      freeData(object, node->data);
      free(node);
      v->count--;
      return;
    }
    prev = node;
    node = next;
  }
}

void LINKEDLIST_FREE(LINKEDLIST *v, void (*freeData)(void *data))
{
  if(!v)
  {
    return;
  }

  LINKEDLIST_NODE *node = v->list;
  while(node)
  {
    LINKEDLIST_NODE *next = node->next;
    if(freeData)
    {
      freeData(node->data);
    }
    free(node);
    node = next;
  }
  v->list = NULL;
  v->tail = NULL;
  v->node = NULL;
  v->count = 0;
}

void LINKEDLIST_FREEFUN(void *data)
{
  free(data);
}

void *LINKEDLIST_POPOLDEST(LINKEDLIST *v)
{
  if(!v || !v->list)
  {
    return NULL;
  }

  LINKEDLIST_NODE *node = v->list;
  void *data = node->data;
  v->list = node->next;
  if(v->tail == node)
  {
    v->tail = NULL;
  }
  v->node = NULL;
  v->count--;
  free(node);

  return data;
}
