/**
 * VampirTrace
 * http://www.tu-dresden.de/zih/vampirtrace
 *
 * Copyright (c) 2005-2008, ZIH, TU Dresden, Federal Republic of Germany
 *
 * Copyright (c) 1998-2005, Forschungszentrum Juelich GmbH, Federal
 * Republic of Germany
 *
 * See the file COPYRIGHT in the package base directory for details
 **/

/*****************************************************************************
 **			TAU Portable Profiling Package			    **
 **			http://www.cs.uoregon.edu/research/tau	            **
 *****************************************************************************
 **    Copyright 2008  						   	    **
 **    Department of Computer and Information Science, University of Oregon **
 **    Advanced Computing Laboratory, Los Alamos National Laboratory        **
 ****************************************************************************/
/*****************************************************************************
 **	File 		: Comp_gnu.cpp  				    **
 **	Description 	: TAU Profiling Package				    **
 **	Contact		: tau-bugs@cs.uoregon.edu               	    **
 **	Documentation	: See http://www.cs.uoregon.edu/research/tau        **
 **                                                                         **
 **      Description     : This file contains the hooks for GNU based       **
 **                        compiler instrumentation                         **
 **                                                                         **
 *****************************************************************************/

#ifndef TAU_XLC

#include <TAU.h>
#include <Profile/TauInit.h>
#include <Profile/TauBfd.h>

#include <atomic>
#include <vector>
#include <mutex>
#ifndef TAU_WINDOWS
#include <pthread.h>
#endif

#include <tau_internal.h>

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
// #include <dirent.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#ifdef TAU_OPENMP
#  include <omp.h>
#endif /* TAU_OPENMP */

#include <Profile/TauBfd.h>
#include <Profile/TauInit.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <dlfcn.h>
#ifdef TAU_HAVE_CORESYMBOLICATION
#include "CoreSymbolication.h"
#endif
#endif /* __APPLE__ */

using namespace std;

/*
 *-----------------------------------------------------------------------------
 * Simple hash table to map function addresses to region names/identifier
 *-----------------------------------------------------------------------------
 */

struct HashNode
{
  HashNode() : fi(NULL), excluded(false)
  { }

  TauBfdInfo info;		///< Filename, line number, etc.
  FunctionInfo * fi;		///< Function profile information
  bool excluded;			///< Is function excluded from profiling?
};

struct HashTable : public TAU_HASH_MAP<unsigned long, HashNode*>
{
  HashTable() {
    Tau_init_initializeTAU();
  }
  virtual ~HashTable() {
    Tau_destructor_trigger();
  }
};

static std::mutex & theMutex() {
  static std::mutex mtx;
  return mtx;
}

static HashTable & TheHashTable()
{
  static HashTable htab;
  return htab;
}

static TAU_HASH_MAP<unsigned long, HashNode*>& TheLocalHashTable(){
  static thread_local TAU_HASH_MAP<unsigned long, HashNode*> lhtab;
  return lhtab;
}

/*
 * Get symbol table by using BFD
 */
static void issueBfdWarningIfNecessary()
{
#ifndef TAU_BFD
  static bool warningIssued = false;
  if (!warningIssued) {
#ifndef __APPLE__
    fprintf(stderr,"TAU Warning: Comp_gnu - "
        "BFD is not available during TAU build. Symbols may not be resolved!\n");
    fflush(stderr);
#endif
    warningIssued = true;
  }
#endif
}

static bool isIfxCallsiteThunk(char const * funcname)
{
  // Intel ifx with -finstrument-functions emits synthetic call-site forwarding
  // thunks named <callee>.t<N>p[.t<M>p...] (e.g. binvcrhs_.t2768p.t2769p.t2770p).
  for (const char *p = strstr(funcname, ".t"); p != NULL; p = strstr(p + 2, ".t")) {
    const char *q = p + 2;
    if (*q >= '0' && *q <= '9') {
      while (*q >= '0' && *q <= '9') ++q;
      if (*q == 'p' && (q[1] == '\0' || q[1] == '.')) {
        return true;
      }
    }
  }
  return false;
}

