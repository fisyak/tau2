/****************************************************************************
**			TAU Portable Profiling Package			   **
**			http://www.cs.uoregon.edu/research/tau	           **
*****************************************************************************
**    Copyright 2010  						   	   **
**    Department of Computer and Information Science, University of Oregon **
**    Advanced Computing Laboratory, Los Alamos National Laboratory        **
****************************************************************************/
/****************************************************************************
**	File 		: iowrap_shared.cpp  				   **
**	Description 	: TAU Profiling Package				   **
**	Contact		: tau-bugs@cs.uoregon.edu               	   **
**	Documentation	: See http://www.cs.uoregon.edu/research/tau       **
**                                                                         **
**      Description     : LD_PRELOAD IO wrapper                            **
**                                                                         **
****************************************************************************/

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>

#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <aio.h>

#include <stdarg.h>

#include <aio.h>
#include <sys/uio.h>

#include <setjmp.h>
#include <TAU.h>

#include <inttypes.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <string.h>

#include <Profile/TauIoWrap.h>
#include <iowrap_metadata.h>
#include <Profile/TauPlugin.h>
#include <Profile/TauPluginInternals.h>

// We should forward declare the TauEnv functions, but TAU_ASSERT is defined
// in tau_internal.h, and variadic macros are not supported by pgcc.
// So, for PGI, don't include this header.
#ifndef __PGI
#include <Profile/TauEnv.h>
#endif

#define TAU_WRITE TAU_IO
#define TAU_READ TAU_IO

#define TAU_MAX_FILENAME_LEN 2048

#ifdef O_TMPFILE
#define TAU_OPEN_NEEDS_MODE(flags) (((flags) & O_CREAT) != 0 || ((flags) & O_TMPFILE) == O_TMPFILE)
#else
#define TAU_OPEN_NEEDS_MODE(flags) (((flags) & O_CREAT) != 0)
#endif

#ifdef __APPLE__
// Use __DATA,__interpose on macOS
#define TAU_IOWRAP_FN(name) tau_iowrap_##name
#define TAU_IOWRAP_REAL(name) ((void *)&name)
#define TAU_IOWRAP_GET_REAL(fn_type, name) ((fn_type)(void *)&name)
#define TAU_IOWRAP_INTERPOSE(name) \
  __attribute__((used)) static struct { const void * r; const void * o; } \
  tau_interpose_##name __attribute__((section("__DATA,__interpose"))) = \
  { (const void *)&TAU_IOWRAP_FN(name), (const void *)&name };

// Interposition also intercepts libSystem's own initializer, which does I/O before
// libTAU's thread-local variables can be used; therefore, pass through to
// the underlying functions until TAU is fully intialized.
static volatile int tau_iowrap_ready = 0;
__attribute__((constructor)) static void tau_iowrap_set_ready(void) {
  tau_iowrap_ready = 1;
}
#define Tau_iowrap_checkPassThrough() (!tau_iowrap_ready || Tau_iowrap_checkPassThrough())
#define TAU_IOWRAP_RETURN_UNLESS_READY(value) if (!tau_iowrap_ready) return (value)
#else
#define TAU_IOWRAP_FN(name) name
#define TAU_IOWRAP_REAL(name) dlsym(RTLD_NEXT, #name)
// Don't need interpose on platforms other than macOS
#define TAU_IOWRAP_INTERPOSE(name)
#define TAU_IOWRAP_RETURN_UNLESS_READY(value)

#if defined(__GNUC__) || defined(__clang__)
#define TAU_IOWRAP_LOAD_ACQ(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define TAU_IOWRAP_STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#else
#define TAU_IOWRAP_LOAD_ACQ(p)     (*(p))
#define TAU_IOWRAP_STORE_REL(p, v) (*(p) = (v))
#endif

static void tau_iowrap_load_real_fn(void **slot, const char *sym) {
  if (TAU_IOWRAP_LOAD_ACQ(slot) == NULL) {
    int saved_errno = errno;
    void *fn = dlsym(RTLD_NEXT, sym);
    errno = saved_errno;
    if (fn != NULL) {
      TAU_IOWRAP_STORE_REL(slot, fn);
    }
  }
}

static inline void *tau_iowrap_resolve_slot(void **slot, const char *sym) {
  void *fn = TAU_IOWRAP_LOAD_ACQ(slot);
  if (fn == NULL) {
    tau_iowrap_load_real_fn(slot, sym);
    fn = TAU_IOWRAP_LOAD_ACQ(slot);
  }
  return fn;
}

#define TAU_IOWRAP_GET_REAL(fn_type, name) \
  ((fn_type)tau_iowrap_resolve_slot(&tau_iowrap_slot_##name, #name))

static void *tau_iowrap_slot_fopen = NULL;
static void *tau_iowrap_slot_fopen64 = NULL;
static void *tau_iowrap_slot_fdopen = NULL;
static void *tau_iowrap_slot_freopen = NULL;
static void *tau_iowrap_slot_fclose = NULL;
static void *tau_iowrap_slot_fwrite = NULL;
static void *tau_iowrap_slot_fread = NULL;
static void *tau_iowrap_slot_fcntl = NULL;
static void *tau_iowrap_slot_lseek = NULL;
static void *tau_iowrap_slot_lseek64 = NULL;
static void *tau_iowrap_slot_fseek = NULL;
static void *tau_iowrap_slot_rewind = NULL;
static void *tau_iowrap_slot_write = NULL;
static void *tau_iowrap_slot_pwrite = NULL;
static void *tau_iowrap_slot_pwrite64 = NULL;
static void *tau_iowrap_slot_read = NULL;
static void *tau_iowrap_slot_pread = NULL;
static void *tau_iowrap_slot_pread64 = NULL;
static void *tau_iowrap_slot_readv = NULL;
static void *tau_iowrap_slot_writev = NULL;
static void *tau_iowrap_slot_mkstemp = NULL;
static void *tau_iowrap_slot_tmpfile = NULL;
static void *tau_iowrap_slot_open = NULL;
static void *tau_iowrap_slot_open64 = NULL;
#ifdef AT_FDCWD
static void *tau_iowrap_slot_openat = NULL;
static void *tau_iowrap_slot_openat64 = NULL;
#endif
static void *tau_iowrap_slot_creat = NULL;
static void *tau_iowrap_slot_creat64 = NULL;
static void *tau_iowrap_slot_close = NULL;
static void *tau_iowrap_slot_pipe = NULL;
static void *tau_iowrap_slot_socket = NULL;
static void *tau_iowrap_slot_socketpair = NULL;
#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
static void *tau_iowrap_slot_bind = NULL;
#ifndef _AIX
#ifdef TAU_ENABLE_ACCEPT_WRAPPER
static void *tau_iowrap_slot_accept = NULL;
#endif
#endif
static void *tau_iowrap_slot_connect = NULL;
static void *tau_iowrap_slot_recv = NULL;
static void *tau_iowrap_slot_send = NULL;
static void *tau_iowrap_slot_sendto = NULL;
#ifndef _AIX
static void *tau_iowrap_slot_recvfrom = NULL;
#endif
#endif
static void *tau_iowrap_slot_dup = NULL;
static void *tau_iowrap_slot_dup2 = NULL;
static void *tau_iowrap_slot_popen = NULL;
static void *tau_iowrap_slot_pclose = NULL;
static void *tau_iowrap_slot_aio_read = NULL;
static void *tau_iowrap_slot_aio_write = NULL;
static void *tau_iowrap_slot_aio_error = NULL;
static void *tau_iowrap_slot_aio_return = NULL;
static void *tau_iowrap_slot_aio_suspend = NULL;
static void *tau_iowrap_slot_aio_cancel = NULL;
static void *tau_iowrap_slot_lio_listio = NULL;
#if defined(__GLIBC__) && defined(__GNUC__)
static void *tau_iowrap_slot_vfscanf = NULL;
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))
static void *tau_iowrap_slot___isoc99_vfscanf = NULL;
#endif
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 38))
static void *tau_iowrap_slot___isoc23_vfscanf = NULL;
#endif
#endif
#if defined(__GLIBC__)
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 4))
static void *tau_iowrap_slot___read_chk = NULL;
static void *tau_iowrap_slot___pread_chk = NULL;
#ifdef __USE_LARGEFILE64
static void *tau_iowrap_slot___pread64_chk = NULL;
#endif
static void *tau_iowrap_slot___vfprintf_chk = NULL;
#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
static void *tau_iowrap_slot___recv_chk = NULL;
#ifndef _AIX
static void *tau_iowrap_slot___recvfrom_chk = NULL;
#endif
#endif
#endif /* GLIBC >= 2.4 */
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))
static void *tau_iowrap_slot___fread_chk = NULL;
static void *tau_iowrap_slot___fread_unlocked_chk = NULL;
#ifndef __USE_FILE_OFFSET64
static void *tau_iowrap_slot___open_2 = NULL;
static void *tau_iowrap_slot___openat_2 = NULL;
#endif
#ifdef __USE_LARGEFILE64
static void *tau_iowrap_slot___open64_2 = NULL;
static void *tau_iowrap_slot___openat64_2 = NULL;
#endif
#endif /* GLIBC >= 2.7 */
#endif /* __GLIBC__ */

#if defined(__GNUC__) || defined(__clang__)
/* Eagerly resolve wrapped libc I/O symbols at library load time so runtime
 * I/O calls avoid lazy dlsym(RTLD_NEXT, ...) (preventing first-call data
 * races, dlerror() interference, and late dynamic-linker re-entrancy).
 * Non-fatal: symbols absent from the current link (e.g., aio_* without librt)
 * remain NULL and resolve on demand if ever called. */
__attribute__((constructor))
static void tau_iowrap_eager_resolve(void) {
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fopen, "fopen");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fopen64, "fopen64");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fdopen, "fdopen");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_freopen, "freopen");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fclose, "fclose");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fwrite, "fwrite");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fread, "fread");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fcntl, "fcntl");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_lseek, "lseek");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_lseek64, "lseek64");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_fseek, "fseek");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_rewind, "rewind");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_write, "write");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pwrite, "pwrite");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pwrite64, "pwrite64");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_read, "read");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pread, "pread");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pread64, "pread64");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_readv, "readv");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_writev, "writev");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_mkstemp, "mkstemp");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_tmpfile, "tmpfile");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_open, "open");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_open64, "open64");
#ifdef AT_FDCWD
  tau_iowrap_load_real_fn(&tau_iowrap_slot_openat, "openat");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_openat64, "openat64");
