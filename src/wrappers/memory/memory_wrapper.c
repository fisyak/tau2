/****************************************************************************
**			TAU Portable Profiling Package			   **
**			http://www.cs.uoregon.edu/research/tau	           **
*****************************************************************************
**    Copyright 2010  						   	   **
**    Department of Computer and Information Science, University of Oregon **
**    Advanced Computing Laboratory, Los Alamos National Laboratory        **
****************************************************************************/
/****************************************************************************
**	File 		      : memory_wrapper.cpp
**	Description 	: TAU Profiling Package
**	Contact		    : tau-bugs@cs.uoregon.edu
**	Documentation	: See http://www.cs.uoregon.edu/research/tau
**
**  Description   : TAU memory profiler and debugger
**
****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#include <memory.h>
#if (defined(__APPLE_CC__) || defined(TAU_APPLE_XLC) || defined(TAU_APPLE_PGI))
#include <malloc/malloc.h>
#elif defined(TAU_FREEBSD)
#include <stdlib.h>
#else
#include <malloc.h>
#endif

#include <TAU.h>
#include <Profile/Profiler.h>
#include <Profile/TauMemory.h>
#include "memory_wrapper.h"
#include "Profile/TauInit.h"

#ifndef TAU_MULTITHREAD
#if defined(TAU_OPENMP) || defined(PTHREADS)
#define TAU_MULTITHREAD
#endif
#endif

#ifdef TAU_MULTITHREAD
#include <pthread.h>
#include <sys/mman.h>
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif

// Thread-specific function handles
pthread_once_t multithread_init_once = PTHREAD_ONCE_INIT;
pthread_key_t flag_key;
/* Serializes one-time dlsym() resolution and wrapper registration across
 * threads, while resolve_owner allows same-thread recursive allocations from
 * inside dlsym() to fall back to bootstrap_alloc() without deadlocking. */
static pthread_mutex_t resolve_mutex = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t resolve_owner = 0;
#else
static int resolve_in_progress = 0;
#endif

#if defined(__GNUC__) || defined(__clang__)
#define TAU_MEMWRAP_LOAD_ACQ(p)      __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define TAU_MEMWRAP_STORE_REL(p, v)  __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define TAU_MEMWRAP_CAS(p, exp, des) __atomic_compare_exchange_n((p), (exp), (des), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
#define TAU_MEMWRAP_SIGNAL_FENCE()   __atomic_signal_fence(__ATOMIC_SEQ_CST)
#else
#define TAU_MEMWRAP_LOAD_ACQ(p)      (*(p))
#define TAU_MEMWRAP_STORE_REL(p, v)  (*(p) = (v))
#define TAU_MEMWRAP_CAS(p, exp, des) ((*(p) == *(exp)) ? (*(p) = (des), 1) : (*(exp) = *(p), 0))
#define TAU_MEMWRAP_SIGNAL_FENCE()   do { } while (0)
#endif

#ifdef TAU_MULTITHREAD
static inline uintptr_t memory_wrapper_self_id(void)
{
  uintptr_t id = (uintptr_t)pthread_self();
  return id ? id : (uintptr_t)1;
}
#endif

// Handles to the system implementation of the function
malloc_t malloc_system;
calloc_t calloc_system;
realloc_t realloc_system;
free_t free_system;
memalign_t memalign_system;
aligned_alloc_t aligned_alloc_system;
posix_memalign_t posix_memalign_system;
valloc_t valloc_system;
pvalloc_t pvalloc_system;
puts_t puts_system;
#if defined(__GLIBC__)
static malloc_usable_size_t malloc_usable_size_system = NULL;
#endif
#if defined(TAU_MEMORY_WRAPPER_DYNAMIC) && defined(__GLIBC__)
static cxa_atexit_t cxa_atexit_system = NULL;
static on_exit_t on_exit_system = NULL;
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 18))
static cxa_thread_atexit_impl_t cxa_thread_atexit_impl_system = NULL;
#endif
#endif

static int system_fns_resolved = 0;

