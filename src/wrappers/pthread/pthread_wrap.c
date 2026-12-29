/****************************************************************************
 **			TAU Portable Profiling Package			   **
 **			http://www.cs.uoregon.edu/research/tau	           **
 *****************************************************************************
 **    Copyright 1997  						   	   **
 **    Department of Computer and Information Science, University of Oregon **
 **    Advanced Computing Laboratory, Los Alamos National Laboratory        **
 ****************************************************************************/
/***************************************************************************
 **	File 		: pthread_wrap.c				  **
 **	Description 	: TAU Profiling Package RTS Layer definitions     **
 **			  for wrapping syscalls like exit                 **
 **	Contact		: tau-team@cs.uoregon.edu 		 	  **
 **	Documentation	: See http://www.cs.uoregon.edu/research/tau      **
 ***************************************************************************/

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <stdio.h>
#include <TAU.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <signal.h>
#include <Profile/TauEnv.h>

#if !defined(__APPLE__)
#define TAU_PTHREAD_BARRIER_AVAILABLE
#endif

typedef void * (*start_routine_p)(void *);
typedef int (*pthread_create_p)(pthread_t *, const pthread_attr_t *, start_routine_p, void *arg);
typedef void (*pthread_exit_p)(void *);
typedef int (*pthread_join_p)(pthread_t, void **);
#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
typedef int (*pthread_barrier_wait_p)(pthread_barrier_t *);
#endif

extern int tau_pthread_create_wrapper(pthread_create_p pthread_create_call,
    pthread_t * threadp, const pthread_attr_t * attr, start_routine_p, void * arg);
extern int tau_pthread_join_wrapper(pthread_join_p pthread_join_call, pthread_t thread, void **retval);
extern void tau_pthread_exit_wrapper(pthread_exit_p pthread_exit_call, void * value_ptr);
#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
extern int tau_pthread_barrier_wait_wrapper(pthread_barrier_wait_p pthread_barrier_wait_call,
    pthread_barrier_t * barrier);
#endif


#if defined(TAU_PRELOAD_LIB) && defined(__APPLE__)
// On modern macOS, exporting pthread_create from an inserted library doesn't
// replace it, even with DYLD_FORCE_FLAT_NAMESPACE. Instead, a __DATA,__interpose
// entry is needed.  See 
//   https://github.com/HackTricks-wiki/hacktricks/blob/master/src/macos-hardening/macos-security-and-privilege-escalation/macos-proces-abuse/macos-function-hooking.md
// for details.
#include <pthread.h>

#define TAU_DYLD_INTERPOSE(replacement, replacee) \
  __attribute__((used)) static struct { const void * r; const void * o; } \
  tau_interpose_##replacee __attribute__((section("__DATA,__interpose"))) = \
  { (const void *)&replacement, (const void *)&replacee };

#ifndef TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER
static int tau_interposed_pthread_create(pthread_t* thread, const pthread_attr_t* attr,
    start_routine_p start_routine, void* arg)
{
  return tau_pthread_create_wrapper(pthread_create, thread, attr, start_routine, arg);
}
TAU_DYLD_INTERPOSE(tau_interposed_pthread_create, pthread_create)
#endif /* TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER */

static int tau_interposed_pthread_join(pthread_t thread, void ** retval)
{
  return tau_pthread_join_wrapper(pthread_join, thread, retval);
}
TAU_DYLD_INTERPOSE(tau_interposed_pthread_join, pthread_join)

static void tau_interposed_pthread_exit(void * value_ptr)
{
  tau_pthread_exit_wrapper(pthread_exit, value_ptr);
}
TAU_DYLD_INTERPOSE(tau_interposed_pthread_exit, pthread_exit)

#elif defined(TAU_PRELOAD_LIB)
/********************************/
/* LD_PRELOAD wrapper functions */
/********************************/