static bool isNvtxRangeFunc(char const * funcname)
{
  // Header-only CUDA NVTX v3 (nvtxImplCore.h / nvtx3.hpp) range helpers
  // start/stop TAU timers inside CUPTI callbacks. Compiler-instrumenting
  // the wrapper itself causes an unavoidable LIFO timer-stack overlap
  // (wrapper enter -> NVTX timer start -> wrapper exit, or wrapper enter ->
  // NVTX timer stop). Match the exact NVTX range API prefixes (covering both
  // public wrappers and their *_impl_init_v3 helpers) and the nvtx3:: C++
  // namespace without over-excluding unrelated user functions.
  return (strncmp(funcname, "nvtxRangePush", 13) == 0)
      || (strncmp(funcname, "nvtxRangePop", 12) == 0)
      || (strncmp(funcname, "nvtxRangeStart", 14) == 0)
      || (strncmp(funcname, "nvtxRangeEnd", 12) == 0)
      || (strncmp(funcname, "nvtxDomainRangePush", 19) == 0)
      || (strncmp(funcname, "nvtxDomainRangePop", 18) == 0)
      || (strncmp(funcname, "nvtxDomainRangeStart", 20) == 0)
      || (strncmp(funcname, "nvtxDomainRangeEnd", 18) == 0)
      || (strncmp(funcname, "_ZN5nvtx3", 9) == 0)
      || (strncmp(funcname, "_ZNK5nvtx3", 10) == 0)
      || (strncmp(funcname, "nvtx3::", 7) == 0);
}

bool isExcluded(char const * funcname)
{
  return funcname && (
      // Intel compiler static initializer
      (strcmp(funcname, "__sti__$E") == 0)
      // Intel ifx compiler-generated call-site forwarding thunks
      || isIfxCallsiteThunk(funcname)
      // Header-only CUDA NVTX v3 range push/pop wrappers (start/stop TAU timers)
      || isNvtxRangeFunc(funcname)
      // Tau Profile wrappers
      || strstr(funcname, "Tau_Profile_Wrapper"));
}

void updateHashTable(unsigned long addr, const char *funcname)
{
  HashNode * hn = TheLocalHashTable()[addr];
  if (!hn) {
    std::lock_guard<std::mutex> lck (theMutex());
    hn = TheHashTable()[addr];
    if (!hn) {
      hn = new HashNode;
      TheHashTable()[addr] = hn;
    }
    TheLocalHashTable()[addr] = hn;
  }
  hn->info.funcname = funcname;
  hn->excluded = isExcluded(funcname);
}

extern "C" void Tau_profile_exit_all_threads(void);

static std::atomic<int> executionFinished{0};
static std::atomic<bool> compGnuInitialized{false};
static std::atomic<uintptr_t> compGnuInitThread{0};
static std::mutex compGnuInitMutex;

/* Non-zero per-thread token used only during one-time cold-start init to
 * detect same-thread re-entry without touching dynamic TLS (__tls_get_addr)
 * before TauInternalFunctionGuard is active. */
static inline uintptr_t compGnuSelfThreadToken()
{
#if defined(TAU_WINDOWS)
  uintptr_t id = static_cast<uintptr_t>(GetCurrentThreadId());
#else
  uintptr_t id = static_cast<uintptr_t>(pthread_self());
#endif
  return id ? id : static_cast<uintptr_t>(1);
}

void runOnExit();

static void compGnuInitOnceFn()
{
  struct CompGnuInitReentryGuard {
    CompGnuInitReentryGuard() {
      compGnuInitThread.store(compGnuSelfThreadToken(), std::memory_order_release);
    }
    ~CompGnuInitReentryGuard() {
      compGnuInitThread.store(0, std::memory_order_release);
    }
  } init_guard;

  Tau_init_initializeTAU();

  {
    TauInternalFunctionGuard protects_this_region;
    tau_bfd_handle_t bfdUnitHandle = Tau_bfd_getDefaultUnit();
    issueBfdWarningIfNecessary();

    // Create hashtable entries for all symbols in the executable
    // via a fast scan of the executable's symbol table.
    // It makes sense to load the entire symbol table because all
    // symbols in the executable are likely to be encountered
    // during the run
    Tau_bfd_processBfdExecInfo(bfdUnitHandle, updateHashTable);

    TheUsingCompInst() = 1;

    // For UPC: Initialize the node
    if (RtsLayer::myNode() == -1) {
      TAU_PROFILE_SET_NODE(0);
    }

    // we register this here at the end so that it is called
    // before the VT objects are destroyed.  Objects are destroyed and atexit targets are
    // called in the opposite order in which they are created and registered.
    // Note: This doesn't work work VT with MPI, they re-register their atexit routine
    //       During MPI_Init.
    atexit(runOnExit);
  }
  compGnuInitialized.store(true, std::memory_order_release);
}