static void resolve_all_system_functions_locked(void)
{
  malloc_t _malloc = get_system_malloc();
  calloc_t _calloc = get_system_calloc();
  realloc_t _realloc = get_system_realloc();
  free_t _free = get_system_free();
  memalign_t _memalign = get_system_memalign();
  aligned_alloc_t _aligned_alloc = get_system_aligned_alloc();
  posix_memalign_t _posix_memalign = get_system_posix_memalign();
  valloc_t _valloc = get_system_valloc();
  pvalloc_t _pvalloc = get_system_pvalloc();
  puts_t _puts = get_system_puts();
#if defined(__GLIBC__)
  malloc_usable_size_t _malloc_usable_size = get_system_malloc_usable_size();
#endif
#if defined(TAU_MEMORY_WRAPPER_DYNAMIC) && defined(__GLIBC__)
  cxa_atexit_t _cxa_atexit = get_system_cxa_atexit();
  on_exit_t _on_exit = get_system_on_exit();
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 18))
  cxa_thread_atexit_impl_t _cxa_thread_atexit_impl = get_system_cxa_thread_atexit_impl();
#endif
#endif

  TAU_MEMWRAP_STORE_REL(&malloc_system, _malloc);
  TAU_MEMWRAP_STORE_REL(&calloc_system, _calloc);
  TAU_MEMWRAP_STORE_REL(&realloc_system, _realloc);
  TAU_MEMWRAP_STORE_REL(&free_system, _free);
  TAU_MEMWRAP_STORE_REL(&memalign_system, _memalign);
  TAU_MEMWRAP_STORE_REL(&aligned_alloc_system, _aligned_alloc);
  TAU_MEMWRAP_STORE_REL(&posix_memalign_system, _posix_memalign);
  TAU_MEMWRAP_STORE_REL(&valloc_system, _valloc);
  TAU_MEMWRAP_STORE_REL(&pvalloc_system, _pvalloc);
  TAU_MEMWRAP_STORE_REL(&puts_system, _puts);
#if defined(__GLIBC__)
  TAU_MEMWRAP_STORE_REL(&malloc_usable_size_system, _malloc_usable_size);
#endif
#if defined(TAU_MEMORY_WRAPPER_DYNAMIC) && defined(__GLIBC__)
  TAU_MEMWRAP_STORE_REL(&cxa_atexit_system, _cxa_atexit);
  TAU_MEMWRAP_STORE_REL(&on_exit_system, _on_exit);
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 18))
  TAU_MEMWRAP_STORE_REL(&cxa_thread_atexit_impl_system, _cxa_thread_atexit_impl);
#endif
#endif
}

/* Eagerly resolve all wrapped libc symbols in a single batch on the first
 * safe wrapper call (and in a shared-library constructor).
 *
 * Resolving symbols lazily on first use of each wrapper is unsafe under
 * LD_PRELOAD with glibc: if the first realloc() (or free()/calloc()) occurs
 * from inside glibc's own _dlerror_run() (e.g., __vasprintf_internal()
 * formatting a failed dlopen() error string during libiomp5.so init), a
 * nested dlsym(RTLD_NEXT, "realloc") re-enters _dlerror_run() and frees the
 * outer dlopen()'s live dl_action_result struct onto the 32-byte tcache.
 * The outer _dlerror_run() then writes errcode/malloced into that freed
 * chunk, corrupting the tcache free list and causing SIGSEGV on the next
 * 32-byte allocation.
 *
 * Resolving into local temporaries while resolve_owner == self (or
 * resolve_in_progress == 1) ensures any recursive allocations inside dlsym()
 * consistently use bootstrap_alloc()/bootstrap_free() before all *_system
 * pointers are published together with release semantics. */
static void resolve_all_system_functions(void)
{
  if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
    return;
  }

#ifdef TAU_MULTITHREAD
  {
    uintptr_t self = memory_wrapper_self_id();
    if (TAU_MEMWRAP_LOAD_ACQ(&resolve_owner) == self) {
      return;
    }
    pthread_mutex_lock(&resolve_mutex);
    if (!TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
      TAU_MEMWRAP_STORE_REL(&resolve_owner, self);
      resolve_all_system_functions_locked();
      TAU_MEMWRAP_STORE_REL(&resolve_owner, (uintptr_t)0);
      TAU_MEMWRAP_STORE_REL(&system_fns_resolved, 1);
    }
    pthread_mutex_unlock(&resolve_mutex);
  }
