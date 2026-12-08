// Imitacion minima de coreinit/thread.h de wut para compilar en la PC (Windows) lo de la consola.
#pragma once
#include <stdint.h>
#include <windows.h>

#include "time.h"

typedef int (*OSThreadEntryPointFn)(int argc, void *argv);

typedef struct
{
   HANDLE h;
   OSThreadEntryPointFn fn;
   int argc;
   void *argv;
   int ret;
} OSThread;

#define OS_THREAD_ATTRIB_AFFINITY_CPU0 1
#define OS_THREAD_ATTRIB_AFFINITY_CPU1 2
#define OS_THREAD_ATTRIB_AFFINITY_CPU2 4

static DWORD WINAPI os_hilo_pc(LPVOID p)
{
   OSThread *t = p;
   t->ret = t->fn(t->argc, t->argv);
   return 0;
}

static inline int OSCreateThread(OSThread *t, OSThreadEntryPointFn fn, int argc, void *argv, void *pila,
                                 uint32_t tam, int prioridad, int atributos)
{
   (void)pila;
   (void)tam;
   (void)prioridad;
   (void)atributos;
   t->fn = fn;
   t->argc = argc;
   t->argv = argv;
   t->h = CreateThread(NULL, 0, os_hilo_pc, t, CREATE_SUSPENDED, NULL);
   return t->h != NULL;
}

static inline void OSSetThreadName(OSThread *t, const char *n)
{
   (void)t;
   (void)n;
}

static inline void OSResumeThread(OSThread *t)
{
   ResumeThread(t->h);
}

static inline int OSJoinThread(OSThread *t, int *ret)
{
   WaitForSingleObject(t->h, INFINITE);
   CloseHandle(t->h);
   if (ret) {
      *ret = t->ret;
   }
   return 1;
}

static inline void OSSleepTicks(uint64_t ticks)
{
   Sleep((DWORD)ticks);
}

static inline int OSIsThreadTerminated(OSThread *t)
{
   return WaitForSingleObject(t->h, 0) == WAIT_OBJECT_0;
}