void runOnExit()
{
  executionFinished.store(1, std::memory_order_release);
  Tau_profile_exit_all_threads();

  // Guard internal hash-table and BFD cleanup without holding insideTAU
  // across Tau_destructor_trigger(), which asserts insideTAU == 0 on entry.
  {
    TauInternalFunctionGuard protects_this_function;

    // clear the hash map to eliminate memory leaks
    HashTable & mytab = TheHashTable();
    for ( TAU_HASH_MAP<unsigned long, HashNode*>::iterator it = mytab.begin(); it != mytab.end(); ++it ) {
      HashNode * node = it->second;
      if (node != NULL && node->fi) {
#ifndef TAU_TBB_SUPPORT
// At the end of a TBB program, it crashes here.
        //delete node->fi;
#endif /* TAU_TBB_SUPPORT */
      }
      delete node;
    }
    mytab.clear();

#ifdef TAU_BFD
    Tau_delete_bfd_units();
#endif
  }
  Tau_destructor_trigger();
}

//
// Instrumentation callback functions
//
extern "C"
{

// Prevent accidental instrumentation of the instrumentation functions
// It's highly unlikely because you'd have to compile TAU with
// -finstrument-functions, but better safe than sorry.

#ifndef MERCURIUM_EXTRA
__attribute__((no_instrument_function))
void __cyg_profile_func_enter(void*, void*);

__attribute__((no_instrument_function))
void _cyg_profile_func_enter(void*, void*);

__attribute__((no_instrument_function))
void __pat_tp_func_entry(const void *, const void *);

__attribute__((no_instrument_function))
void ___cyg_profile_func_enter(void*, void*);

__attribute__((no_instrument_function))
void __cyg_profile_func_exit(void*, void*);

__attribute__((no_instrument_function))
void _cyg_profile_func_exit(void*, void*);

__attribute__((no_instrument_function))
void ___cyg_profile_func_exit(void*, void*);

__attribute__((no_instrument_function))
void __pat_tp_func_return(const void *ea, const void *ra);

__attribute__((no_instrument_function))
void profile_func_enter(void*, void*);

__attribute__((no_instrument_function))
void profile_func_exit(void*, void*);
#endif


#if (defined(TAU_SICORTEX) || defined(TAU_SCOREP))
#pragma weak __cyg_profile_func_enter
#endif /* SICORTEX || TAU_SCOREP */


void __cyg_profile_func_enter(void* func, void* callsite)
{
  HashNode * node;
  /* This is the entry point into TAU from compiler-instrumented codes, so
   * make sure that TAU is ready to go before doing anything else! */

  // Don't profile if we're done executing.
  if (__builtin_expect(executionFinished.load(std::memory_order_relaxed), 0)) {
    return;
  }

  // Serialize one-time TAU + BFD initialization so concurrently starting threads
  // (e.g. OpenMP cold-start inside #pragma omp parallel) wait for init instead
  // of seeing global Tau_init_initializingTAU() == 1 and dropping early timers.
  // Keep fast-path and cold-start guards off foreign-DSO dynamic TLS before
  // TauInternalFunctionGuard is active.
  if (__builtin_expect(!compGnuInitialized.load(std::memory_order_acquire), 0)) {
    if (compGnuInitThread.load(std::memory_order_acquire) == compGnuSelfThreadToken()) {
      return;
    }
#ifdef TAU_USE_TLS
    // Do not trigger Comp_gnu init mid-way through an external TAU internal/init
    // call on this thread; wait until normal user execution enters.
    // (_Tau_global_insideTAU lives in libTAU.so's own TLS block.)
    if (Tau_global_get_insideTAU() > 0) return;
#endif
    // Use a mutex rather than std::call_once because libstdc++'s call_once
    // materializes libstdc++.so's dynamic TLS (__once_callable -> __tls_get_addr
    // -> malloc(32)) before TauInternalFunctionGuard is active, causing a
    // false-positive 32-byte leak under tau_exec -memory.
    std::lock_guard<std::mutex> init_lck(compGnuInitMutex);
    if (!compGnuInitialized.load(std::memory_order_acquire)) {
      compGnuInitOnceFn();
    }
  }

  // Don't profile if another external path is still initializing or inside TAU.
  if (Tau_init_initializingTAU() || Tau_get_inside_initialize()) return;
  if (Tau_global_get_insideTAU() > 0) return;


  // Convert void * to integer
  void * funcptr = func;
#ifdef __ia64__
  funcptr = *( void ** )func;
#endif
  unsigned long addr = Tau_convert_ptr_to_unsigned_long(funcptr);

  // Quickly get the hash node and discover if this is an excluded function.
  // Sampling and the memory wrapper require us to protect this region,
  // but otherwise we don't pay that overhead. (Sampling because it can
  // interrupt the application anywhere and memory because the hash table
  // lookup allocates memory).
  {
    TauInternalFunctionGuard protects_this_region(
        TauEnv_get_ebs_enabled() || Tau_memory_wrapper_is_registered());

    // Get the hash node

    node = TheLocalHashTable()[addr];
    if (!node) {
      // We must be inside TAU before we lock the database
      TauInternalFunctionGuard protects_this_region;

      std::lock_guard<std::mutex> lck (theMutex());
      node = TheHashTable()[addr];
      if (!node) {
        node = new HashNode;
        // This is a work around for an elusive bug observed at LLNL.
        // Sometimes the new node was not initialized when -optShared was used so
        // TAU_PROFILER_CREATE would not get called and TAU was crashing inside a
        // fi->GetProfileGroup() call because fi was not a valid address.
        // We explicitly initialize the node to work around this.
        node->fi = NULL;
        node->excluded = false;
        TheHashTable()[addr] = node;

      }
      TheLocalHashTable()[addr] =  node;
    }
    // Skip excluded functions
    if (node->excluded) return;
  } // END protected region


  // Construct and start the function timer.  This region needs to be protected
  // in all situations.
  {
    TauInternalFunctionGuard protects_this_region;

    // Get BFD handle
    tau_bfd_handle_t bfdUnitHandle = Tau_bfd_getDefaultUnit();

    // Start the timer if it's not an excluded function
    if (!node->fi) {
#if defined(__APPLE__) && !defined(TAU_HAVE_CORESYMBOLICATION)
      // Resolve via dladdr before acquiring theMutex() so the dynamic loader
      // lock is never taken under theMutex().
      Dl_info apple_dlinfo;
      int apple_dladdr_rc = dladdr((const void *)addr, &apple_dlinfo);
#endif
      std::lock_guard<std::mutex> lck (theMutex());
      if (!node->fi) {
        // Resolve function info if it hasn't already been retrieved
        if (!node->info.probeAddr) {
#if defined(__APPLE__)
#if defined(TAU_HAVE_CORESYMBOLICATION)
          Tau_coresymbolication_resolveInfo(addr, node->info);
#else
          if (apple_dladdr_rc != 0) {
            node->info.probeAddr = addr;
            node->info.filename = strdup(apple_dlinfo.dli_fname);
            node->info.funcname = strdup(apple_dlinfo.dli_sname);
            node->info.lineno = 0; // Apple doesn't give us line numbers.
          }
#endif
#else
          Tau_bfd_resolveBfdInfo(bfdUnitHandle, addr, node->info);
#endif
        }

        //Do not profile this routine, causes crashes with the intel compilers.
        node->excluded = isExcluded(node->info.funcname);
        if (node->excluded) {
          return;
        }

	// TBB: sometimes we get a null filename and function name. In that case
	// exclude that routine.
	if(!node->info.filename || !node->info.funcname) {
		node->excluded = 1;
		return;
	}

        // Build routine name for TAU function info
        unsigned int size = strlen(node->info.funcname) + strlen(node->info.filename) + 128;
        char * routine = (char*)malloc(size);
        if (TauEnv_get_bfd_lookup()) {
          char *dem_name = Tau_demangle_name(node->info.funcname);
          //sprintf(routine, "%s [{%s} {%d,0}]", node->info.funcname, node->info.filename, node->info.lineno);
#ifdef DEBUG_PROF
          printf("name = %s, dem_name = %s\n", node->info.funcname, dem_name);
#endif /* DEBUG_PROF */
          snprintf(routine, size,  "%s [{%s} {%d,0}]", dem_name, node->info.filename, node->info.lineno);
          free(dem_name);
        } else {
          snprintf(routine, size,  "[%s] UNRESOLVED %s ADDR %lx", node->info.funcname, node->info.filename, addr);
        }

        // Create function info
        void * handle = NULL;
        TAU_PROFILER_CREATE(handle, routine, "", TAU_DEFAULT);
        node->fi = (FunctionInfo*)handle;

        // Cleanup
        free((void*)routine);
      }
    }

    if (!node->excluded) {
      //GNU has some internal routines that occur before main in entered. To
      //ensure that a single top-level timer is present start the dummy '.TAU
      //application' timer. -SB
      Tau_create_top_level_timer_if_necessary();
      Tau_start_timer(node->fi, 0, RtsLayer::myThread());
#ifdef TAU_UNWIND
        if(TauEnv_get_region_addresses()) {
          node->fi->StartAddr = addr;
        }
#endif
    }

    if (!(node->fi->GetProfileGroup() & RtsLayer::TheProfileMask())) {
      //printf("COMP_GNU >>>>>>>>>> Excluding: %s, addr: %d, throttled.\n", node->fi->GetName(), addr);
      node->excluded = true;
    }
  } // END protected region
}

void _cyg_profile_func_enter(void* func, void* callsite)
{
  __cyg_profile_func_enter(func, callsite);
}

void __pat_tp_func_entry(const void *ea, const void *ra)
{
  __cyg_profile_func_enter((void *)ea, (void *)ra);

}

void profile_func_enter(void* func, void* callsite)
{
  __cyg_profile_func_enter(func, callsite);
}

void ___cyg_profile_func_enter(void* func, void* callsite)
{
  __cyg_profile_func_enter(func, callsite);
}

#if (defined(TAU_SICORTEX) || defined(TAU_SCOREP))
#pragma weak __cyg_profile_func_exit
#endif /* SICORTEX || TAU_SCOREP */
void __cyg_profile_func_exit(void* func, void* callsite)
{
  // These checks must be done before anything else.

  // Don't profile if we're done executing or still initializing.
  if (__builtin_expect(
          executionFinished.load(std::memory_order_relaxed) ||
          !compGnuInitialized.load(std::memory_order_acquire), 0)) {
    return;
  }

  // Don't profile if we're still initializing externally.
  if (Tau_init_initializingTAU()) return;

  // Don't profile if we're done initializing but have yet to return from the init function
  if (Tau_get_inside_initialize()) return;

  // Don't profile TAU internals. This also prevents reentrancy.
  if (Tau_global_get_insideTAU() > 0) return;

  HashNode * hn;
  unsigned long addr;

  // Quickly get the hash node and discover if this is an excluded function.
  // Sampling and the memory wrapper require us to protect this region,
  // but otherwise we don't pay that overhead. (Sampling because it can
  // interrupt the application anywhere and memory because the hash table
  // lookup allocates memory).
  {
    TauInternalFunctionGuard protects_this_region(
        TauEnv_get_ebs_enabled() || Tau_memory_wrapper_is_registered());

    void * funcptr = func;
#ifdef __ia64__
    funcptr = *( void ** )func;
#endif
    addr = Tau_convert_ptr_to_unsigned_long(funcptr);

    // Get the hash node
    hn = TheLocalHashTable()[addr];
    if(!hn){
        std::lock_guard<std::mutex> lck (theMutex());
        hn = TheHashTable()[addr];
    }
    // Skip excluded functions or functions we didn't enter
    if (!hn || hn->excluded || !hn->fi) return;
  } // END protected region



  // Stop the timer.  This routine is protected so we don't need another guard.
  Tau_stop_timer(hn->fi, RtsLayer::myThread());
#ifdef TAU_UNWIND
  if(TauEnv_get_region_addresses()) {
    hn->fi->StopAddr = addr;
  }
#endif
}


void _cyg_profile_func_exit(void* func, void* callsite)
{
  __cyg_profile_func_exit(func, callsite);
}

void ___cyg_profile_func_exit(void* func, void* callsite)
{
  __cyg_profile_func_exit(func, callsite);
}

void profile_func_exit(void* func, void* callsite)
{
  __cyg_profile_func_exit(func, callsite);
}

void __pat_tp_func_return(const void *ea, const void *ra)
{
  __cyg_profile_func_exit((void *)ea, (void *)ra);
}

#ifdef TAU_FX_AARCH64
int __cxa_thread_atexit(void (*func)(), void *obj,
                                   void *dso_symbol) {
  int __cxa_thread_atexit_impl(void (*)(), void *, void *);
  return __cxa_thread_atexit_impl(func, obj, dso_symbol);
}
#endif /* TAU_FX_AARCH64 */
}    // extern "C"

#endif /* TAU_XLC */