#else
  if (!resolve_in_progress) {
    resolve_in_progress = 1;
    resolve_all_system_functions_locked();
    resolve_in_progress = 0;
    TAU_MEMWRAP_STORE_REL(&system_fns_resolved, 1);
  }
#endif
}

#if defined(TAU_MEMORY_WRAPPER_DYNAMIC) && (defined(__GNUC__) || defined(__clang__))
/* Belt-and-suspenders: ensure all libc allocator handles are resolved before
 * main() even for pure-C programs that call dlopen() before their first
 * malloc(). */
__attribute__((constructor))
static void memory_wrapper_early_resolve(void)
{
  resolve_all_system_functions();
}
#endif

// Memory for bootstrapping.  Must not be static.
char bootstrap_heap[BOOTSTRAP_HEAP_SIZE];
char * bootstrap_base = bootstrap_heap;


static inline
int is_bootstrap(void * ptr)
{
  char const * const p = (char*)ptr;
  return (p >= bootstrap_heap) && (p < bootstrap_heap + BOOTSTRAP_HEAP_SIZE);
}

static
void * bootstrap_alloc(size_t align, size_t size)
{
  char * old_base;
  char * ptr;
  char * new_base;

  // Check alignment.  Default alignment is sizeof(long)
  if(!align) {
    align = sizeof(long);

    if (size < align) {
      // Align to the next lower power of two
      align = size;
      while (align & (align-1)) {
        align &= align-1;
      }
      if (!align) {
        align = 1;
      }
    }
  }

  /* Lock-free bump allocation so concurrent or recursive bootstrap calls
   * (including inside dlsym()) cannot corrupt bootstrap_base or deadlock. */
  do {
    old_base = TAU_MEMWRAP_LOAD_ACQ(&bootstrap_base);
    ptr = (char*)(((size_t)old_base + (align-1)) & ~(align-1));

    /* Guard against both heap exhaustion and pointer wrap-around on huge size. */
    if (ptr < old_base || ptr >= (bootstrap_heap + BOOTSTRAP_HEAP_SIZE) ||
        size >= (size_t)((bootstrap_heap + BOOTSTRAP_HEAP_SIZE) - ptr)) {
      // These calls are unsafe, but we're about to die anyway.
      printf("TAU bootstrap heap exceeded.  Increase BOOTSTRAP_HEAP_SIZE in " __FILE__ " and try again.\n");
      fflush(stdout);
      exit(1);
    }
    new_base = ptr + size;
  } while (!TAU_MEMWRAP_CAS(&bootstrap_base, &old_base, new_base));

  return (void*)ptr;
}

static inline
void bootstrap_free(void * ptr)
{
//  if (is_bootstrap(ptr)) {
//    // Do nothing: bootstrap memory is deallocated on program exit
//  }
}

static void * bootstrap_realloc(void * ptr, size_t size)
{
  malloc_t sys_malloc;
  void * fresh;

  if (size == 0) {
    bootstrap_free(ptr);
    return NULL;
  }

  sys_malloc = TAU_MEMWRAP_LOAD_ACQ(&malloc_system);
  fresh = sys_malloc ? sys_malloc(size) : bootstrap_alloc(0, size);
  if (fresh) {
    size_t avail = is_bootstrap(fresh)
        ? (size_t)((char *)fresh - (char *)ptr)
        : (size_t)((bootstrap_heap + BOOTSTRAP_HEAP_SIZE) - (char *)ptr);
    memcpy(fresh, ptr, size < avail ? size : avail);
  }
  return fresh;
}

/*********************************************************************
 * Wrapper enable/disable
 ********************************************************************/

/* Per-thread memory-wrapper control state.
 *   disabled       : lifecycle flag (1 = unarmed or permanently shut down,
 *                    0 = armed for user allocation tracking).
 *   suppress_depth : nesting counter (> 0 while inside TAU runtime routines,
 *                    memory/puts wrappers, or async signal handlers).
 * Wrapping is active only when both disabled == 0 and suppress_depth == 0. */
