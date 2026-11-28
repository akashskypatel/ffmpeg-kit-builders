#include "ffmpegkit_wrapper.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"

namespace {

constexpr intptr_t kWorkerValue = 0x5A17;

struct LogCapture {
  std::mutex mutex;
  std::vector<std::string> messages;
};

LogCapture &Capture() {
  static LogCapture capture;
  return capture;
}

void CaptureGlobalLog(int64_t /*session_id*/, int64_t /*sequence*/,
                      int32_t /*level*/, char *owned_message,
                      void * /*user_data*/) {
  if (owned_message) {
    std::lock_guard<std::mutex> lock(Capture().mutex);
    Capture().messages.emplace_back(owned_message);
    ffmpeg_kit_free(owned_message);
  }
}

// Returns the number of threads in this process, or -1 when unavailable.
long CurrentThreadCount() {
#if defined(_WIN32)
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return -1;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  const DWORD pid = GetCurrentProcessId();
  long count = 0;
  if (Thread32First(snap, &entry)) {
    do {
      if (entry.th32OwnerProcessID == pid)
        ++count;
    } while (Thread32Next(snap, &entry));
  }
  CloseHandle(snap);
  return count;
#elif defined(__linux__)
  std::error_code ec;
  std::filesystem::directory_iterator it("/proc/self/task", ec), end;
  long count = 0;
  for (; !ec && it != end; it.increment(ec))
    ++count;
  return ec ? -1 : count;
#else
  return -1;
#endif
}

int EnvIterations(const char *name, int fallback) {
  const char *value = std::getenv(name);
  if (!value || !*value)
    return fallback;
  char *end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  return (end && *end == '\0' && parsed > 0) ? static_cast<int>(parsed)
                                              : fallback;
}

void ExpectRoundtrip(int worker_ms, int join_ms) {
  intptr_t value = 0;
  const int rc = ffmpeg_kit_test_pthread_join_roundtrip(worker_ms, join_ms,
                                                       &value);
  EXPECT_EQ(rc, 0) << "worker_ms=" << worker_ms << " join_ms=" << join_ms;
  EXPECT_EQ(value, kWorkerValue) << "worker_ms=" << worker_ms
                                 << " join_ms=" << join_ms;
}

void ExtractJpeg(const std::filesystem::path &out_file) {
  const std::string command = std::string("-ss 0.5 -i \"") + TEST_VIDEO_FILE +
                              "\" -vframes 1 -q:v 5 -y \"" +
                              out_file.string() + "\"";
  FFmpegSessionHandle session = ffmpeg_kit_create_session(command.c_str());
  ASSERT_NE(session, nullptr) << command;
  ffmpeg_kit_session_execute(session);
  const int64_t rc = ffmpeg_kit_session_get_return_code(session);
  ffmpeg_kit_handle_release(session);
  ASSERT_EQ(rc, 0) << "extraction failed: " << command;

  std::error_code ec;
  const auto size = std::filesystem::file_size(out_file, ec);
  ASSERT_FALSE(ec) << "missing output " << out_file.string();
  ASSERT_GT(size, 0u) << "empty output " << out_file.string();
}

} // namespace

class ThreadJoinTest : public ::testing::Test {
protected:
  void SetUp() override {
// Ensure environment for ffplay
#ifdef _WIN32
    _putenv("SDL_VIDEODRIVER=dummy");
    _putenv("SDL_AUDIODRIVER=dummy");
#else
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
#endif
  }

  void TearDown() override {
    ffmpeg_kit_config_clear_sessions();
    ffmpeg_kit_config_enable_log_callback(nullptr, nullptr);
    ffmpeg_kit_config_enable_statistics_callback(nullptr, nullptr);
    ffmpeg_kit_config_enable_ffmpeg_session_complete_callback(nullptr, nullptr);
    ffmpeg_kit_config_enable_ffprobe_session_complete_callback(nullptr,
                                                               nullptr);
    ffmpeg_kit_config_enable_ffplay_session_complete_callback(nullptr, nullptr);
    ffmpeg_kit_config_enable_media_information_session_complete_callback(
        nullptr, nullptr);
  }
};

TEST_F(ThreadJoinTest, InternalJoinOfRunningWorkerSucceeds) {
  for (int i = 0; i < 20; ++i)
    ExpectRoundtrip(200, 0);
}

TEST_F(ThreadJoinTest, InternalJoinOfFinishedWorkerSucceeds) {
  for (int i = 0; i < 20; ++i)
    ExpectRoundtrip(0, 200);
}

TEST_F(ThreadJoinTest, RepeatedJpegExtractionJoinsCleanly) {
  const int iterations = EnvIterations("FFMPEG_KIT_JPEG_ITERATIONS", 30);
  const std::filesystem::path out_dir =
      std::filesystem::temp_directory_path() / "ffmpegkit_thread_join_test";
  std::error_code ec;
  std::filesystem::remove_all(out_dir, ec);
  std::filesystem::create_directories(out_dir, ec);
  ASSERT_FALSE(ec) << "cannot create " << out_dir.string();

  ffmpeg_kit_config_enable_log_callback(CaptureGlobalLog, nullptr);
  ASSERT_NO_FATAL_FAILURE(ExtractJpeg(out_dir / "warmup.jpg"));
  const long baseline = CurrentThreadCount();

  for (int i = 0; i < iterations; ++i) {
    ASSERT_NO_FATAL_FAILURE(
        ExtractJpeg(out_dir / ("frame_" + std::to_string(i) + ".jpg")));
  }

  // Give asynchronous log callbacks time to drain before inspecting them.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

  std::vector<std::string> offending;
  {
    std::lock_guard<std::mutex> lock(Capture().mutex);
    static const char *const kBadMarkers[] = {
        "pthread_join", "task_stop", "scheduler teardown is not synchronized",
        "quarantined"};
    for (const auto &message : Capture().messages) {
      for (const char *marker : kBadMarkers) {
        if (message.find(marker) != std::string::npos) {
          offending.push_back(message);
          break;
        }
      }
    }
  }
  ffmpeg_kit_config_enable_log_callback(nullptr, nullptr);

  std::string first_offending;
  for (size_t i = 0; i < offending.size() && i < 5; ++i)
    first_offending += "\n  " + offending[i];
  EXPECT_TRUE(offending.empty())
      << offending.size() << " join/teardown log message(s):" << first_offending;

  const long final_count = CurrentThreadCount();
  if (baseline >= 0 && final_count >= 0) {
    EXPECT_LE(final_count, baseline + 4)
        << "baseline=" << baseline << " final=" << final_count;
  }
  std::filesystem::remove_all(out_dir, ec);
}

TEST_F(ThreadJoinTest, CallbackRedirectionRestartDoesNotLeakThreads) {
  const long baseline = CurrentThreadCount();
  for (int i = 0; i < 25; ++i) {
    ffmpeg_kit_config_disable_redirection();
    ffmpeg_kit_config_enable_redirection();
  }
  const long final_count = CurrentThreadCount();
  if (baseline >= 0 && final_count >= 0) {
    EXPECT_LE(final_count, baseline + 2)
        << "baseline=" << baseline << " final=" << final_count;
  }
  ffmpeg_kit_config_enable_redirection();
}
