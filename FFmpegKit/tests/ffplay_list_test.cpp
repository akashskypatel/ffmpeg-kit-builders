#include "ffmpegkit_wrapper.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>

#include "libavutil/error.h"

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"
#define TEST_AUDIO_FILE FFMPEG_KIT_TEST_DIR "/dummy_audio.wav"

namespace {

bool wait_until(const std::function<bool()> &condition, int timeout_ms) {
  for (int waited = 0; waited < timeout_ms; waited += 50) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return condition();
}

// The list needs libass. Builds without it answer every list call with
// AVERROR(ENOSYS), so the libass tests probe for it at run time.
bool list_supported(FFplaySessionHandle session) {
  return ffplay_kit_session_list_hide(session) != AVERROR(ENOSYS);
}

FFplaySessionHandle start_playing(const std::string &input,
                                  const std::string &options = "") {
  std::string command = "-loglevel fatal " + options + "-i " + input;
  FFplaySessionHandle session = ffplay_kit_create_session(command.c_str());
  if (!session) {
    return nullptr;
  }
  ffplay_kit_session_execute_async(session, 1000);
  wait_until([&] { return ffplay_kit_session_is_playing(session) == 1; },
             5000);
  return session;
}

void stop_and_release(FFplaySessionHandle session) {
  ffplay_kit_session_stop(session);
  ffmpeg_kit_handle_release(session);
}

std::string current_input(FFplaySessionHandle session) {
  char buffer[1024] = {0};
  EXPECT_GE(ffplay_kit_session_get_current_input(session, buffer,
                                                 sizeof(buffer)),
            0);
  return buffer;
}

double probe_duration(const std::string &path) {
  MediaInformationSessionHandle probe =
      ffprobe_kit_get_media_information(path.c_str());
  MediaInformationHandle info =
      probe ? media_information_session_get_media_information(probe)
            : nullptr;
  char *duration = info ? media_information_get_duration(info) : nullptr;
  double seconds = duration ? strtod(duration, nullptr) : -1.0;
  free(duration);
  if (probe) {
    ffmpeg_kit_handle_release(probe);
  }
  return seconds;
}

// Writes a copy of the test video with two chapters, so the list has chapters.
std::string make_chaptered_video(const std::filesystem::path &dir) {
  std::filesystem::create_directories(dir);
  std::filesystem::path metadata = dir / "chapters.ffmetadata";
  std::ofstream(metadata)
      << ";FFMETADATA1\n"
         "[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=500\ntitle=One\n"
         "[CHAPTER]\nTIMEBASE=1/1000\nSTART=500\nEND=1000\ntitle=Two\n";
  std::filesystem::path output = dir / "chaptered.mkv";
  std::string command =
      std::string("-y -nostdin -hide_banner -loglevel error -i \"") +
      TEST_VIDEO_FILE + "\" -i \"" + metadata.string() +
      "\" -map 0 -map_chapters 1 -c copy \"" + output.string() + "\"";
  FFmpegSessionHandle session = ffmpeg_kit_execute(command.c_str());
  bool ok = ffmpeg_kit_session_get_return_code(session) == 0;
  ffmpeg_kit_handle_release(session);
  return ok ? output.string() : std::string();
}

} // namespace