typedef struct {
  int disabled;
  int suppress_depth;
  int in_use;
  void * active_free_check;
} memory_wrapper_tls_t;

static inline int memory_wrapper_is_suppressed(memory_wrapper_tls_t const * state)
{
  return (state->disabled | state->suppress_depth) != 0;
}

#ifdef TAU_MULTITHREAD
#define TAU_MEMWRAP_TLS_SLAB_SLOTS 256

typedef struct {
  memory_wrapper_tls_t state;
  char _pad[64 - sizeof(memory_wrapper_tls_t)];
} memory_wrapper_tls_slot_t;

typedef struct memory_wrapper_tls_slab {
  memory_wrapper_tls_slot_t slots[TAU_MEMWRAP_TLS_SLAB_SLOTS];
  struct memory_wrapper_tls_slab * next;
} memory_wrapper_tls_slab_t;

#if defined(__GNUC__) || defined(__clang__)
static memory_wrapper_tls_slab_t tls_initial_slab __attribute__((aligned(64)));
#else
static memory_wrapper_tls_slab_t tls_initial_slab;
#endif

static void memory_wrapper_tls_destroy(void * arg)
{
  memory_wrapper_tls_t * state = (memory_wrapper_tls_t*)arg;
  if (state) {
    state->disabled = 1;
    state->suppress_depth = 0;
    state->active_free_check = NULL;
    TAU_MEMWRAP_STORE_REL(&state->in_use, 0);
  }
}

static memory_wrapper_tls_t * memory_wrapper_tls_alloc(void)
{
  memory_wrapper_tls_slab_t * slab = &tls_initial_slab;
  memory_wrapper_tls_slab_t * last = slab;

  while (slab) {
    int i;
    for (i = 0; i < TAU_MEMWRAP_TLS_SLAB_SLOTS; ++i) {
      if (!TAU_MEMWRAP_LOAD_ACQ(&slab->slots[i].state.in_use)) {
        int expected = 0;
        if (TAU_MEMWRAP_CAS(&slab->slots[i].state.in_use, &expected, 1)) {
          return &slab->slots[i].state;
        }
      }
    }
    last = slab;
    slab = TAU_MEMWRAP_LOAD_ACQ(&slab->next);
  }

  /* All existing slabs are occupied by live threads; grow with an async-signal-safe
   * anonymous mmap slab rather than calling malloc() or exhausting bootstrap_heap. */
  {
    void * mem = mmap(NULL, sizeof(memory_wrapper_tls_slab_t),
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
      return (memory_wrapper_tls_t*)bootstrap_alloc(64, sizeof(memory_wrapper_tls_t));
    }
    memory_wrapper_tls_slab_t * new_slab = (memory_wrapper_tls_slab_t*)mem;
    new_slab->slots[0].state.in_use = 1;
    new_slab->next = NULL;

    for (;;) {
      memory_wrapper_tls_slab_t * expected_next = NULL;
      if (TAU_MEMWRAP_CAS(&last->next, &expected_next, new_slab)) {
        break;
      }
      last = expected_next;
      while (TAU_MEMWRAP_LOAD_ACQ(&last->next)) {
        last = TAU_MEMWRAP_LOAD_ACQ(&last->next);
      }
    }
    return &new_slab->slots[0].state;
  }
}

static int multithread_initialized = 0;

void multithread_init(void)
{
  pthread_key_create(&flag_key, memory_wrapper_tls_destroy);
  TAU_MEMWRAP_STORE_REL(&multithread_initialized, 1);
}

static inline memory_wrapper_tls_t * memory_wrapper_tls_state(void)
{
  memory_wrapper_tls_t * state;

  if (!TAU_MEMWRAP_LOAD_ACQ(&multithread_initialized)) {
    pthread_once(&multithread_init_once, multithread_init);
  }

  state = (memory_wrapper_tls_t*)pthread_getspecific(flag_key);
  if (!state) {
    memory_wrapper_tls_t * existing;
    state = memory_wrapper_tls_alloc();
    // Start unarmed; TauInit / RtsLayer::RegisterThread arms the wrapper.
    state->disabled = 1;
    state->suppress_depth = 0;
    state->active_free_check = NULL;
    /* If an async signal already installed flag_key on this thread while we
     * were allocating, release our extra slot and reuse the installed one. */
    existing = (memory_wrapper_tls_t*)pthread_getspecific(flag_key);
    if (existing) {
      TAU_MEMWRAP_STORE_REL(&state->in_use, 0);
      return existing;
    }
    // Update thread specific data
    pthread_setspecific(flag_key, (void*)state);
  }

  return state;
}