#endif
  tau_iowrap_load_real_fn(&tau_iowrap_slot_creat, "creat");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_creat64, "creat64");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_close, "close");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pipe, "pipe");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_socket, "socket");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_socketpair, "socketpair");
#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
  tau_iowrap_load_real_fn(&tau_iowrap_slot_bind, "bind");
#ifndef _AIX
#ifdef TAU_ENABLE_ACCEPT_WRAPPER
  tau_iowrap_load_real_fn(&tau_iowrap_slot_accept, "accept");
#endif
#endif
  tau_iowrap_load_real_fn(&tau_iowrap_slot_connect, "connect");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_recv, "recv");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_send, "send");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_sendto, "sendto");
#ifndef _AIX
  tau_iowrap_load_real_fn(&tau_iowrap_slot_recvfrom, "recvfrom");
#endif
#endif
  tau_iowrap_load_real_fn(&tau_iowrap_slot_dup, "dup");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_dup2, "dup2");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_popen, "popen");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_pclose, "pclose");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_read, "aio_read");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_write, "aio_write");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_error, "aio_error");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_return, "aio_return");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_suspend, "aio_suspend");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_aio_cancel, "aio_cancel");
  tau_iowrap_load_real_fn(&tau_iowrap_slot_lio_listio, "lio_listio");
#if defined(__GLIBC__) && defined(__GNUC__)
  tau_iowrap_load_real_fn(&tau_iowrap_slot_vfscanf, "vfscanf");
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))
  tau_iowrap_load_real_fn(&tau_iowrap_slot___isoc99_vfscanf, "__isoc99_vfscanf");
#endif
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 38))
  tau_iowrap_load_real_fn(&tau_iowrap_slot___isoc23_vfscanf, "__isoc23_vfscanf");
#endif
#endif
#if defined(__GLIBC__)
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 4))
  tau_iowrap_load_real_fn(&tau_iowrap_slot___read_chk, "__read_chk");
  tau_iowrap_load_real_fn(&tau_iowrap_slot___pread_chk, "__pread_chk");
#ifdef __USE_LARGEFILE64
  tau_iowrap_load_real_fn(&tau_iowrap_slot___pread64_chk, "__pread64_chk");
#endif
  tau_iowrap_load_real_fn(&tau_iowrap_slot___vfprintf_chk, "__vfprintf_chk");
#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
  tau_iowrap_load_real_fn(&tau_iowrap_slot___recv_chk, "__recv_chk");
#ifndef _AIX
  tau_iowrap_load_real_fn(&tau_iowrap_slot___recvfrom_chk, "__recvfrom_chk");
#endif
#endif
#endif /* GLIBC >= 2.4 */
#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))
  tau_iowrap_load_real_fn(&tau_iowrap_slot___fread_chk, "__fread_chk");
  tau_iowrap_load_real_fn(&tau_iowrap_slot___fread_unlocked_chk, "__fread_unlocked_chk");
#ifndef __USE_FILE_OFFSET64
  tau_iowrap_load_real_fn(&tau_iowrap_slot___open_2, "__open_2");
  tau_iowrap_load_real_fn(&tau_iowrap_slot___openat_2, "__openat_2");
#endif
#ifdef __USE_LARGEFILE64
  tau_iowrap_load_real_fn(&tau_iowrap_slot___open64_2, "__open64_2");
  tau_iowrap_load_real_fn(&tau_iowrap_slot___openat64_2, "__openat64_2");
#endif
#endif /* GLIBC >= 2.7 */
#endif /* __GLIBC__ */
  /* Clear any pending dlerror() left by probing optional absent symbols
   * (e.g., aio_* when librt is not linked) before main() runs. */
  (void)dlerror();
}
#endif
#endif

void Tau_posix_plugin_trace_current_timer(const char * name) {
    /*Invoke plugins only if both plugin path and plugins are specified*/
    if(TauEnv_get_plugins_enabled()) {
        Tau_plugin_event_current_timer_exit_data_t plugin_data;
        plugin_data.name_prefix = name;
        Tau_util_invoke_callbacks(TAU_PLUGIN_EVENT_CURRENT_TIMER_EXIT, name, &plugin_data);
    }
}


/*********************************************************************
 * fopen
 ********************************************************************/
