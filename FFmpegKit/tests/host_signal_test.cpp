#ifndef _WIN32

#include "ffmpegkit_wrapper.h"

#include <gtest/gtest.h>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"

namespace {

void host_sigint_handler(int) {}
void host_sigterm_handler(int) {}

bool wait_until(const std::function<bool()> &condition, int timeout_ms) {
  for (int waited = 0; waited < timeout_ms; waited += 10) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return condition();
}

bool handler_is(int signo, void (*handler)(int)) {
  struct sigaction current = {};
  if (sigaction(signo, nullptr, &current) != 0) {
    return false;
  }
  return current.sa_handler == handler;
}

// Puts the saved disposition back when the test leaves scope.
class SignalRestorer {
public:
  SignalRestorer(int signo, const struct sigaction &previous)
      : _signo(signo), _previous(previous) {}
  ~SignalRestorer() { sigaction(_signo, &_previous, nullptr); }

private:
  int _signo;
  struct sigaction _previous;
};

} // namespace

TEST(HostSignalTest, HostSignalHandlersAreUntouched) {
  setenv("SDL_VIDEODRIVER", "dummy", 1);
  setenv("SDL_AUDIODRIVER", "dummy", 1);
  setenv("DISPLAY", ":0", 1);

  struct sigaction host_int = {};
  host_int.sa_handler = host_sigint_handler;
  sigemptyset(&host_int.sa_mask);
  host_int.sa_flags = 0;
  struct sigaction host_term = host_int;
  host_term.sa_handler = host_sigterm_handler;

  struct sigaction saved_int = {};
  struct sigaction saved_term = {};
  ASSERT_EQ(sigaction(SIGINT, &host_int, &saved_int), 0);
  SignalRestorer restore_int(SIGINT, saved_int);
  ASSERT_EQ(sigaction(SIGTERM, &host_term, &saved_term), 0);
  SignalRestorer restore_term(SIGTERM, saved_term);

  const std::filesystem::path output =
      std::filesystem::temp_directory_path() /
      ("ffmpegkit_host_signal_" + std::to_string(getpid()) + ".mp4");
  const std::string ffmpeg_command =
      "-y -nostdin -hide_banner -loglevel error -f lavfi -i "
      "testsrc=duration=1:size=320x240:rate=10 \"" +
      output.string() + "\"";
  FFmpegSessionHandle ffmpeg = ffmpeg_kit_execute(ffmpeg_command.c_str());
  ASSERT_NE(ffmpeg, nullptr);
  EXPECT_EQ(ffmpeg_kit_session_get_return_code(ffmpeg), 0);
  ffmpeg_kit_handle_release(ffmpeg);
  EXPECT_TRUE(handler_is(SIGINT, host_sigint_handler)) << "after ffmpeg";
  EXPECT_TRUE(handler_is(SIGTERM, host_sigterm_handler)) << "after ffmpeg";

  MediaInformationSessionHandle probe =
      ffprobe_kit_get_media_information(output.string().c_str());
  ASSERT_NE(probe, nullptr);
  EXPECT_EQ(ffmpeg_kit_session_get_return_code(probe), 0);
  ffmpeg_kit_handle_release(probe);
  EXPECT_TRUE(handler_is(SIGINT, host_sigint_handler)) << "after ffprobe";
  EXPECT_TRUE(handler_is(SIGTERM, host_sigterm_handler)) << "after ffprobe";

  FFplaySessionHandle play =
      ffplay_kit_create_session("-loglevel fatal -i " TEST_VIDEO_FILE);
  ASSERT_NE(play, nullptr);
  ffplay_kit_session_execute_async(play, 1000);
  EXPECT_TRUE(wait_until(
      [&] { return ffplay_kit_session_is_playing(play) == 1; }, 5000));
  ffplay_kit_session_stop(play);
  EXPECT_TRUE(wait_until(
      [&] { return ffplay_kit_session_is_playing(play) == 0; }, 5000));
  ffmpeg_kit_handle_release(play);
  EXPECT_TRUE(handler_is(SIGINT, host_sigint_handler)) << "after ffplay";
  EXPECT_TRUE(handler_is(SIGTERM, host_sigterm_handler)) << "after ffplay";

  std::error_code ignored;
  std::filesystem::remove(output, ignored);
}

namespace {

std::string pipe_writer_command(int write_fd) {
  return "-y -nostdin -hide_banner -loglevel error -f lavfi "
         "-i testsrc=d=1 -f rawvideo pipe:" +
         std::to_string(write_fd);
}

// A pipe whose read end is already closed: writes to it fail with EPIPE.
int closed_pipe_write_end() {
  int fds[2];
  if (pipe(fds) != 0) {
    return -1;
  }
  close(fds[0]);
  return fds[1];
}

// Body of the forked child. It keeps the default SIGPIPE disposition, so a
// SIGPIPE that reached the process would terminate it. Returns the exit code.
int library_writes_in_child() {
  signal(SIGPIPE, SIG_DFL);

  // Synchronous session on the calling thread.
  int fd = closed_pipe_write_end();
  if (fd < 0) {
    return 10;
  }
  FFmpegSessionHandle sync_session =
      ffmpeg_kit_execute(pipe_writer_command(fd).c_str());
  if (!sync_session) {
    return 11;
  }
  int sync_rc = ffmpeg_kit_session_get_return_code(sync_session);
  ffmpeg_kit_handle_release(sync_session);
  close(fd);
  if (sync_rc == 0) {
    return 12; // the write had to fail
  }

  // The caller's signal mask must be restored after the call.
  sigset_t mask;
  sigemptyset(&mask);
  pthread_sigmask(SIG_BLOCK, nullptr, &mask);
  if (sigismember(&mask, SIGPIPE) == 1) {
    return 13;
  }

  // Asynchronous session, whose work runs on a library thread.
  fd = closed_pipe_write_end();
  if (fd < 0) {
    return 14;
  }
  FFmpegSessionHandle async_session =
      ffmpeg_kit_create_session(pipe_writer_command(fd).c_str());
  if (!async_session) {
    return 15;
  }
  ffmpeg_kit_session_execute_async(async_session);
  bool finished = wait_until(
      [&] {
        FFmpegKitSessionState state = ffmpeg_kit_session_get_state(async_session);
        return state == FFMPEG_KIT_SESSION_STATE_COMPLETED ||
               state == FFMPEG_KIT_SESSION_STATE_FAILED;
      },
      30000);
  close(fd);
  if (!finished) {
    return 16;
  }
  int async_rc = ffmpeg_kit_session_get_return_code(async_session);
  ffmpeg_kit_handle_release(async_session);
  return async_rc == 0 ? 17 : 0;
}

} // namespace

TEST(HostSignalTest, LibraryWritesToClosedPipeDoNotRaiseSigpipe) {
  std::fflush(nullptr); // keep the child from repeating buffered output
  pid_t pid = fork();
  ASSERT_NE(pid, -1);
  if (pid == 0) {
    _exit(library_writes_in_child());
  }

  int status = 0;
  ASSERT_EQ(waitpid(pid, &status, 0), pid);
  ASSERT_TRUE(WIFEXITED(status))
      << "child was terminated by signal "
      << (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  EXPECT_EQ(WEXITSTATUS(status), 0);
}

#endif // !_WIN32