/* Async-signal-safe, allocation-free lookup of an already-installed TLS slot.
 * Returns NULL when threading is not initialized or this thread has no slot
 * (either unarmed or already torn down in pthread_exit). */
static inline memory_wrapper_tls_t * memory_wrapper_tls_peek(void)
{
  if (!TAU_MEMWRAP_LOAD_ACQ(&multithread_initialized)) {
    return NULL;
  }
  return (memory_wrapper_tls_t*)pthread_getspecific(flag_key);
}

int * memory_wrapper_disabled_flag(void)
{
  return &memory_wrapper_tls_state()->disabled;
}
#else

static memory_wrapper_tls_t memory_wrapper_process_state = { 1, 0, 1, NULL };
static inline memory_wrapper_tls_t * memory_wrapper_tls_state(void)
{
  return &memory_wrapper_process_state;
}

static inline memory_wrapper_tls_t * memory_wrapper_tls_peek(void)
{
  return &memory_wrapper_process_state;
}

int * memory_wrapper_disabled_flag(void)
{
  return &memory_wrapper_process_state.disabled;
}
#endif

/* Lifecycle enable: arm memory wrapping on the calling thread. Must only be
 * called from normal (non-signal) context during TAU init or thread
 * registration. Synchronizes suppress_depth with any enclosing insideTAU
 * frames before clearing disabled so wrapping stays suppressed until those
 * outer TAU scopes exit. */
void memory_wrapper_enable(void)
{
  memory_wrapper_tls_t * state;
  if (Tau_global_getLightsOut()) {
    return;
  }
  state = memory_wrapper_tls_state();
  if (state->disabled) {
    int depth = Tau_global_get_insideTAU();
    if (depth > state->suppress_depth) {
      state->suppress_depth = depth;
    }
    TAU_MEMWRAP_SIGNAL_FENCE();
    state->disabled = 0;
  }
}

/* Lifecycle disable: disarm memory wrapping on the calling thread (e.g., at
 * shutdown or atexit). Does not allocate a TLS slot if none exists. */
void memory_wrapper_disable(void)
{
  memory_wrapper_tls_t * state = memory_wrapper_tls_peek();
  if (state) {
    state->disabled = 1;
  }
}

/* Paired, async-signal-safe suppression nesting for insideTAU guards,
 * wrappers, and signal handlers. Never allocates a TLS slot and never alters
 * the lifecycle disabled flag, so exiting a nested scope or signal handler
 * cannot re-enable a disarmed, unarmed, or exiting thread. */
void memory_wrapper_push_suppress(void)
{
  memory_wrapper_tls_t * state = memory_wrapper_tls_peek();
  if (state) {
    ++state->suppress_depth;
  }
}

void memory_wrapper_pop_suppress(void)
{
  memory_wrapper_tls_t * state = memory_wrapper_tls_peek();
  if (state && state->suppress_depth > 0) {
    --state->suppress_depth;
  }
}

int memory_wrapper_init(void)
{
  static int init = 0;
  if (TAU_MEMWRAP_LOAD_ACQ(&init)) return 0;

#ifdef TAU_MULTITHREAD
  pthread_once(&multithread_init_once, multithread_init);
#endif

#ifdef TAU_MEMORY_WRAPPER_DYNAMIC
  if (!Tau_init_check_dl_initialized()) {
    return 1;
  }
#endif

#ifdef TAU_MULTITHREAD
  pthread_mutex_lock(&resolve_mutex);
  if (!TAU_MEMWRAP_LOAD_ACQ(&init)) {
    Tau_memory_wrapper_register_suppression(memory_wrapper_push_suppress, memory_wrapper_pop_suppress);
    Tau_memory_wrapper_register(memory_wrapper_enable, memory_wrapper_disable);
    TAU_MEMWRAP_STORE_REL(&init, 1);
  }
  pthread_mutex_unlock(&resolve_mutex);
#else
  Tau_memory_wrapper_register_suppression(memory_wrapper_push_suppress, memory_wrapper_pop_suppress);
  Tau_memory_wrapper_register(memory_wrapper_enable, memory_wrapper_disable);
  TAU_MEMWRAP_STORE_REL(&init, 1);
#endif
  return 0;
}