FILE *TAU_IOWRAP_FN(fopen)(const char *path, const char *mode) {
  FILE* (*_fopen)(const char *path, const char *mode);
  FILE *ret;
  _fopen = TAU_IOWRAP_GET_REAL(FILE* (*)(const char *path, const char *mode), fopen);

  if (Tau_iowrap_checkPassThrough()) {
    return _fopen(path, mode);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "fopen()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _fopen(path, mode);
  if (ret != NULL) {
    Tau_iowrap_registerEvents(fileno(ret), path);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fopen\", \"args\": {\"path\": \"%s\", \"mode\": \"%s\", \"return\": \"%p\"}", path, mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA_FOPEN(mode, path)

  TAU_VERBOSE ("* fopen called on %s\n", path);
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fopen)

#ifndef __APPLE__
/*********************************************************************
 * fopen64
 ********************************************************************/
FILE *TAU_IOWRAP_FN(fopen64)(const char *path, const char *mode) {
  FILE* (*_fopen64)(const char *path, const char *mode);
  FILE *ret;
  _fopen64 = TAU_IOWRAP_GET_REAL(FILE* (*)(const char *path, const char *mode), fopen64);

  if (Tau_iowrap_checkPassThrough()) {
    return _fopen64(path, mode);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "fopen64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _fopen64(path, mode);
  if (ret != NULL) {
    Tau_iowrap_registerEvents(fileno(ret), path);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fopen64\", \"args\": {\"path\": \"%s\", \"mode\": \"%s\", \"return\": \"%p\"}", path, mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA_FOPEN(mode, path)

  TAU_VERBOSE ("* fopen64 called on %s\n", path);
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fopen64)
#endif /* !__APPLE__ */


/*********************************************************************
 * fdopen
 ********************************************************************/
FILE *TAU_IOWRAP_FN(fdopen)(int fd, const char *mode) {
  FILE* (*_fdopen)(int fd, const char *mode);
  FILE *ret;
  _fdopen = TAU_IOWRAP_GET_REAL(FILE* (*)(int fd, const char *mode), fdopen);

  if (Tau_iowrap_checkPassThrough()) {
    return _fdopen(fd, mode);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  //TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "fdopen()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _fdopen(fd, mode);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fdopen\", \"args\": {\"fd\": %d, \"mode\": \"%s\", \"pathname\": \"%s\", \"return\": \"%p\"}", fd, mode, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  //TAU_IOWRAPPER_WRITE_FILE_METADATA_FOPEN(flags, pathname)

  TAU_VERBOSE ("* fdopen called on %d\n", fd);
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fdopen)

/*********************************************************************
 * freopen
 ********************************************************************/
FILE *TAU_IOWRAP_FN(freopen)(const char *path, const char *mode, FILE *stream) {
  FILE* (*_freopen)(const char *path, const char *mode, FILE *stream);
  FILE *ret;
  _freopen = TAU_IOWRAP_GET_REAL(FILE* (*)(const char *path, const char *mode, FILE *stream), freopen);

  if (Tau_iowrap_checkPassThrough()) {
    return _freopen(path, mode, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "freopen()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _freopen(path, mode, stream);
  if (ret != NULL) {
    Tau_iowrap_registerEvents(fileno(ret), path);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"freopen\", \"args\": {\"path\": \"%s\", \"mode\": \"%s\", \"fd\": \"%p\", \"return\": \"%p\"}", path, mode, stream, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA_FOPEN(mode, path)

  TAU_VERBOSE ("* freopen called on %s\n", path);
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(freopen)

/*********************************************************************
 * fclose
 ********************************************************************/
int TAU_IOWRAP_FN(fclose)(FILE *fp) {
  int (*_fclose)(FILE *fp);
  int ret;
  _fclose = TAU_IOWRAP_GET_REAL(int (*)(FILE *fp), fclose);

  int fd = fileno(fp);

  if (Tau_iowrap_checkPassThrough()) {
    return _fclose(fp);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  // get the name _before_ it's closed!
  const char * tmp = Tau_get_pathname_from_fid(fileno(fp));
  TAU_PROFILE_TIMER(t, "fclose()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  Tau_iowrap_unregisterEvents (fd);
  ret = _fclose(fp);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fclose\", \"args\": {\"fd\": \"%p\", \"return\": %d, \"pathname\": \"%s\"}", fp, ret, tmp);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* fclose(%d) called\n", fd);
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fclose)



/*********************************************************************
 * fprintf
 ********************************************************************/
int TAU_IOWRAP_FN(fprintf)(FILE *stream, const char *format, ...) {
  va_list arg;
  int ret;

  if (Tau_iowrap_checkPassThrough()) {
    va_start (arg, format);
    ret = vfprintf(stream, format, arg);
    va_end (arg);
    return ret;
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;

  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fileno(stream));
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fileno(stream));

  TAU_PROFILE_TIMER(t, "fprintf()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  gettimeofday(&t1, 0);

  va_start (arg, format);
  ret = vfprintf(stream, format, arg);
  va_end (arg);

  gettimeofday(&t2, 0);

  int count = ret;

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    bw = (double) count/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (ret > 0)  {
    TAU_CONTEXT_EVENT(byteswritten, count);
    TAU_CONTEXT_EVENT(global_bytes_written, count);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fileno(stream));
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fprintf\", \"args\": {\"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %d}", stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* fprintf called\n");
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fprintf)


/*********************************************************************
 * fscanf
 ********************************************************************/
/*
 * On glibc, <stdio.h> redirects fscanf to __isoc99_fscanf (glibc >= 2.7) or
 * __isoc23_fscanf (glibc >= 2.38) under _GNU_SOURCE, which would otherwise
 * suppress export of the plain fscanf and older ISO ABI symbols. Export each
 * applicable variant explicitly and delegate to its matching vfscanf symbol so
 * C89/C99/C23 scanf semantics are preserved.
 */
static int tau_iowrap_vfscanf_common(
    int (*real_vfscanf)(FILE *stream, const char *format, va_list ap),
    FILE *stream, const char *format, va_list arg) {
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    return real_vfscanf(stream, format, arg);
  }
  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  double currentRead = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;
  int fd = fileno(stream);

  TAU_GET_IOWRAP_EVENT(rb, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);

  TAU_PROFILE_TIMER(t, "fscanf()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  gettimeofday(&t1, 0);

  ret = real_vfscanf(stream, format, arg);
  saved_errno = errno;

  gettimeofday(&t2, 0);

  int count = ret;

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    bw = (double) count/currentRead;
    TAU_CONTEXT_EVENT(rb, bw);
    TAU_CONTEXT_EVENT(global_read_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(bytesread, count);
    TAU_CONTEXT_EVENT(global_bytes_read, count);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fscanf\", \"args\": {\"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %d}", stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* fscanf called\n");
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

#if defined(__GLIBC__) && defined(__GNUC__)
int tau_iowrap_fscanf_plain(FILE *stream, const char *format, ...) __asm__("fscanf");
int tau_iowrap_fscanf_plain(FILE *stream, const char *format, ...) {
  int (*_vfscanf)(FILE *, const char *, va_list) =
      TAU_IOWRAP_GET_REAL(int (*)(FILE *, const char *, va_list), vfscanf);
  va_list arg;
  int ret;
  va_start(arg, format);
  ret = tau_iowrap_vfscanf_common(_vfscanf, stream, format, arg);
  va_end(arg);
  return ret;
}

#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))
int tau_iowrap_isoc99_fscanf(FILE *stream, const char *format, ...) __asm__("__isoc99_fscanf");
int tau_iowrap_isoc99_fscanf(FILE *stream, const char *format, ...) {
  int (*_isoc99_vfscanf)(FILE *, const char *, va_list) =
      TAU_IOWRAP_GET_REAL(int (*)(FILE *, const char *, va_list), __isoc99_vfscanf);
  va_list arg;
  int ret;
  va_start(arg, format);
  ret = tau_iowrap_vfscanf_common(_isoc99_vfscanf, stream, format, arg);
  va_end(arg);
  return ret;
}
#endif

#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 38))
int tau_iowrap_isoc23_fscanf(FILE *stream, const char *format, ...) __asm__("__isoc23_fscanf");
int tau_iowrap_isoc23_fscanf(FILE *stream, const char *format, ...) {
  int (*_isoc23_vfscanf)(FILE *, const char *, va_list) =
      TAU_IOWRAP_GET_REAL(int (*)(FILE *, const char *, va_list), __isoc23_vfscanf);
  va_list arg;
  int ret;
  va_start(arg, format);
  ret = tau_iowrap_vfscanf_common(_isoc23_vfscanf, stream, format, arg);
  va_end(arg);
  return ret;
}
#endif
#else
int TAU_IOWRAP_FN(fscanf)(FILE *stream, const char *format, ...) {
  va_list arg;
  int ret;
  va_start (arg, format);
  ret = tau_iowrap_vfscanf_common(vfscanf, stream, format, arg);
  va_end (arg);
  return ret;
}
TAU_IOWRAP_INTERPOSE(fscanf)
#endif

/*********************************************************************
 * fwrite
 ********************************************************************/
size_t TAU_IOWRAP_FN(fwrite)( const void *ptr, size_t size, size_t nmemb, FILE *stream) {
  size_t (*_fwrite)(const void *ptr, size_t size, size_t nmemb, FILE *stream);
  size_t ret;
  int saved_errno;
  _fwrite = TAU_IOWRAP_GET_REAL(size_t (*)(const void *ptr, size_t size, size_t nmemb, FILE *stream), fwrite);

  if (Tau_iowrap_checkPassThrough()) {
    return _fwrite(ptr, size, nmemb, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;
  int fd = fileno(stream);

  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_TIMER(t, "fwrite()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  gettimeofday(&t1, 0);
  ret = _fwrite(ptr, size, nmemb, stream);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  size_t count = ret * size;

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (count > 0)) {
    bw = (double) count/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (count > 0) {
    TAU_CONTEXT_EVENT(byteswritten, count);
    TAU_CONTEXT_EVENT(global_bytes_written, count);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fwrite\", \"args\": {\"ptr\": \"%p\", \"size\": %zu, \"nmemb\": %zu, \"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %zu}", ptr, size, nmemb, stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* fwrite called\n");
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(fwrite)

/*********************************************************************
 * fread
 ********************************************************************/
size_t TAU_IOWRAP_FN(fread)(void *ptr, size_t size, size_t nmemb, FILE *stream) {
  size_t (*_fread)(void *ptr, size_t size, size_t nmemb, FILE *stream);
  size_t ret;
  int saved_errno;
  _fread = TAU_IOWRAP_GET_REAL(size_t (*)(void *ptr, size_t size, size_t nmemb, FILE *stream), fread);

  if (Tau_iowrap_checkPassThrough()) {
    return _fread(ptr, size, nmemb, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentRead = 0.0;
  struct timeval t1, t2;
  int fd = fileno(stream);
  TAU_PROFILE_TIMER(t, "fread()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _fread(ptr, size, nmemb, stream);
  saved_errno = errno;
  gettimeofday(&t2, 0);
  size_t count = ret * size;

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (count > 0)) {
    TAU_CONTEXT_EVENT(re, (double) count/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) count/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (count > 0) {
    TAU_CONTEXT_EVENT(bytesread, count);
    TAU_CONTEXT_EVENT(global_bytes_read, count);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fread\", \"args\": {\"ptr\": \"%p\", \"size\": %zu, \"nmemb\": %zu, \"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %zu}", ptr, size, nmemb, stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: fread : %zu items (%zu bytes)\n", ret, count);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(fread)

#if defined(__GLIBC__)
/*********************************************************************
 * fread_unlocked
 ********************************************************************/
#undef fread_unlocked
size_t fread_unlocked(void *ptr, size_t size, size_t nmemb, FILE *stream) {
  static size_t (*_fread_unlocked)(void *, size_t, size_t, FILE *) = NULL;
  size_t ret;
  size_t count;
  int saved_errno;
  int fd;
  double currentRead = 0.0;
  struct timeval t1, t2;

  tau_iowrap_load_real_fn((void **)&_fread_unlocked, "fread_unlocked");

  if (Tau_iowrap_checkPassThrough()) {
    return _fread_unlocked(ptr, size, nmemb, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  fd = fileno(stream);
  TAU_PROFILE_TIMER(t, "fread_unlocked()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _fread_unlocked(ptr, size, nmemb, stream);
  saved_errno = errno;
  gettimeofday(&t2, 0);
  count = ret * size;

  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  if ((currentRead > 1e-12) && (count > 0)) {
    TAU_CONTEXT_EVENT(re, (double) count/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) count/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (count > 0) {
    TAU_CONTEXT_EVENT(bytesread, count);
    TAU_CONTEXT_EVENT(global_bytes_read, count);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fread_unlocked\", \"args\": {\"ptr\": \"%p\", \"size\": %zu, \"nmemb\": %zu, \"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %zu}", ptr, size, nmemb, stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: fread_unlocked : %zu items (%zu bytes)\n", ret, count);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
#endif /* __GLIBC__ */

/*********************************************************************
 * fcntl
 ********************************************************************/
int TAU_IOWRAP_FN(fcntl)(int fd, int cmd, ...) {
  va_list ap;
  void *arg;

  int (*_fcntl)(int fd, int cmd, ...);
  int ret;
  _fcntl = TAU_IOWRAP_GET_REAL(int (*)(int fd, int cmd, ...), fcntl);

  switch (cmd) {
    /* No arg */
    case F_GETFD : /* From kernel source fs/fcntl.c:do_fcntl() */
    case F_GETFL :
#if defined(F_GETOWN)
    case F_GETOWN :
#endif
#if defined(F_GETSIG)
    case F_GETSIG :
#endif
#if defined(F_GETLEASE)
    case F_GETLEASE :
#endif
      ret = _fcntl(fd, cmd, 0);
      break;
    default :
      va_start (ap, cmd);
      arg = va_arg (ap, void *);
      va_end (ap);
      ret = _fcntl(fd, cmd, arg);
      break;
  }

  TAU_IOWRAP_RETURN_UNLESS_READY(ret);
  switch (cmd) {
    case F_DUPFD :
#ifdef F_DUPFD_CLOEXEC
    case F_DUPFD_CLOEXEC :
#endif
      if (ret >= 0 && fd >= 0) {
        Tau_iowrap_checkInit();
        Tau_iowrap_dupEvents((unsigned int)fd, (unsigned int)ret);
      }
      break;
  }
  TAU_VERBOSE ("* fcntl(fid=%d,cmd=%d...) called\n", fd, cmd);
  return ret;
}
TAU_IOWRAP_INTERPOSE(fcntl)


/*********************************************************************
 * lseek
 ********************************************************************/
off_t TAU_IOWRAP_FN(lseek)(int fd, off_t offset, int whence) {
  off_t (*_lseek)(int fd, off_t offset, int whence);
  off_t ret;
  _lseek = TAU_IOWRAP_GET_REAL(off_t (*)(int fd, off_t offset, int whence), lseek);

  if (Tau_iowrap_checkPassThrough()) {
    return _lseek(fd, offset, whence);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "lseek()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  ret = _lseek(fd, offset, whence);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"lseek\", \"args\": {\"fd\": %d, \"offset\": %" PRId64 ", \"whence\": %d, \"pathname\": \"%s\", \"return\": %" PRId64 "}", fd, offset, whence, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* lseek called\n");
  return ret;
}
TAU_IOWRAP_INTERPOSE(lseek)

#ifndef __APPLE__
/*********************************************************************
 * lseek64
 ********************************************************************/
off64_t TAU_IOWRAP_FN(lseek64)(int fd, off64_t offset, int whence) {
  off64_t (*_lseek64)(int fd, off64_t offset, int whence);
  off64_t ret;
  _lseek64 = TAU_IOWRAP_GET_REAL(off64_t (*)(int fd, off64_t offset, int whence), lseek64);

  if (Tau_iowrap_checkPassThrough()) {
    return _lseek64(fd, offset, whence);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "lseek64()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  ret = _lseek64(fd, offset, whence);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"lseek64\", \"args\": {\"fd\": %d, \"offset\": %" PRId64 ", \"whence\": %d, \"pathname\": \"%s\", \"return\": %" PRId64 "}", fd, offset, whence, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* lseek64 called\n");
  return ret;
}
TAU_IOWRAP_INTERPOSE(lseek64)
#endif /* !__APPLE__ */

/*********************************************************************
 * fseek
 ********************************************************************/
int TAU_IOWRAP_FN(fseek)(FILE *stream, long offset, int whence) {
  int (*_fseek)(FILE *stream, long offset, int whence);
  int ret;
  _fseek = TAU_IOWRAP_GET_REAL(int (*)(FILE *stream, long offset, int whence), fseek);

  if (Tau_iowrap_checkPassThrough()) {
    return _fseek(stream, offset, whence);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_PROFILE_TIMER(t, "fseek()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _fseek(stream, offset, whence);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fileno(stream));
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"fseek\", \"args\": {\"fd\": \"%p\", \"pathname\": \"%s\", \"offset\": %ld, \"whence\": %d, \"return\": %d}", stream, tmp, offset, whence, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* fseek called\n");
  Tau_global_decr_insideTAU();
  return ret;
}
TAU_IOWRAP_INTERPOSE(fseek)

/*********************************************************************
 * rewind
 ********************************************************************/
void TAU_IOWRAP_FN(rewind)(FILE *stream) {
  void (*_rewind)(FILE *stream);
  _rewind = TAU_IOWRAP_GET_REAL(void (*)(FILE *stream), rewind);

  if (Tau_iowrap_checkPassThrough()) {
    _rewind(stream);
    return;
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "rewind()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  _rewind(stream);
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fileno(stream));
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"rewind\", \"args\": {\"fd\": \"%p\", \"pathname\": \"%s\"}", stream, tmp);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* rewind called\n");
  return;
}
TAU_IOWRAP_INTERPOSE(rewind)


/*********************************************************************
 * write
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(write) (int fd, const void *buf, size_t count) {
  ssize_t (*_write)(int fd, const void *buf, size_t count);
  ssize_t ret;
  int saved_errno;
  _write = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const void *buf, size_t count), write);

  if (Tau_iowrap_checkPassThrough()) {
    return _write(fd, buf, count);
  }

  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_PROFILE_TIMER(t, "write()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _write(fd, buf, count);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    bw = (double) ret/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"write\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu , \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: write : %zd bytes, bandwidth %g \n", ret, bw);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(write)

/*********************************************************************
 * pwrite
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(pwrite) (int fd, const void *buf, size_t count, off_t offset) {
  ssize_t (*_pwrite)(int fd, const void *buf, size_t count, off_t offset);
  ssize_t ret;
  int saved_errno;
  _pwrite = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const void *buf, size_t count, off_t offset), pwrite);

  if (Tau_iowrap_checkPassThrough()) {
    return _pwrite(fd, buf, count, offset);
  }

  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_PROFILE_TIMER(t, "pwrite()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pwrite(fd, buf, count, offset);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    bw = (double) ret/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"pwrite\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu , \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: pwrite : %zd bytes, bandwidth %g \n", ret, bw);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(pwrite)

#ifndef __APPLE__
/*********************************************************************
 * pwrite64
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(pwrite64) (int fd, const void *buf, size_t count, off64_t offset) {
  ssize_t (*_pwrite64)(int fd, const void *buf, size_t count, off64_t offset);
  ssize_t ret;
  int saved_errno;
  _pwrite64 = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const void *buf, size_t count, off64_t offset), pwrite64);

  if (Tau_iowrap_checkPassThrough()) {
    return _pwrite64(fd, buf, count, offset);
  }

  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_PROFILE_TIMER(t, "pwrite64()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pwrite64(fd, buf, count, offset);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  if ((currentWrite > 1e-12) && (ret > 0)) {
    bw = (double) ret/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"pwrite64\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"offset\": %" PRId64 ", \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, (int64_t)offset, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: pwrite64 : %zd bytes, bandwidth %g \n", ret, bw);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(pwrite64)
#endif /* !__APPLE__ */

/*********************************************************************
 * read
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(read) (int fd, void *buf, size_t count) {
  ssize_t (*_read)(int fd, void *buf, size_t count);
  ssize_t ret;
  int saved_errno;

  _read = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, void *buf, size_t count), read);

  if (Tau_iowrap_checkPassThrough()) {
    return _read(fd, buf, count);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "read()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _read(fd, buf, count);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0 ) {
    TAU_CONTEXT_EVENT(bytesread, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"read\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: read(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(read)


/*********************************************************************
 * pread
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(pread) (int fd, void *buf, size_t count, off_t offset) {
  ssize_t (*_pread)(int fd, void *buf, size_t count, off_t offset);
  ssize_t ret;
  int saved_errno;

  _pread = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, void *buf, size_t count, off_t offset), pread);

  if (Tau_iowrap_checkPassThrough()) {
    return _pread(fd, buf, count, offset);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "pread()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pread(fd, buf, count, offset);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0 ) {
    TAU_CONTEXT_EVENT(bytesread, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"pread\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"offset\": %" PRId64 ", \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, (int64_t)offset, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: pread(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(pread)

#ifndef __APPLE__
/*********************************************************************
 * pread64
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(pread64) (int fd, void *buf, size_t count, off64_t offset) {
  ssize_t (*_pread64)(int fd, void *buf, size_t count, off64_t offset);
  ssize_t ret;
  int saved_errno;

  _pread64 = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, void *buf, size_t count, off64_t offset), pread64);

  if (Tau_iowrap_checkPassThrough()) {
    return _pread64(fd, buf, count, offset);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "pread64()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pread64(fd, buf, count, offset);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0 ) {
    TAU_CONTEXT_EVENT(bytesread, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"pread64\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"offset\": %" PRId64 ", \"pathname\": \"%s\", \"return\": %zd}", fd, buf, count, (int64_t)offset, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: pread64(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(pread64)
#endif /* !__APPLE__ */

/*********************************************************************
 * readv
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(readv) (int fd, const struct iovec *vec, int count) {
  ssize_t (*_readv)(int fd, const struct iovec *vec, int count);
  ssize_t ret;
  int saved_errno;

  _readv = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const struct iovec *vec, int count), readv);

  if (Tau_iowrap_checkPassThrough()) {
    return _readv(fd, vec, count);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "readv()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);


  gettimeofday(&t1, 0);
  ret = _readv(fd, vec, count);
  saved_errno = errno;
  gettimeofday(&t2, 0);

/* On success, the readv() function returns the number of bytes read; the
   writev() function returns the number of bytes written.  On error, -1 is
   returned, and errno is set appropriately. */

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(bytesread, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"readv\", \"args\": {\"fd\": %d, \"vec\": \"%p\", \"count\": %d, \"pathname\": \"%s\", \"return\": %zd}", fd, vec, count, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: readv : %zd bytes\n", ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(readv)

/*********************************************************************
 * writev
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(writev) (int fd, const struct iovec *vec, int count) {
  ssize_t (*_writev)(int fd, const struct iovec *vec, int count);
  ssize_t ret;
  int saved_errno;

  double currentWrite = 0.0;
  struct timeval t1, t2;
  double bw = 0.0;

  _writev = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const struct iovec *vec, int count), writev);

  if (Tau_iowrap_checkPassThrough()) {
    return _writev(fd, vec, count);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_PROFILE_TIMER(t, "writev()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _writev(fd, vec, count);
  saved_errno = errno;
  /* On success, the readv() function returns the number of bytes read; the
     writev() function returns the number of bytes written.  On error, -1 is
     returned, and errno is set appropriately. */
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    bw = (double) ret/currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char * tmp = Tau_get_pathname_from_fid(fd);
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"writev\", \"args\": {\"fd\": %d, \"vec\": \"%p\", \"count\": %d, \"pathname\": \"%s\", \"return\": %zd}", fd, vec, count, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: writev(%d) : %zd bytes, bandwidth %g \n", fd, ret, bw);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(writev)

/*********************************************************************
 * mkstemp
 ********************************************************************/
int TAU_IOWRAP_FN(mkstemp) (char *templat) {
  int (*_mkstemp)(char *templat);
  int ret;

  _mkstemp = TAU_IOWRAP_GET_REAL(int (*)(char *templat), mkstemp);

  if (Tau_iowrap_checkPassThrough()) {
    return _mkstemp(templat);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "mkstemp()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _mkstemp(templat);

  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, templat);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* mkstemp called on %s\n", templat);

  return ret;
}
TAU_IOWRAP_INTERPOSE(mkstemp)

/*********************************************************************
 * tmpfile
 ********************************************************************/
FILE* TAU_IOWRAP_FN(tmpfile) () {
  FILE* (*_tmpfile)();
  FILE* ret;

  _tmpfile = TAU_IOWRAP_GET_REAL(FILE* (*)(), tmpfile);

  if (Tau_iowrap_checkPassThrough()) {
    return _tmpfile();
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "tmpfile()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _tmpfile();

  if (ret != NULL) {
    Tau_iowrap_registerEvents(fileno(ret), "tmpfile");
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* tmpfile called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(tmpfile)


/*********************************************************************
 * open
 ********************************************************************/
int TAU_IOWRAP_FN(open) (const char *pathname, int flags, ...) {
  int (*_open)(const char *pathname, int flags, ...);
  mode_t mode = 0;
  int needs_mode = TAU_OPEN_NEEDS_MODE(flags);
  va_list args;
  int ret;
  int saved_errno;

  _open = TAU_IOWRAP_GET_REAL(int (*)(const char *pathname, int flags, ...), open);

  if (needs_mode) {
    va_start(args, flags);
    mode = (mode_t)va_arg(args, int);
    va_end(args);
  }

  if (Tau_iowrap_checkPassThrough()) {
    return needs_mode ? _open(pathname, flags, mode) : _open(pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "open()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = needs_mode ? _open(pathname, flags, mode) : _open(pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"open\", \"args\": {\"pathname\": \"%s\", \"flags\": %d, \"mode\": %d, \"return\": %d}", pathname, flags, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE ("* open called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(open)

#ifndef __APPLE__
/*********************************************************************
 * open64
 ********************************************************************/
int TAU_IOWRAP_FN(open64) (const char *pathname, int flags, ...) {
  int (*_open64)(const char *pathname, int flags, ...);
  mode_t mode = 0;
  int needs_mode = TAU_OPEN_NEEDS_MODE(flags);
  va_list args;
  int ret;
  int saved_errno;

  _open64 = TAU_IOWRAP_GET_REAL(int (*)(const char *pathname, int flags, ...), open64);

  if (needs_mode) {
    va_start(args, flags);
    mode = (mode_t)va_arg(args, int);
    va_end(args);
  }

  if (Tau_iowrap_checkPassThrough()) {
    return needs_mode ? _open64(pathname, flags, mode) : _open64(pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "open64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = needs_mode ? _open64(pathname, flags, mode) : _open64(pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"open64\", \"args\": {\"pathname\": \"%s\", \"flags\": %d, \"mode\": %d, \"return\": %d}", pathname, flags, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)
  TAU_VERBOSE ("* open64 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(open64)
#endif /* !__APPLE__ */

#ifdef AT_FDCWD
/*********************************************************************
 * openat
 ********************************************************************/
int TAU_IOWRAP_FN(openat) (int dirfd, const char *pathname, int flags, ...) {
  int (*_openat)(int dirfd, const char *pathname, int flags, ...);
  mode_t mode = 0;
  int needs_mode = TAU_OPEN_NEEDS_MODE(flags);
  va_list args;
  int ret;
  int saved_errno;

  _openat = TAU_IOWRAP_GET_REAL(int (*)(int dirfd, const char *pathname, int flags, ...), openat);

  if (needs_mode) {
    va_start(args, flags);
    mode = (mode_t)va_arg(args, int);
    va_end(args);
  }

  if (Tau_iowrap_checkPassThrough()) {
    return needs_mode ? _openat(dirfd, pathname, flags, mode) : _openat(dirfd, pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "openat()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = needs_mode ? _openat(dirfd, pathname, flags, mode) : _openat(dirfd, pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"openat\", \"args\": {\"dirfd\": %d, \"pathname\": \"%s\", \"flags\": %d, \"mode\": %d, \"return\": %d}", dirfd, pathname, flags, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE ("* openat called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(openat)

#ifndef __APPLE__
/*********************************************************************
 * openat64
 ********************************************************************/
int TAU_IOWRAP_FN(openat64) (int dirfd, const char *pathname, int flags, ...) {
  int (*_openat64)(int dirfd, const char *pathname, int flags, ...);
  mode_t mode = 0;
  int needs_mode = TAU_OPEN_NEEDS_MODE(flags);
  va_list args;
  int ret;
  int saved_errno;

  _openat64 = TAU_IOWRAP_GET_REAL(int (*)(int dirfd, const char *pathname, int flags, ...), openat64);

  if (needs_mode) {
    va_start(args, flags);
    mode = (mode_t)va_arg(args, int);
    va_end(args);
  }

  if (Tau_iowrap_checkPassThrough()) {
    return needs_mode ? _openat64(dirfd, pathname, flags, mode) : _openat64(dirfd, pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "openat64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = needs_mode ? _openat64(dirfd, pathname, flags, mode) : _openat64(dirfd, pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"openat64\", \"args\": {\"dirfd\": %d, \"pathname\": \"%s\", \"flags\": %d, \"mode\": %d, \"return\": %d}", dirfd, pathname, flags, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE ("* openat64 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(openat64)
#endif /* !__APPLE__ */
#endif /* AT_FDCWD */

/*********************************************************************
 * creat
 ********************************************************************/
int TAU_IOWRAP_FN(creat)(const char *pathname, mode_t mode) {
  int (*_creat)(const char *pathname, mode_t mode);
  int ret;
  int saved_errno;

  _creat = TAU_IOWRAP_GET_REAL(int (*)(const char *pathname, mode_t mode), creat);

  if (Tau_iowrap_checkPassThrough()) {
    return _creat(pathname, mode);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "creat()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _creat(pathname, mode);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"creat\", \"args\": {\"pathname\": \"%s\", \"mode\": %d, \"return\": %d}", pathname, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(O_WRONLY, pathname)
  TAU_VERBOSE ("* creat called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(creat)

#ifndef __APPLE__
/*********************************************************************
 * creat64
 ********************************************************************/
int TAU_IOWRAP_FN(creat64)(const char *pathname, mode_t mode) {
  int (*_creat64)(const char *pathname, mode_t mode);
  int ret;
  int saved_errno;

  _creat64 = TAU_IOWRAP_GET_REAL(int (*)(const char *pathname, mode_t mode), creat64);

  if (Tau_iowrap_checkPassThrough()) {
    return _creat64(pathname, mode);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  /* get the name of the current timer, current thread and get a timestamp */
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "creat64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _creat64(pathname, mode);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"creat64\", \"args\": {\"pathname\": \"%s\", \"mode\": %d, \"return\": %d}", pathname, (int)mode, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(O_WRONLY, pathname)
  TAU_VERBOSE ("* creat64 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(creat64)
#endif /* !__APPLE__ */


/*********************************************************************
 * close
 ********************************************************************/
int TAU_IOWRAP_FN(close)(int fd) {
  int (*_close) (int fd);
  int ret;
  int saved_errno;

  _close = TAU_IOWRAP_GET_REAL(int (*) (int fd), close);

  if (Tau_iowrap_checkPassThrough()) {
    return _close(fd);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  // get the name _before_ it's closed!
  const char * tmp = Tau_get_pathname_from_fid(fd);
  TAU_PROFILE_TIMER(t, "close()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  if (fd >= 0) {
    Tau_iowrap_unregisterEvents((unsigned int)fd);
  }
  ret = _close(fd);
  saved_errno = errno;

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf (event_name, sizeof(event_name),  "\"cat\": \"POSIX\", \"name\": \"close\", \"args\": {\"fd\": %d, \"pathname\": \"%s\", \"return\": %d}", fd, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* close called on %d\n", fd);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
TAU_IOWRAP_INTERPOSE(close)


/*********************************************************************
 * pipe
 ********************************************************************/
int TAU_IOWRAP_FN(pipe)(int filedes[2]) {
  int (*_pipe) (int filedes[2]);
  int ret;

  _pipe = TAU_IOWRAP_GET_REAL(int (*) (int filedes[2]), pipe);

  if (Tau_iowrap_checkPassThrough()) {
    return _pipe(filedes);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "pipe()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _pipe(filedes);

  if (ret == 0) {
    Tau_iowrap_registerEvents(filedes[0], "pipe");
    Tau_iowrap_registerEvents(filedes[1], "pipe");
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* pipe called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(pipe)


/*********************************************************************
 * Tau_get_socketname returns the name of the socket (AF_INET/AF_UNIX)
 ********************************************************************/
char * Tau_get_socket_name(const struct sockaddr *sa, char *s, size_t len, size_t maxlen) {
  int i;
  Tau_iowrap_checkInit();
  char addr[256];
  switch (sa->sa_family) {
    case AF_INET:
      inet_ntop(AF_INET, &(((struct sockaddr_in *) sa)->sin_addr), addr, len);
      snprintf(s, maxlen, "%s,port=%d",addr,ntohs((((struct sockaddr_in *)sa)->sin_port)));
      break;
    case AF_INET6:
      inet_ntop(AF_INET6, &(((struct sockaddr_in6 *) sa)->sin6_addr), addr, len);
      for (i = 0; i < strlen(addr); i++) {
        if (addr[i] == ':' ) addr[i] = '.';
      }
      snprintf(s, maxlen, "%s,port=%d",addr,ntohs((((struct sockaddr_in6 *)sa)->sin6_port)));
      break;
    case AF_UNIX:
      strncpy(s, ((char *)(((struct sockaddr_un *) sa)->sun_path)), maxlen);
      break;
    default:
      strncpy(s, "Unknown address family", maxlen);
      return NULL;
  }
  return s;
}

/*********************************************************************
 * socket
 ********************************************************************/
int TAU_IOWRAP_FN(socket)(int domain, int type, int protocol) {
  int (*_socket) (int domain, int type, int protocol);
  int ret;

  _socket = TAU_IOWRAP_GET_REAL(int (*) (int domain, int type, int protocol), socket);

  if (Tau_iowrap_checkPassThrough()) {
    return _socket(domain, type, protocol);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "socket()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _socket(domain, type, protocol);

  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, "socket");
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* socket called on domain %d, type %d, protocol %d, ret=%d\n", domain, type, protocol, ret);

  return ret;
}
TAU_IOWRAP_INTERPOSE(socket)

/*********************************************************************
 * socketpair
 ********************************************************************/
int TAU_IOWRAP_FN(socketpair)(int d, int type, int protocol, int sv[2]) {
  int (*_socketpair) (int d, int type, int protocol, int sv[2]);
  int ret;

  _socketpair = TAU_IOWRAP_GET_REAL(int (*) (int d, int type, int protocol, int sv[2]), socketpair);

  if (Tau_iowrap_checkPassThrough()) {
    return _socketpair(d, type, protocol, sv);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "socketpair()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _socketpair(d, type, protocol, sv);

  if (ret == 0) {
    Tau_iowrap_registerEvents(sv[0], "socketpair");
    Tau_iowrap_registerEvents(sv[1], "socketpair");
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* socketpair called on domain %d, type %d, protocol %d, returned (%d,%d)\n", d, type, protocol, sv[0], sv[1]);

  return ret;
}
TAU_IOWRAP_INTERPOSE(socketpair)

#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
/*********************************************************************
 * bind
 ********************************************************************/
int TAU_IOWRAP_FN(bind)(int socket, const struct sockaddr *address, socklen_t address_len) {
  int (*_bind) (int socket, const struct sockaddr *address, socklen_t address_len);
  int ret;
  char socketname[TAU_MAX_FILENAME_LEN] = {0};

  _bind = TAU_IOWRAP_GET_REAL(int (*) (int socket, const struct sockaddr *address, socklen_t address_len), bind);

  if (Tau_iowrap_checkPassThrough()) {
    return _bind(socket, address, address_len);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "bind()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _bind(socket, address, address_len);
  TAU_PROFILE_STOP(t);

  if (ret == 0) {
    Tau_get_socket_name(address, (char *)socketname, address_len, TAU_MAX_FILENAME_LEN);
    TAU_VERBOSE("socket name = %s\n", socketname);
    Tau_iowrap_registerEvents(socket, (const char *)socketname);
  }

  return ret;
}
TAU_IOWRAP_INTERPOSE(bind)
/*********************************************************************
 * accept
 ********************************************************************/
#ifndef _AIX
#ifdef TAU_ENABLE_ACCEPT_WRAPPER
int TAU_IOWRAP_FN(accept)(int socket, struct sockaddr *address, socklen_t* address_len) {
  int (*_accept) (int socket, struct sockaddr *address, socklen_t* address_len);
  int current;
  char socketname[TAU_MAX_FILENAME_LEN] = {0};

  _accept = TAU_IOWRAP_GET_REAL(int (*) (int socket, struct sockaddr *address, socklen_t* address_len), accept);

  if (Tau_iowrap_checkPassThrough()) {
    return _accept(socket, address, address_len);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "accept()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  current = _accept(socket, address, address_len);
  TAU_PROFILE_STOP(t);
  if (current != -1) {
    Tau_get_socket_name(address, (char *)socketname, *address_len, TAU_MAX_FILENAME_LEN);
    TAU_VERBOSE("socket name = %s\n", socketname);
    Tau_iowrap_registerEvents(current, (const char *)socketname);
  }
  return current;
}
TAU_IOWRAP_INTERPOSE(accept)
#endif /* TAU_ENABLE_ACCEPT_WRAPPER */
#endif /* _AIX */

/*********************************************************************
 * connect
 ********************************************************************/
int TAU_IOWRAP_FN(connect)(int socket, const struct sockaddr *address, socklen_t address_len) {
  int (*_connect) (int socket, const struct sockaddr *address, socklen_t address_len);
  int current;
  char socketname[2048] = {0};

  _connect = TAU_IOWRAP_GET_REAL(int (*) (int socket, const struct sockaddr *address, socklen_t address_len), connect);

  if (Tau_iowrap_checkPassThrough()) {
    return _connect(socket, address, address_len);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "connect()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  current = _connect(socket, address, address_len);
  TAU_PROFILE_STOP(t);
  if (current != -1) {
    Tau_get_socket_name(address, (char *)socketname, address_len, 2048);
    TAU_VERBOSE("socket name = %s\n", socketname);
    Tau_iowrap_registerEvents(socket, (const char *)socketname);
  }

  return current;
}
TAU_IOWRAP_INTERPOSE(connect)

/*********************************************************************
 * recv
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(recv) (int fd, void *buf, size_t count, int flags) {
  ssize_t (*_recv)(int fd, void *buf, size_t count, int flags);
  ssize_t ret;

  _recv = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, void *buf, size_t count, int flags), recv);

  if (Tau_iowrap_checkPassThrough()) {
    return _recv(fd, buf, count, flags);
  }

  Tau_iowrap_checkInit();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "recv()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesrecv, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _recv(fd, buf, count, flags);
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(bytesrecv, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: recv : %d bytes\n", ret);

  return ret;
}
TAU_IOWRAP_INTERPOSE(recv)

/*********************************************************************
 * send
 ********************************************************************/

ssize_t TAU_IOWRAP_FN(send) (int fd, const void *buf, size_t count, int flags) {
  ssize_t (*_send)(int fd, const void *buf, size_t count, int flags);
  ssize_t ret;

  _send = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const void *buf, size_t count, int flags), send);

  if (Tau_iowrap_checkPassThrough()) {
    return _send(fd, buf, count, flags);
  }

  Tau_iowrap_checkInit();
  double currentWrite = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "send()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _send(fd, buf, count, flags);
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentWrite);
    TAU_CONTEXT_EVENT(global_write_bandwidth, (double) ret/currentWrite);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentWrite = %g\n", currentWrite);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: send : %d bytes\n", ret);

  return ret;
}
TAU_IOWRAP_INTERPOSE(send)


/*********************************************************************
 * sendto
 ********************************************************************/

ssize_t TAU_IOWRAP_FN(sendto) (int fd, const void *buf, size_t count, int flags, const struct sockaddr *to, socklen_t len) {
  ssize_t (*_sendto)(int fd, const void *buf, size_t count, int flags, const struct sockaddr *to, socklen_t len);
  ssize_t ret;

  _sendto = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, const void *buf, size_t count, int flags, const struct sockaddr *to, socklen_t len), sendto);

  if (Tau_iowrap_checkPassThrough()) {
    return _sendto(fd, buf, count, flags, to, len);
  }

  Tau_iowrap_checkInit();
  double currentWrite = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "sendto()", " ", TAU_WRITE|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _sendto(fd, buf, count, flags, to, len);
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentWrite = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentWrite > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentWrite);
    TAU_CONTEXT_EVENT(global_write_bandwidth, (double) ret/currentWrite);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: sendto : %d bytes\n", ret);

  return ret;
}
TAU_IOWRAP_INTERPOSE(sendto)


#ifndef _AIX
/*********************************************************************
 * recvfrom
 ********************************************************************/

ssize_t TAU_IOWRAP_FN(recvfrom) (int fd, void *buf, size_t count, int flags, struct sockaddr *from, socklen_t *len) {
  ssize_t (*_recvfrom)(int fd, void *buf, size_t count, int flags, struct sockaddr *from, socklen_t * len);
  ssize_t ret;

  _recvfrom = TAU_IOWRAP_GET_REAL(ssize_t (*)(int fd, void *buf, size_t count, int flags, struct sockaddr * from, socklen_t * len), recvfrom);

  if (Tau_iowrap_checkPassThrough()) {
    return _recvfrom(fd, buf, count, flags, from, len);
  }

  Tau_iowrap_checkInit();
  double currentRead = 0.0;
  struct timeval t1, t2;
  TAU_PROFILE_TIMER(t, "recvfrom()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesrecvfrom, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _recvfrom(fd, buf, count, flags, from, len);
  gettimeofday(&t2, 0);

  /* calculate the time spent in operation */
  currentRead = (double) (t2.tv_sec - t1.tv_sec) * 1.0e6 + (t2.tv_usec - t1.tv_usec);
  /* now we trigger the events */
  if ((currentRead > 1e-12) && (ret > 0)) {
    TAU_CONTEXT_EVENT(re, (double) ret/currentRead);
    TAU_CONTEXT_EVENT(global_read_bandwidth, (double) ret/currentRead);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", currentRead);
  }

  if (ret > 0) {
    TAU_CONTEXT_EVENT(bytesrecvfrom, ret);
    TAU_CONTEXT_EVENT(global_bytes_read, ret);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* TAU: recvfrom : %d bytes\n", ret);

  return ret;
}
TAU_IOWRAP_INTERPOSE(recvfrom)
#endif /* _AIX */
#endif /* !(TAU_BGP || TAU_XLC) */

/*********************************************************************
 * dup
 ********************************************************************/
int TAU_IOWRAP_FN(dup)(int oldfd) {
  int (*_dup)(int oldfd);
  int fd;

  _dup = TAU_IOWRAP_GET_REAL(int(*)(int fd), dup);

  fd = _dup(oldfd);
  TAU_IOWRAP_RETURN_UNLESS_READY(fd);

  if (fd >= 0 && oldfd >= 0 && !Tau_iowrap_checkPassThrough()) {
    Tau_iowrap_checkInit();
    Tau_iowrap_dupEvents((unsigned int)oldfd, (unsigned int)fd);
  }

  return fd;
}
TAU_IOWRAP_INTERPOSE(dup)


/*********************************************************************
 * dup2
 ********************************************************************/
int TAU_IOWRAP_FN(dup2)(int oldfd, int newfd) {
  int (*_dup2)(int oldfd, int newfd);

  _dup2 = TAU_IOWRAP_GET_REAL(int(*)(int fd, int newfd), dup2);

  newfd = _dup2(oldfd, newfd);
  TAU_IOWRAP_RETURN_UNLESS_READY(newfd);

  if (newfd >= 0 && oldfd >= 0 && !Tau_iowrap_checkPassThrough()) {
    Tau_iowrap_checkInit();
    Tau_iowrap_dupEvents((unsigned int)oldfd, (unsigned int)newfd);
  }

  return newfd;
}
TAU_IOWRAP_INTERPOSE(dup2)


/*********************************************************************
 * popen
 ********************************************************************/
FILE * TAU_IOWRAP_FN(popen) (const char *command, const char *type) {
  FILE * (*_popen)(const char *command, const char *type);
  FILE* ret;

  _popen = TAU_IOWRAP_GET_REAL(FILE * (*)(const char *command, const char *type), popen);

  if (Tau_iowrap_checkPassThrough()) {
    return _popen(command, type);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "popen()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _popen(command, type);
  /* NOTE: We use int fileno(FILE *stream) to convert FILE * to int fd */
  if (ret != NULL) {
    Tau_iowrap_registerEvents(fileno(ret), command);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* popen called on %s\n", command);

  return ret;
}
TAU_IOWRAP_INTERPOSE(popen)

/*********************************************************************
 * pclose
 ********************************************************************/
int TAU_IOWRAP_FN(pclose)(FILE * stream) {
  int (*_pclose) (FILE * stream);
  int ret;

  _pclose = TAU_IOWRAP_GET_REAL(int (*) (FILE * stream), pclose);

  if (Tau_iowrap_checkPassThrough()) {
    return _pclose(stream);
  }

  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "pclose()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _pclose(stream);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* pclose called on %d\n", stream);

  return ret;
}
TAU_IOWRAP_INTERPOSE(pclose)

/*********************************************************************
 * aio_read
 ********************************************************************/
int TAU_IOWRAP_FN(aio_read)(struct aiocb *aiocbp) {
  int (*_aio_read) (struct aiocb *aiocbp);
  int ret;

  _aio_read = TAU_IOWRAP_GET_REAL(int (*) (struct aiocb *aiocbp), aio_read);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_read(aiocbp));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_read(aiocbp);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_read()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_read(aiocbp);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_read called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_read)

/*********************************************************************
 * aio_write
 ********************************************************************/
int TAU_IOWRAP_FN(aio_write)(struct aiocb *aiocbp) {
  int (*_aio_write) (struct aiocb *aiocbp);
  int ret;

  _aio_write = TAU_IOWRAP_GET_REAL(int (*) (struct aiocb *aiocbp), aio_write);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_write(aiocbp));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_write(aiocbp);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_write()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_write(aiocbp);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_write called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_write)

/*********************************************************************
 * aio_error
 ********************************************************************/
int TAU_IOWRAP_FN(aio_error)(const struct aiocb *aiocbp) {
  int (*_aio_error) (const struct aiocb *aiocbp);
  int ret;

  _aio_error = TAU_IOWRAP_GET_REAL(int (*) (const struct aiocb *aiocbp), aio_error);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_error(aiocbp));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_error(aiocbp);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_error()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_error(aiocbp);


  if (ret == 0) {
    // the request was completed
    if (aiocbp->aio_lio_opcode == LIO_READ) {
      TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, aiocbp->aio_fildes);
      TAU_CONTEXT_EVENT(bytesread, aiocbp->aio_nbytes);
      TAU_CONTEXT_EVENT(global_bytes_read, aiocbp->aio_nbytes);
    } else if (aiocbp->aio_lio_opcode == LIO_WRITE) {
      TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, aiocbp->aio_fildes);
      TAU_CONTEXT_EVENT(byteswritten, aiocbp->aio_nbytes);
      TAU_CONTEXT_EVENT(global_bytes_written, aiocbp->aio_nbytes);
    }
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_error called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_error)

/*********************************************************************
 * aio_return
 ********************************************************************/
ssize_t TAU_IOWRAP_FN(aio_return)(struct aiocb *aiocbp) {
  ssize_t (*_aio_return) (struct aiocb *aiocbp);
  ssize_t ret;

  _aio_return = TAU_IOWRAP_GET_REAL(ssize_t (*) (struct aiocb *aiocbp), aio_return);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_return(aiocbp));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_return(aiocbp);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_return()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_return(aiocbp);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_return called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_return)

/*********************************************************************
 * aio_suspend
 ********************************************************************/
int TAU_IOWRAP_FN(aio_suspend)(const struct aiocb * const cblist[], int n, const struct timespec *timeout) {
  int (*_aio_suspend) (const struct aiocb * const cblist[], int n, const struct timespec *timeout);
  int ret;

  _aio_suspend = TAU_IOWRAP_GET_REAL(int (*) (const struct aiocb * const cblist[], int n, const struct timespec *timeout), aio_suspend);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_suspend(cblist, n, timeout));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_suspend(cblist, n, timeout);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_suspend()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_suspend(cblist, n, timeout);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_suspend called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_suspend)

/*********************************************************************
 * aio_cancel
 ********************************************************************/
int TAU_IOWRAP_FN(aio_cancel)(int fd, struct aiocb *aiocbp) {
  int (*_aio_cancel) (int fd, struct aiocb *aiocbp);
  int ret;

  _aio_cancel = TAU_IOWRAP_GET_REAL(int (*) (int fd, struct aiocb *aiocbp), aio_cancel);

  TAU_IOWRAP_RETURN_UNLESS_READY(_aio_cancel(fd, aiocbp));
  if (Tau_iowrap_checkPassThrough()) {
    return _aio_cancel(fd, aiocbp);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "aio_cancel()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _aio_cancel(fd, aiocbp);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* aio_cancel called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(aio_cancel)

/*********************************************************************
 * lio_listio
 ********************************************************************/

int TAU_IOWRAP_FN(lio_listio)(int mode, struct aiocb * const list[], int nent, struct sigevent *sig) {
  int (*_lio_listio) (int mode, struct aiocb * const list[], int nent, struct sigevent *sig);
  ssize_t ret;

  _lio_listio = TAU_IOWRAP_GET_REAL(int (*) (int mode, struct aiocb * const list[], int nent, struct sigevent *sig), lio_listio);

  TAU_IOWRAP_RETURN_UNLESS_READY(_lio_listio(mode, list, nent, sig));
  if (Tau_iowrap_checkPassThrough()) {
    return _lio_listio(mode, list, nent, sig);
  }
  Tau_iowrap_checkInit();
  TAU_PROFILE_TIMER(t, "lio_listio()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _lio_listio(mode, list, nent, sig);
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE ("* lio_listio called\n");

  return ret;
}
TAU_IOWRAP_INTERPOSE(lio_listio)

#if defined(__GLIBC__)
/*
 * glibc _FORTIFY_SOURCE redirects validated POSIX I/O, stdio, fcntl, and
 * socket calls (e.g., read/pread/fread/open/fprintf/recv with known buffer
 * sizes or non-constant open flags) to fortified __*_chk / __*_2 entry points.
 * Each wrapper forwards to the real glibc fortified symbol via RTLD_NEXT so
 * runtime bounds and flag validation remain active while TAU records timers,
 * file-descriptor metadata, and byte/bandwidth counters.
 *
 * All fortified wrappers hold insideTAU > 0 across TAU bookkeeping and the
 * underlying libc call so nested I/O (e.g., TAU_VERBOSE or internal libc
 * delegation) passes straight through without recursion or double-counting,
 * and preserve errno across TAU calls.
 */

static void tau_iowrap_record_read_metrics(void *bw_event, void *bytes_event,
                                           size_t bytes,
                                           const struct timeval *t1,
                                           const struct timeval *t2) {
  double elapsed_us = (double)(t2->tv_sec - t1->tv_sec) * 1.0e6 +
                      (double)(t2->tv_usec - t1->tv_usec);
  if ((elapsed_us > 1e-12) && (bytes > 0)) {
    double bw = (double)bytes / elapsed_us;
    TAU_CONTEXT_EVENT(bw_event, bw);
    TAU_CONTEXT_EVENT(global_read_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperRead: currentRead = %g\n", elapsed_us);
  }
  if (bytes > 0) {
    TAU_CONTEXT_EVENT(bytes_event, bytes);
    TAU_CONTEXT_EVENT(global_bytes_read, bytes);
  }
}

#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 4))

/*********************************************************************
 * __read_chk
 ********************************************************************/
ssize_t __read_chk(int fd, void *buf, size_t nbytes, size_t buflen) {
  ssize_t (*_read_chk)(int, void *, size_t, size_t) =
      TAU_IOWRAP_GET_REAL(ssize_t (*)(int, void *, size_t, size_t), __read_chk);
  ssize_t ret;
  int saved_errno;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _read_chk(fd, buf, nbytes, buflen);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  TAU_PROFILE_TIMER(t, "read()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _read_chk(fd, buf, nbytes, buflen);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  if (ret > 0) {
    tau_iowrap_record_read_metrics(re, bytesread, (size_t)ret, &t1, &t2);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"read\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"pathname\": \"%s\", \"return\": %zd}",
             fd, buf, nbytes, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __read_chk(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

/*********************************************************************
 * __pread_chk
 ********************************************************************/
ssize_t __pread_chk(int fd, void *buf, size_t nbytes, __off_t offset, size_t bufsize) {
  ssize_t (*_pread_chk)(int, void *, size_t, __off_t, size_t) =
      TAU_IOWRAP_GET_REAL(ssize_t (*)(int, void *, size_t, __off_t, size_t), __pread_chk);
  ssize_t ret;
  int saved_errno;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _pread_chk(fd, buf, nbytes, offset, bufsize);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  TAU_PROFILE_TIMER(t, "pread()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pread_chk(fd, buf, nbytes, offset, bufsize);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  if (ret > 0) {
    tau_iowrap_record_read_metrics(re, bytesread, (size_t)ret, &t1, &t2);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"pread\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"offset\": %" PRId64 ", \"pathname\": \"%s\", \"return\": %zd}",
             fd, buf, nbytes, (int64_t)offset, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __pread_chk(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

#ifdef __USE_LARGEFILE64
/*********************************************************************
 * __pread64_chk
 ********************************************************************/
ssize_t __pread64_chk(int fd, void *buf, size_t nbytes, __off64_t offset, size_t bufsize) {
  ssize_t (*_pread64_chk)(int, void *, size_t, __off64_t, size_t) =
      TAU_IOWRAP_GET_REAL(ssize_t (*)(int, void *, size_t, __off64_t, size_t), __pread64_chk);
  ssize_t ret;
  int saved_errno;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _pread64_chk(fd, buf, nbytes, offset, bufsize);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  TAU_PROFILE_TIMER(t, "pread64()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _pread64_chk(fd, buf, nbytes, offset, bufsize);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  if (ret > 0) {
    tau_iowrap_record_read_metrics(re, bytesread, (size_t)ret, &t1, &t2);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"pread64\", \"args\": {\"fd\": %d, \"buf\": \"%p\", \"count\": %zu, \"offset\": %" PRId64 ", \"pathname\": \"%s\", \"return\": %zd}",
             fd, buf, nbytes, (int64_t)offset, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __pread64_chk(%d) : %zd bytes\n", fd, ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
#endif /* __USE_LARGEFILE64 */

/*********************************************************************
 * __fprintf_chk
 ********************************************************************/
int __fprintf_chk(FILE *stream, int flag, const char *format, ...) {
  int (*_vfprintf_chk)(FILE *, int, const char *, va_list) =
      TAU_IOWRAP_GET_REAL(int (*)(FILE *, int, const char *, va_list), __vfprintf_chk);
  va_list arg;
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    va_start(arg, format);
    ret = _vfprintf_chk(stream, flag, format, arg);
    va_end(arg);
    return ret;
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  double currentWrite = 0.0;
  struct timeval t1, t2;
  int fd = fileno(stream);

  TAU_GET_IOWRAP_EVENT(wb, WRITE_BW, fd);
  TAU_GET_IOWRAP_EVENT(byteswritten, WRITE_BYTES, fd);

  TAU_PROFILE_TIMER(t, "fprintf()", " ", TAU_IO);
  TAU_PROFILE_START(t);
  gettimeofday(&t1, 0);

  va_start(arg, format);
  ret = _vfprintf_chk(stream, flag, format, arg);
  saved_errno = errno;
  va_end(arg);

  gettimeofday(&t2, 0);

  currentWrite = (double)(t2.tv_sec - t1.tv_sec) * 1.0e6 +
                 (double)(t2.tv_usec - t1.tv_usec);
  if ((currentWrite > 1e-12) && (ret > 0)) {
    double bw = (double)ret / currentWrite;
    TAU_CONTEXT_EVENT(wb, bw);
    TAU_CONTEXT_EVENT(global_write_bandwidth, bw);
  } else {
    TAU_VERBOSE("TauWrapperWrite: currentWrite = %g\n", currentWrite);
  }
  if (ret > 0) {
    TAU_CONTEXT_EVENT(byteswritten, ret);
    TAU_CONTEXT_EVENT(global_bytes_written, ret);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"fprintf\", \"args\": {\"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %d}",
             stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* __fprintf_chk called\n");
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

#if (!(defined(TAU_BGP) || defined(TAU_XLC)))
/*********************************************************************
 * __recv_chk
 ********************************************************************/
ssize_t __recv_chk(int fd, void *buf, size_t n, size_t buflen, int flags) {
  ssize_t (*_recv_chk)(int, void *, size_t, size_t, int) =
      TAU_IOWRAP_GET_REAL(ssize_t (*)(int, void *, size_t, size_t, int), __recv_chk);
  ssize_t ret;
  int saved_errno;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _recv_chk(fd, buf, n, buflen, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  TAU_PROFILE_TIMER(t, "recv()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesrecv, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _recv_chk(fd, buf, n, buflen, flags);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  if (ret > 0) {
    tau_iowrap_record_read_metrics(re, bytesrecv, (size_t)ret, &t1, &t2);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __recv_chk : %zd bytes\n", ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

#ifndef _AIX
/*********************************************************************
 * __recvfrom_chk
 ********************************************************************/
ssize_t __recvfrom_chk(int fd, void *buf, size_t n, size_t buflen, int flags,
                       struct sockaddr *addr, socklen_t *addr_len) {
  ssize_t (*_recvfrom_chk)(int, void *, size_t, size_t, int,
                           struct sockaddr *, socklen_t *) =
      TAU_IOWRAP_GET_REAL(ssize_t (*)(int, void *, size_t, size_t, int,
                                      struct sockaddr *, socklen_t *), __recvfrom_chk);
  ssize_t ret;
  int saved_errno;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _recvfrom_chk(fd, buf, n, buflen, flags, addr, addr_len);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  TAU_PROFILE_TIMER(t, "recvfrom()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesrecvfrom, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _recvfrom_chk(fd, buf, n, buflen, flags, addr, addr_len);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  if (ret > 0) {
    tau_iowrap_record_read_metrics(re, bytesrecvfrom, (size_t)ret, &t1, &t2);
  }

  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __recvfrom_chk : %zd bytes\n", ret);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
#endif /* !_AIX */
#endif /* !(TAU_BGP || TAU_XLC) */

#endif /* GLIBC >= 2.4 */

#if (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 7))

/*********************************************************************
 * __fread_chk
 ********************************************************************/
size_t __fread_chk(void *ptr, size_t ptrlen, size_t size, size_t n, FILE *stream) {
  size_t (*_fread_chk)(void *, size_t, size_t, size_t, FILE *) =
      TAU_IOWRAP_GET_REAL(size_t (*)(void *, size_t, size_t, size_t, FILE *), __fread_chk);
  size_t ret;
  size_t count;
  int saved_errno;
  int fd;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _fread_chk(ptr, ptrlen, size, n, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  fd = fileno(stream);
  TAU_PROFILE_TIMER(t, "fread()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _fread_chk(ptr, ptrlen, size, n, stream);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  count = ret * size;
  if (count > 0) {
    tau_iowrap_record_read_metrics(re, bytesread, count, &t1, &t2);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"fread\", \"args\": {\"ptr\": \"%p\", \"size\": %zu, \"nmemb\": %zu, \"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %zu}",
             ptr, size, n, stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __fread_chk : %zu items (%zu bytes)\n", ret, count);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

/*********************************************************************
 * __fread_unlocked_chk
 ********************************************************************/
size_t __fread_unlocked_chk(void *ptr, size_t ptrlen, size_t size, size_t n, FILE *stream) {
  size_t (*_fread_unlocked_chk)(void *, size_t, size_t, size_t, FILE *) =
      TAU_IOWRAP_GET_REAL(size_t (*)(void *, size_t, size_t, size_t, FILE *), __fread_unlocked_chk);
  size_t ret;
  size_t count;
  int saved_errno;
  int fd;
  struct timeval t1, t2;

  if (Tau_iowrap_checkPassThrough()) {
    return _fread_unlocked_chk(ptr, ptrlen, size, n, stream);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();

  fd = fileno(stream);
  TAU_PROFILE_TIMER(t, "fread_unlocked()", " ", TAU_READ|TAU_IO);
  TAU_GET_IOWRAP_EVENT(re, READ_BW, fd);
  TAU_GET_IOWRAP_EVENT(bytesread, READ_BYTES, fd);
  TAU_PROFILE_START(t);

  gettimeofday(&t1, 0);
  ret = _fread_unlocked_chk(ptr, ptrlen, size, n, stream);
  saved_errno = errno;
  gettimeofday(&t2, 0);

  count = ret * size;
  if (count > 0) {
    tau_iowrap_record_read_metrics(re, bytesread, count, &t1, &t2);
  }

  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    const char *tmp = Tau_get_pathname_from_fid(fd);
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"fread_unlocked\", \"args\": {\"ptr\": \"%p\", \"size\": %zu, \"nmemb\": %zu, \"fd\": \"%p\", \"pathname\": \"%s\", \"return\": %zu}",
             ptr, size, n, stream, tmp, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);

  TAU_VERBOSE("* TAU: __fread_unlocked_chk : %zu items (%zu bytes)\n", ret, count);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

#ifndef __USE_FILE_OFFSET64
/*********************************************************************
 * __open_2
 ********************************************************************/
int __open_2(const char *pathname, int flags) {
  int (*_open_2)(const char *, int) =
      TAU_IOWRAP_GET_REAL(int (*)(const char *, int), __open_2);
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    return _open_2(pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "open()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _open_2(pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"open\", \"args\": {\"pathname\": \"%s\", \"flags\": %d, \"return\": %d}",
             pathname, flags, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE("* __open_2 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

/*********************************************************************
 * __openat_2
 ********************************************************************/
int __openat_2(int dirfd, const char *pathname, int flags) {
  int (*_openat_2)(int, const char *, int) =
      TAU_IOWRAP_GET_REAL(int (*)(int, const char *, int), __openat_2);
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    return _openat_2(dirfd, pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "openat()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _openat_2(dirfd, pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"openat\", \"args\": {\"dirfd\": %d, \"pathname\": \"%s\", \"flags\": %d, \"return\": %d}",
             dirfd, pathname, flags, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE("* __openat_2 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
#endif /* !__USE_FILE_OFFSET64 */

#ifdef __USE_LARGEFILE64
/*********************************************************************
 * __open64_2
 ********************************************************************/
int __open64_2(const char *pathname, int flags) {
  int (*_open64_2)(const char *, int) =
      TAU_IOWRAP_GET_REAL(int (*)(const char *, int), __open64_2);
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    return _open64_2(pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "open64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _open64_2(pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"open64\", \"args\": {\"pathname\": \"%s\", \"flags\": %d, \"return\": %d}",
             pathname, flags, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE("* __open64_2 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}

/*********************************************************************
 * __openat64_2
 ********************************************************************/
int __openat64_2(int dirfd, const char *pathname, int flags) {
  int (*_openat64_2)(int, const char *, int) =
      TAU_IOWRAP_GET_REAL(int (*)(int, const char *, int), __openat64_2);
  int ret;
  int saved_errno;

  if (Tau_iowrap_checkPassThrough()) {
    return _openat64_2(dirfd, pathname, flags);
  }

  Tau_iowrap_checkInit();
  Tau_global_incr_insideTAU();
  TAU_IOWRAPPER_METADATA_SETUP

  TAU_PROFILE_TIMER(t, "openat64()", " ", TAU_IO);
  TAU_PROFILE_START(t);

  ret = _openat64_2(dirfd, pathname, flags);
  saved_errno = errno;
  if (ret != -1) {
    Tau_iowrap_registerEvents(ret, pathname);
  }
  if (TauEnv_get_current_timer_exit_params() == 1) {
    char event_name[4096];
    snprintf(event_name, sizeof(event_name),
             "\"cat\": \"POSIX\", \"name\": \"openat64\", \"args\": {\"dirfd\": %d, \"pathname\": \"%s\", \"flags\": %d, \"return\": %d}",
             dirfd, pathname, flags, ret);
    Tau_posix_plugin_trace_current_timer(event_name);
  }
  TAU_PROFILE_STOP(t);
  TAU_IOWRAPPER_WRITE_FILE_METADATA(flags, pathname)

  TAU_VERBOSE("* __openat64_2 called on %s\n", pathname);
  Tau_global_decr_insideTAU();
  errno = saved_errno;
  return ret;
}
#endif /* __USE_LARGEFILE64 */

#endif /* GLIBC >= 2.7 */
#endif /* __GLIBC__ */

/*********************************************************************
 * exit
 ********************************************************************/
/* exit moved to TauWrapSyscalls.cpp */
/*
void exit(int status) {

  static void (*_internal_exit) (int status) = NULL;

  int ret;
  TAU_VERBOSE("TAU: Inside %s: %s: status = %d\n", __FILE__, __func__, status);

  TAU_PROFILE_EXIT("EXITING from TAU...");


  if (_internal_exit == NULL) {
    _internal_exit = (void (*) (int status)) dlsym(RTLD_NEXT, "exit");
  }

  TAU_VERBOSE("TAU: calling _internal_exit \n");
  _internal_exit(status);
}
*/

/*********************************************************************
 * EOF
 ********************************************************************/