class FFplayListTest : public ::testing::Test {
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

TEST_F(FFplayListTest, InvalidSessionIsRejected) {
  EXPECT_EQ(ffplay_kit_session_list_show_chapters(nullptr), AVERROR(EINVAL));
  EXPECT_EQ(ffplay_kit_session_list_is_visible(nullptr), AVERROR(EINVAL));
  char buffer[16];
  EXPECT_EQ(ffplay_kit_session_get_current_input(nullptr, buffer,
                                                 sizeof(buffer)),
            AVERROR(EINVAL));
}

TEST_F(FFplayListTest, ListCallsWithoutLibassReportNotSupported) {
  FFplaySessionHandle session = start_playing(TEST_VIDEO_FILE);
  ASSERT_NE(session, nullptr);
  if (list_supported(session)) {
    stop_and_release(session);
    GTEST_SKIP() << "this build has libass, see the libass tests";
  }

  EXPECT_EQ(ffplay_kit_session_list_show_chapters(session), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_show_files(session, nullptr),
            AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_hide(session), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_move(session, 1), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_choose(session), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_search(session, "a"), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_tap(session, 1, 1), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_is_visible(session), 0);
  EXPECT_EQ(current_input(session), TEST_VIDEO_FILE);

  stop_and_release(session);
}

TEST_F(FFplayListTest, NoDisplaySessionReportsNotSupported) {
  FFplaySessionHandle session = start_playing(TEST_VIDEO_FILE, "-nodisp ");
  ASSERT_NE(session, nullptr);

  EXPECT_EQ(ffplay_kit_session_list_show_chapters(session), AVERROR(ENOSYS));
  EXPECT_EQ(ffplay_kit_session_list_is_visible(session), 0);

  stop_and_release(session);
}

TEST_F(FFplayListTest, ShowChaptersAndHide) {
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "ffplay_list_chapters";
  std::string chaptered = make_chaptered_video(dir);
  ASSERT_FALSE(chaptered.empty());

  FFplaySessionHandle session = start_playing(chaptered);
  ASSERT_NE(session, nullptr);
  if (!list_supported(session)) {
    stop_and_release(session);
    GTEST_SKIP() << "this build lacks libass, so the list cannot be shown";
  }

  EXPECT_EQ(ffplay_kit_session_list_show_chapters(session), 0);
  EXPECT_TRUE(wait_until(
      [&] { return ffplay_kit_session_list_is_visible(session) == 1; }, 5000));

  EXPECT_EQ(ffplay_kit_session_list_hide(session), 0);
  EXPECT_TRUE(wait_until(
      [&] { return ffplay_kit_session_list_is_visible(session) == 0; }, 5000));

  EXPECT_EQ(ffplay_kit_session_is_playing(session), 1);
  stop_and_release(session);
  std::filesystem::remove_all(dir);
}

TEST_F(FFplayListTest, ChooseMediaFileReplacesInput) {
  FFplaySessionHandle session = start_playing(TEST_VIDEO_FILE);
  ASSERT_NE(session, nullptr);
  if (!list_supported(session)) {
    stop_and_release(session);
    GTEST_SKIP() << "this build lacks libass, so the list cannot be shown";
  }
  ASSERT_EQ(current_input(session), TEST_VIDEO_FILE);

  EXPECT_EQ(ffplay_kit_session_list_show_files(session, FFMPEG_KIT_TEST_DIR),
            0);
  ASSERT_TRUE(wait_until(
      [&] { return ffplay_kit_session_list_is_visible(session) == 1; }, 5000));

  // Searching narrows the list to the one row, which is then the selection.
  EXPECT_EQ(ffplay_kit_session_list_search(session, "dummy_audio"), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(ffplay_kit_session_list_choose(session), 0);

  std::string last;
  ASSERT_TRUE(wait_until(
      [&] {
        // The list resolves the directory, so compare files, not strings
        // (on Windows the chosen path gains a drive letter).
        std::error_code ec;
        last = current_input(session);
        return std::filesystem::equivalent(last, TEST_AUDIO_FILE, ec);
      },
      10000))
      << "current input: " << last;
  EXPECT_EQ(ffplay_kit_session_is_playing(session), 1);
  EXPECT_NEAR(ffplay_kit_session_get_duration(session),
              probe_duration(TEST_AUDIO_FILE), 0.25);

  stop_and_release(session);
}

TEST_F(FFplayListTest, ChooseNonMediaFileKeepsPlayback) {
  FFplaySessionHandle session = start_playing(TEST_VIDEO_FILE);
  ASSERT_NE(session, nullptr);
  if (!list_supported(session)) {
    stop_and_release(session);
    GTEST_SKIP() << "this build lacks libass, so the list cannot be shown";
  }

  EXPECT_EQ(ffplay_kit_session_list_show_files(session, FFMPEG_KIT_TEST_DIR),
            0);
  ASSERT_TRUE(wait_until(
      [&] { return ffplay_kit_session_list_is_visible(session) == 1; }, 5000));
  EXPECT_EQ(ffplay_kit_session_list_search(session, "asan.supp"), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(ffplay_kit_session_list_choose(session), 0);

  std::this_thread::sleep_for(std::chrono::seconds(2));
  EXPECT_EQ(current_input(session), TEST_VIDEO_FILE);
  EXPECT_EQ(ffplay_kit_session_is_playing(session), 1);

  stop_and_release(session);
}