/*********************************************************************
 * malloc
 ********************************************************************/

void * malloc_wrapper(size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&malloc_system)) {
      return bootstrap_alloc(0, size);
    }

    if (memory_wrapper_init()) {
      return malloc_system(size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return malloc_system(size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_malloc(size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}


/*********************************************************************
 * calloc
 ********************************************************************/

void * calloc_wrapper(size_t count, size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&calloc_system)) {
      /* Reject count * size overflow before calling bootstrap_alloc(). */
      if (count != 0 && size > ((size_t)-1) / count) {
        errno = ENOMEM;
        return NULL;
      }
      {
        size_t const total = size * count;
        char * ptr = (char*)bootstrap_alloc(0, total);
        char const * const end = ptr + total;
        char * p = ptr;
        while (p < end) {
          *p = (char)0;
          ++p;
        }
        return (void *)ptr;
      }
    }

    if (memory_wrapper_init()) {
      return calloc_system(count, size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return calloc_system(count, size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_calloc(count, size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * realloc
 ********************************************************************/

void * realloc_wrapper(void * ptr, size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (ptr && is_bootstrap(ptr)) {
      return bootstrap_realloc(ptr, size);
    }

    if (!TAU_MEMWRAP_LOAD_ACQ(&realloc_system)) {
      return bootstrap_alloc(0, size);
    }

    if (memory_wrapper_init()) {
      return realloc_system(ptr, size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  if (ptr && is_bootstrap(ptr)) {
    return bootstrap_realloc(ptr, size);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      if (ptr && TAU_MEMWRAP_LOAD_ACQ(&tau_memory_has_guarded_allocs) &&
          !Tau_global_getLightsOut()) {
        void * res = NULL;
        if (Tau_memory_realloc_if_guarded(ptr, size, &res)) {
          return res;
        }
      }
      return realloc_system(ptr, size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_realloc(ptr, size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

void * reallocarray_wrapper(void * ptr, size_t nmemb, size_t size)
{
  if (nmemb != 0 && size > ((size_t)-1) / nmemb) {
    errno = ENOMEM;
    return NULL;
  }
  return realloc_wrapper(ptr, nmemb * size);
}

#if defined(__GLIBC__)
size_t malloc_usable_size_wrapper(void * ptr)
{
  if (!ptr || is_bootstrap(ptr)) {
    return 0;
  }

  if (TAU_MEMWRAP_LOAD_ACQ(&tau_memory_has_guarded_allocs)) {
    size_t usable = 0;
    if (Tau_memory_usable_size_if_guarded(ptr, &usable)) {
      return usable;
    }
  }

  resolve_all_system_functions();
  if (!TAU_MEMWRAP_LOAD_ACQ(&malloc_usable_size_system)) {
    return 0;
  }
  return malloc_usable_size_system(ptr);
}
#endif

/*********************************************************************
 * free
 ********************************************************************/

void free_wrapper(void * ptr)
{
  static int bootstrapped = 0;

  if (!ptr) {
    return;
  }

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&free_system)) {
      bootstrap_free(ptr);
      return;
    }

    if (memory_wrapper_init()) {
      if (is_bootstrap(ptr)) {
        bootstrap_free(ptr);
      } else {
        free_system(ptr);
      }
      return;
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      if (is_bootstrap(ptr)) {
        bootstrap_free(ptr);
      } else if (ptr == tls->active_free_check) {
        /* Re-entrant free(ptr) from glibc's _dl_update_slotinfo() while the
         * outer free_wrapper(ptr) is querying Tau_memory_is_tau_allocation();
         * the outer frame still owns freeing ptr. */
        return;
      } else if (!Tau_global_getLightsOut()) {
        if (!TAU_MEMWRAP_LOAD_ACQ(&tau_memory_has_guarded_allocs) ||
            !Tau_memory_free_if_guarded(ptr)) {
          free_system(ptr);
        }
      }
    } else {
      int handled;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      tls->active_free_check = ptr;
      handled = Tau_memory_wrapper_free(ptr, free_system, &tls->active_free_check);
      tls->active_free_check = NULL;
      if (!handled) {
        if (is_bootstrap(ptr)) {
          bootstrap_free(ptr);
        } else {
          free_system(ptr);
        }
      }
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
    }
  }
}


/*********************************************************************
 * memalign
 ********************************************************************/

void * memalign_wrapper(size_t alignment, size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&memalign_system)) {
      if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
        errno = ENOSYS;
        return NULL;
      }
      return bootstrap_alloc(alignment, size);
    }

    if (memory_wrapper_init()) {
      return memalign_system(alignment, size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return memalign_system(alignment, size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_memalign(alignment, size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * aligned_alloc
 ********************************************************************/

void * aligned_alloc_wrapper(size_t alignment, size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&aligned_alloc_system)) {
      if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
        errno = ENOSYS;
        return NULL;
      }
      return bootstrap_alloc(alignment, size);
    }

    if (memory_wrapper_init()) {
      return aligned_alloc_system(alignment, size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return aligned_alloc_system(alignment, size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_aligned_alloc(alignment, size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * posix_memalign
 ********************************************************************/

int posix_memalign_wrapper(void ** ptr, size_t alignment, size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&posix_memalign_system)) {
      if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
        return ENOSYS;
      }
      *ptr = bootstrap_alloc(alignment, size);
      return 0;
    }

    if (memory_wrapper_init()) {
      return posix_memalign_system(ptr, alignment, size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return posix_memalign_system(ptr, alignment, size);
    } else {
      int res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_posix_memalign(ptr, alignment, size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * valloc
 ********************************************************************/

void * valloc_wrapper(size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&valloc_system)) {
      if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
        errno = ENOSYS;
        return NULL;
      }
      return bootstrap_alloc(PAGE_SIZE, size);
    }

    if (memory_wrapper_init()) {
      return valloc_system(size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return valloc_system(size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_valloc(size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * pvalloc
 ********************************************************************/

void * pvalloc_wrapper(size_t size)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&pvalloc_system)) {
      if (TAU_MEMWRAP_LOAD_ACQ(&system_fns_resolved)) {
        errno = ENOSYS;
        return NULL;
      }
      size = (size + PAGE_SIZE-1) & ~(PAGE_SIZE-1);
      return bootstrap_alloc(PAGE_SIZE, size);
    }

    if (memory_wrapper_init()) {
      return pvalloc_system(size);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return pvalloc_system(size);
    } else {
      void * res;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      res = Tau_pvalloc(size, TAU_MEMORY_UNKNOWN_FILE, TAU_MEMORY_UNKNOWN_LINE);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return res;
    }
  }
}

/*********************************************************************
 * puts
 * We need to wrap puts simply so we don't generate a false positive
 * on printf() statememts.  puts will allocate some memory to buffer
 * output, and TAU will report it as a leak otherwise.
 ********************************************************************/

int puts_wrapper(const char *s)
{
  static int bootstrapped = 0;

  if (!TAU_MEMWRAP_LOAD_ACQ(&bootstrapped)) {
    resolve_all_system_functions();

    if (!TAU_MEMWRAP_LOAD_ACQ(&puts_system)) {
      return 0;
    }

    if (memory_wrapper_init()) {
      return puts_system(s);
    }

    TAU_MEMWRAP_STORE_REL(&bootstrapped, 1);
  }

  {
    memory_wrapper_tls_t * tls = memory_wrapper_tls_state();
    if (memory_wrapper_is_suppressed(tls)) {
      return puts_system(s);
    } else {
      int ret;
      ++tls->suppress_depth;
      TAU_MEMWRAP_SIGNAL_FENCE();
      ret = puts_system(s);
      TAU_MEMWRAP_SIGNAL_FENCE();
      --tls->suppress_depth;
      return ret;
    }
  }
}

#if defined(TAU_MEMORY_WRAPPER_DYNAMIC) && defined(__GLIBC__)
/*********************************************************************
 * __cxa_atexit / on_exit
 * glibc's __internal_atexit() holds the non-recursive __exit_funcs_lock
 * across __new_exitfn()'s calloc() when growing the 32-entry exit list.
 * Suppress memory wrapping across exit-handler registration so:
 *   1. Intercepted calloc() cannot re-enter __cxa_atexit (via lazy C++
 *      statics in TAU, tracers, or plugins) and self-deadlock on
 *      __exit_funcs_lock.
 *   2. glibc's never-freed exit_function_list chunks are not reported
 *      as false-positive user memory leaks.
 * Uses allocation-free memory_wrapper_tls_peek() so early startup calls
 * before TAU arms a thread pass straight through.
 ********************************************************************/

int cxa_atexit_wrapper(void (*func)(void *), void * arg, void * dso_handle)
{
  memory_wrapper_tls_t * tls = memory_wrapper_tls_peek();
  int suppress = (tls != NULL && !memory_wrapper_is_suppressed(tls));
  cxa_atexit_t fn;
  int ret;

  if (suppress) {
    ++tls->suppress_depth;
    TAU_MEMWRAP_SIGNAL_FENCE();
  }

  fn = TAU_MEMWRAP_LOAD_ACQ(&cxa_atexit_system);
  if (!fn) {
    resolve_all_system_functions();
    fn = TAU_MEMWRAP_LOAD_ACQ(&cxa_atexit_system);
  }

  ret = fn ? fn(func, arg, dso_handle) : -1;

  if (suppress) {
    TAU_MEMWRAP_SIGNAL_FENCE();
    --tls->suppress_depth;
  }
  return ret;
}

int on_exit_wrapper(void (*func)(int, void *), void * arg)
{
  memory_wrapper_tls_t * tls = memory_wrapper_tls_peek();
  int suppress = (tls != NULL && !memory_wrapper_is_suppressed(tls));
  on_exit_t fn;
  int ret;

  if (suppress) {
    ++tls->suppress_depth;
    TAU_MEMWRAP_SIGNAL_FENCE();
  }

  fn = TAU_MEMWRAP_LOAD_ACQ(&on_exit_system);
  if (!fn) {
    resolve_all_system_functions();
    fn = TAU_MEMWRAP_LOAD_ACQ(&on_exit_system);
  }

  ret = fn ? fn(func, arg) : -1;

  if (suppress) {
    TAU_MEMWRAP_SIGNAL_FENCE();
    --tls->suppress_depth;
  }
  return ret;
}

#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 18))
/* glibc's __cxa_thread_atexit_impl() allocates a libc-internal dtor_list node
 * via calloc() to register a C++ thread_local destructor (distinct from the
 * user object's own constructor allocations, which run before this call).
 * Suppress wrapping across registration so libc TLS-dtor bookkeeping neither
 * inflates user Heap Allocate/Free counts nor produces false leaks if the
 * thread's TLS destructors run after Tau_memory_wrapper_disable(). */
int cxa_thread_atexit_impl_wrapper(void (*func)(void *), void * obj, void * dso_symbol)
{
  memory_wrapper_tls_t * tls = memory_wrapper_tls_peek();
  int suppress = (tls != NULL && !memory_wrapper_is_suppressed(tls));
  cxa_thread_atexit_impl_t fn;
  int ret;

  if (suppress) {
    ++tls->suppress_depth;
    TAU_MEMWRAP_SIGNAL_FENCE();
  }

  fn = TAU_MEMWRAP_LOAD_ACQ(&cxa_thread_atexit_impl_system);
  if (!fn) {
    resolve_all_system_functions();
    fn = TAU_MEMWRAP_LOAD_ACQ(&cxa_thread_atexit_impl_system);
  }

  ret = fn ? fn(func, obj, dso_symbol) : -1;

  if (suppress) {
    TAU_MEMWRAP_SIGNAL_FENCE();
    --tls->suppress_depth;
  }
  return ret;
}
#endif
#endif

/*********************************************************************
 * EOF
 ********************************************************************/
