#include "ffmpegkit_wrapper.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"

namespace {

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

} // namespace

class FFplayStopTest : public ::testing::Test {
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

TEST_F(FFplayStopTest, StopImmediatelyAfterExecuteAsyncEndsSession) {
  const std::string command =
      std::string("-loglevel fatal -i ") + TEST_VIDEO_FILE;

  for (int i = 0; i < 10; ++i) {
    std::atomic<int> completions{0};
    FFplaySessionHandle session = ffplay_kit_create_session_with_callbacks(
        command.c_str(), count_completion, nullptr, &completions);
    ASSERT_NE(session, nullptr) << "iteration " << i;

    ffplay_kit_session_execute_async(session, 1000);
    ffplay_kit_session_stop(session); // no wait: this is the race under test

    EXPECT_TRUE(wait_until([&] { return is_terminal(session); }, 5000))
        << "iteration " << i << ": session still running after stop";
    EXPECT_EQ(ffplay_kit_session_is_playing(session), 0)
        << "iteration " << i;
    EXPECT_EQ(ffmpeg_kit_session_get_state(session),
              FFMPEG_KIT_SESSION_STATE_COMPLETED)
        << "iteration " << i;
    EXPECT_TRUE(wait_until([&] { return completions.load() >= 1; }, 5000))
        << "iteration " << i << ": completion callback not called";
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(completions.load(), 1) << "iteration " << i;

    ffmpeg_kit_handle_release(session);
  }

  // A stop must not leak into the next session.
  FFplaySessionHandle next = ffplay_kit_create_session(command.c_str());
  ASSERT_NE(next, nullptr);
  ffplay_kit_session_execute_async(next, 1000);
  EXPECT_TRUE(wait_until(
      [&] { return ffplay_kit_session_is_playing(next) == 1; }, 5000));
  EXPECT_EQ(ffmpeg_kit_session_get_state(next),
            FFMPEG_KIT_SESSION_STATE_RUNNING);
  ffplay_kit_session_stop(next);
  EXPECT_TRUE(wait_until([&] { return is_terminal(next); }, 5000));
  ffmpeg_kit_handle_release(next);
}