#if defined(__GNUC__) || defined(__clang__)
#define TAU_PTHREAD_LOAD_ACQ(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define TAU_PTHREAD_STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#else
#define TAU_PTHREAD_LOAD_ACQ(p)     (*(p))
#define TAU_PTHREAD_STORE_REL(p, v) (*(p) = (v))
#endif

static
void * try_resolve_system_function(char const * name, void * caller)
{
  void * handle = dlsym(RTLD_NEXT, name);
  if (handle && handle != caller) {
    return handle;
  }
  return NULL;
}

static
void * get_system_function_handle(char const * name, void * caller)
{
  char const * err;
  void * handle;

  /* Fast path: avoid calling dlerror() on success so we do not clobber a
   * caller's pending dlerror() state. */
  handle = dlsym(RTLD_NEXT, name);
  if (handle && handle != caller) {
    return handle;
  }

  /* Prevent recursion if more than one wrapping approach has been loaded
   * (#defines in Profiler.h, -Wl,-wrap on the link line, and LD_PRELOAD). */
  if (handle == caller) {
    void * syms;
    dlerror();
    syms = dlopen(NULL, RTLD_NOW);
    if ((err = dlerror())) {
      printf("Error getting %s handle: %s\n", name, err);
      fflush(stdout);
      exit(1);
    }
    dlerror();
    handle = dlsym(syms, name);
    if ((err = dlerror())) {
      printf("Error getting %s handle: %s\n", name, err);
      fflush(stdout);
      exit(1);
    }
    if (handle == caller) {
      printf("Error getting %s handle: resolved recursively to wrapper\n", name);
      fflush(stdout);
      exit(1);
    }
    return handle;
  }

  err = dlerror();
  printf("Error getting %s handle: %s\n", name, err ? err : "symbol not found");
  fflush(stdout);
  exit(1);
}

#ifndef TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER
static pthread_create_p _real_pthread_create = NULL;
#endif
static pthread_join_p _real_pthread_join = NULL;
static pthread_exit_p _real_pthread_exit = NULL;
#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
static pthread_barrier_wait_p _real_pthread_barrier_wait = NULL;
#endif

#ifndef TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER
int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
    start_routine_p start_routine, void* arg)
{
  pthread_create_p fn = TAU_PTHREAD_LOAD_ACQ(&_real_pthread_create);
  if (!fn) {
    fn = (pthread_create_p)get_system_function_handle(
        "pthread_create", (void*)pthread_create);
    TAU_PTHREAD_STORE_REL(&_real_pthread_create, fn);
  }
  return tau_pthread_create_wrapper(fn, thread, attr, start_routine, arg);
}
#endif /* TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER */

int pthread_join(pthread_t thread, void ** retval)
{
  pthread_join_p fn = TAU_PTHREAD_LOAD_ACQ(&_real_pthread_join);
  if (!fn) {
    fn = (pthread_join_p)get_system_function_handle(
        "pthread_join", (void*)pthread_join);
    TAU_PTHREAD_STORE_REL(&_real_pthread_join, fn);
  }
  return tau_pthread_join_wrapper(fn, thread, retval);
}

void pthread_exit(void * value_ptr)
{
  pthread_exit_p fn = TAU_PTHREAD_LOAD_ACQ(&_real_pthread_exit);
  if (!fn) {
    fn = (pthread_exit_p)get_system_function_handle(
        "pthread_exit", (void*)pthread_exit);
    TAU_PTHREAD_STORE_REL(&_real_pthread_exit, fn);
  }
  tau_pthread_exit_wrapper(fn, value_ptr);
}

#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
int pthread_barrier_wait(pthread_barrier_t * barrier)
{
  pthread_barrier_wait_p fn = TAU_PTHREAD_LOAD_ACQ(&_real_pthread_barrier_wait);
  if (!fn) {
    fn = (pthread_barrier_wait_p)get_system_function_handle(
        "pthread_barrier_wait", (void*)pthread_barrier_wait);
    TAU_PTHREAD_STORE_REL(&_real_pthread_barrier_wait, fn);
  }
  return tau_pthread_barrier_wait_wrapper(fn, barrier);
}
#endif /* TAU_PTHREAD_BARRIER_AVAILABLE */

