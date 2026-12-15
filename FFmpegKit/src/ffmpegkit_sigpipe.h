/*
 * SIGPIPE containment for FFmpegKit.
 *
 * A write to a pipe or socket with no reader raises SIGPIPE on the writing
 * thread, and its default action terminates the whole host process. The
 * library does not change the process disposition (that is the host's
 * decision). Instead:
 *
 *  - every thread the library creates is created with SIGPIPE blocked in the
 *    creating thread, so the new thread inherits the blocked mask from its
 *    first instruction and its writes fail with EPIPE;
 *  - synchronous work on the caller's thread blocks SIGPIPE for the duration
 *    of the call, and before restoring the caller's mask it drains any SIGPIPE
 *    the call generated (only when none was pending before the call).
 *
 * On Windows and Emscripten there is no SIGPIPE and every helper is a no-op.
 */

#ifndef FFMPEGKIT_SIGPIPE_H
#define FFMPEGKIT_SIGPIPE_H

#if defined(_WIN32) || defined(__EMSCRIPTEN__)

typedef int ffmpegkit_sigmask_t;
#define ffmpegkit_pthread_create pthread_create

static inline void ffmpegkit_block_sigpipe(ffmpegkit_sigmask_t *saved) {
  (void)saved;
}

static inline void ffmpegkit_restore_sigmask(const ffmpegkit_sigmask_t *saved) {
  (void)saved;
}

static inline void ffmpegkit_sigpipe_scope_enter(ffmpegkit_sigmask_t *saved,
                                                 int *pending_before) {
  (void)saved;
  *pending_before = 0;
}

static inline void ffmpegkit_sigpipe_scope_leave(const ffmpegkit_sigmask_t *saved,
                                                 int pending_before) {
  (void)saved;
  (void)pending_before;
}

#else /* POSIX */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>

typedef sigset_t ffmpegkit_sigmask_t;

/* Blocks SIGPIPE in the calling thread; the previous mask goes to *saved. */
static inline void ffmpegkit_block_sigpipe(ffmpegkit_sigmask_t *saved) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &set, saved);
}

static inline void ffmpegkit_restore_sigmask(const ffmpegkit_sigmask_t *saved) {
  pthread_sigmask(SIG_SETMASK, saved, NULL);
}

/* pthread_create() with SIGPIPE blocked in the creator, so the new thread
 * starts with SIGPIPE blocked. */
static inline int ffmpegkit_pthread_create(pthread_t *thread,
                                           const pthread_attr_t *attributes,
                                           void *(*start)(void *), void *arg) {
  ffmpegkit_sigmask_t saved;
  int rc;
  ffmpegkit_block_sigpipe(&saved);
  rc = pthread_create(thread, attributes, start, arg);
  ffmpegkit_restore_sigmask(&saved);
  return rc;
}

/* Entry of a synchronous call: block SIGPIPE, remember the caller's mask and
 * whether SIGPIPE was already pending. */
static inline void ffmpegkit_sigpipe_scope_enter(ffmpegkit_sigmask_t *saved,
                                                 int *pending_before) {
  sigset_t pending;
  ffmpegkit_block_sigpipe(saved);
  sigpending(&pending);
  *pending_before = sigismember(&pending, SIGPIPE) == 1;
}

/* Exit of a synchronous call: drain a SIGPIPE generated during the call, so
 * the caller never sees one the library caused, then restore the mask. A
 * SIGPIPE that was already pending on entry is left alone. */
static inline void ffmpegkit_sigpipe_scope_leave(const ffmpegkit_sigmask_t *saved,
                                                 int pending_before) {
  if (!pending_before) {
    sigset_t pending;
    sigset_t set;
    sigpending(&pending);
    if (sigismember(&pending, SIGPIPE) == 1) {
      sigemptyset(&set);
      sigaddset(&set, SIGPIPE);
#if defined(__APPLE__)
      /* sigtimedwait() is not available on Apple platforms. The signal is
       * blocked and already pending, so sigwait() returns without waiting. */
      int sig;
      sigwait(&set, &sig);
#else
      struct timespec zero = {0, 0};
      while (sigtimedwait(&set, NULL, &zero) < 0 && errno == EINTR) {
      }
#endif
    }
  }
  ffmpegkit_restore_sigmask(saved);
}

#endif /* POSIX */

#ifdef __cplusplus
/* Scope guard for a synchronous call on the caller's thread. */
class FFmpegKitSigpipeScope {
public:
  FFmpegKitSigpipeScope() {
    ffmpegkit_sigpipe_scope_enter(&_saved, &_pendingBefore);
  }
  ~FFmpegKitSigpipeScope() {
    ffmpegkit_sigpipe_scope_leave(&_saved, _pendingBefore);
  }
  FFmpegKitSigpipeScope(const FFmpegKitSigpipeScope &) = delete;
  FFmpegKitSigpipeScope &operator=(const FFmpegKitSigpipeScope &) = delete;

private:
  ffmpegkit_sigmask_t _saved;
  int _pendingBefore;
};
#endif /* __cplusplus */

#endif /* FFMPEGKIT_SIGPIPE_H */
