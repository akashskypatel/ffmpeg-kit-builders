#include "ffmpegkit_wrapper.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <string>
#include <thread>

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"

// A forced av_assert0 failure on a library worker thread must end that session
// with an error, leave the host process alive, and not poison the next session.

namespace {

constexpr int kWorkerScheduler = 1; // FFMPEG_KIT_TEST_WORKER_SCHED
constexpr int kWorkerFFplay = 2;    // FFMPEG_KIT_TEST_WORKER_FFPLAY

bool wait_until(const std::function<bool()> &condition, int timeout_ms) {
  for (int waited = 0; waited < timeout_ms; waited += 10) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return condition();
}

void count_completion(FFplaySessionHandle, void *user_data) {
  static_cast<std::atomic<int> *>(user_data)->fetch_add(1);
}

bool is_terminal(FFplaySessionHandle session) {
  FFmpegKitSessionState state = ffmpeg_kit_session_get_state(session);
  return state == FFMPEG_KIT_SESSION_STATE_COMPLETED ||
         state == FFMPEG_KIT_SESSION_STATE_FAILED;
}

// Runs an FFmpeg session on a helper thread and returns its return code, or
// false through finished when it did not end within timeout_s.
int64_t run_ffmpeg_session(const std::string &arguments, int timeout_s,
                           bool *finished) {
  std::string command =
      "-nostdin -hide_banner -loglevel error " + arguments;
  auto result = std::async(std::launch::async, [command]() -> int64_t {
    FFmpegSessionHandle session = ffmpeg_kit_execute(command.c_str());
    return ffmpeg_kit_session_get_return_code(session);
  });
  *finished = result.wait_for(std::chrono::seconds(timeout_s)) ==
              std::future_status::ready;
  return *finished ? result.get() : 0;
}

const char *kFFmpegArguments =
    "-f lavfi -i testsrc=duration=1:size=320x240:rate=10 -f null -";

} // namespace

class WorkerAssertTest : public ::testing::Test {
protected:
  void SetUp() override {
#ifdef _WIN32
    _putenv("SDL_VIDEODRIVER=dummy");
    _putenv("SDL_AUDIODRIVER=dummy");
    _putenv("DISPLAY=:0");
#elif defined(__APPLE__)
    setenv("SDL_VIDEODRIVER", "offscreen", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    setenv("DISPLAY", ":0", 1);
#else
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    setenv("DISPLAY", ":0", 1);
#endif
  }
};

TEST_F(WorkerAssertTest, SchedulerTaskAssertEndsSessionAndNextSessionSucceeds) {
  ffmpeg_kit_test_arm_worker_assert(kWorkerScheduler);

  bool finished = false;
  int64_t armed_rc = run_ffmpeg_session(kFFmpegArguments, 10, &finished);
  ASSERT_TRUE(finished) << "armed FFmpeg session did not end within 10 s";
  EXPECT_NE(armed_rc, 0) << "a failed worker task must fail the session";

  bool next_finished = false;
  int64_t next_rc = run_ffmpeg_session(kFFmpegArguments, 10, &next_finished);
  ASSERT_TRUE(next_finished) << "session after the assertion did not end";
  EXPECT_EQ(next_rc, 0);
}

TEST_F(WorkerAssertTest, FFplayThreadAssertEndsSessionAndNextSessionPlays) {
  const std::string command =
      std::string("-loglevel fatal -i ") + TEST_VIDEO_FILE;

  ffmpeg_kit_test_arm_worker_assert(kWorkerFFplay);

  std::atomic<int> completions{0};
  FFplaySessionHandle armed = ffplay_kit_create_session_with_callbacks(
      command.c_str(), count_completion, nullptr, &completions);
  ASSERT_NE(armed, nullptr);
  ffplay_kit_session_execute_async(armed, 1000);
  EXPECT_TRUE(wait_until([&] { return is_terminal(armed); }, 10000))
      << "armed FFplay session did not end within 10 s";

  std::atomic<int> next_completions{0};
  FFplaySessionHandle next = ffplay_kit_create_session_with_callbacks(
      command.c_str(), count_completion, nullptr, &next_completions);
  ASSERT_NE(next, nullptr);
  ffplay_kit_session_execute_async(next, 1000);
  // FFplay keeps the last frame at the end of the input (no -autoexit), so
  // the next session is checked for playback and then stopped.
  EXPECT_TRUE(
      wait_until([&] { return ffplay_kit_session_is_playing(next); }, 10000))
      << "FFplay session after the assertion did not start playing";
  ffplay_kit_session_stop(next);
  EXPECT_TRUE(wait_until([&] { return is_terminal(next); }, 10000))
      << "FFplay session after the assertion did not stop";
  EXPECT_EQ(ffmpeg_kit_session_get_state(next),
            FFMPEG_KIT_SESSION_STATE_COMPLETED);
  EXPECT_TRUE(wait_until([&] { return next_completions.load() == 1; }, 5000));
}