#if defined(__GNUC__) || defined(__clang__)
/* Eagerly pre-resolve available pthread handles at library load time so
 * runtime calls avoid lazy dlsym() and concurrent first-call resolution.
 * Non-fatal: binaries that do not link libpthread (on glibc < 2.34) or
 * dlopen() it later fall back safely to on-demand resolution. */
__attribute__((constructor))
static void tau_pthread_wrap_init(void)
{
  void * fn;
#ifndef TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER
  if (!TAU_PTHREAD_LOAD_ACQ(&_real_pthread_create)) {
    fn = try_resolve_system_function("pthread_create", (void*)pthread_create);
    if (fn) TAU_PTHREAD_STORE_REL(&_real_pthread_create, (pthread_create_p)fn);
  }
#endif
  if (!TAU_PTHREAD_LOAD_ACQ(&_real_pthread_join)) {
    fn = try_resolve_system_function("pthread_join", (void*)pthread_join);
    if (fn) TAU_PTHREAD_STORE_REL(&_real_pthread_join, (pthread_join_p)fn);
  }
  if (!TAU_PTHREAD_LOAD_ACQ(&_real_pthread_exit)) {
    fn = try_resolve_system_function("pthread_exit", (void*)pthread_exit);
    if (fn) TAU_PTHREAD_STORE_REL(&_real_pthread_exit, (pthread_exit_p)fn);
  }
#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
  if (!TAU_PTHREAD_LOAD_ACQ(&_real_pthread_barrier_wait)) {
    fn = try_resolve_system_function("pthread_barrier_wait", (void*)pthread_barrier_wait);
    if (fn) TAU_PTHREAD_STORE_REL(&_real_pthread_barrier_wait, (pthread_barrier_wait_p)fn);
  }
#endif
  /* Clear any pending dlerror() left by probing absent pthread symbols. */
  (void)dlerror();
}
#endif

#else // Wrap via the the link line.

#ifndef TAU_SUPPRESS_PTHREAD_CREATE_WRAPPER
int __real_pthread_create(pthread_t *, const pthread_attr_t *, start_routine_p, void *);
int __wrap_pthread_create(pthread_t * thread, const pthread_attr_t * attr, start_routine_p start_routine, void * arg)
{
  return tau_pthread_create_wrapper(__real_pthread_create, thread, attr, start_routine, arg);
}
/*
#else 
int __real___wrap_pthread_create(pthread_t *, const pthread_attr_t *, start_routine_p, void *);
int __wrap___wrap_pthread_create(pthread_t * thread, const pthread_attr_t * attr, start_routine_p start_routine, void * arg)
{
  printf("Inside __wrap___wrap_pthread_create\n");
  return tau_pthread_create_wrapper(__real___wrap_pthread_create, thread, attr, start_routine, arg);
}
*/
#endif /* TAU_WRAP_PTHREAD_CREATE */

int __real_pthread_join(pthread_t, void **);
int __wrap_pthread_join(pthread_t thread, void **retval)
{
  return tau_pthread_join_wrapper(__real_pthread_join, thread, retval);
}

void __real_pthread_exit(void *);
void __wrap_pthread_exit(void * value_ptr)
{
  tau_pthread_exit_wrapper(__real_pthread_exit, value_ptr);
}

#ifdef TAU_PTHREAD_BARRIER_AVAILABLE
int __real_pthread_barrier_wait(pthread_barrier_t *);
int __wrap_pthread_barrier_wait(pthread_barrier_t * barrier)
{
  return tau_pthread_barrier_wait_wrapper(__real_pthread_barrier_wait, barrier);
}
#endif /* TAU_PTHREAD_BARRIER_AVAILABLE */

#endif //TAU_PRELOAD_LIB
