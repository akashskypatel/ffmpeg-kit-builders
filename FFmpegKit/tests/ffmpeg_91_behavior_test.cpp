#include "ffmpegkit_wrapper.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#ifndef FFMPEG_KIT_TEST_DIR
#define FFMPEG_KIT_TEST_DIR "."
#endif
#define TEST_VIDEO_FILE FFMPEG_KIT_TEST_DIR "/dummy_video.mp4"

// Behaviour of FFmpeg 9.1 through the ffmpeg_kit_execute API that the
// FFmpegKit options depend on.

namespace {

std::filesystem::path test_dir() {
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "ffmpegkit_ffmpeg91_behavior";
  std::filesystem::create_directories(dir);
  return dir;
}

long run_ffmpeg(const std::string &arguments) {
  std::string command = "-nostdin -hide_banner -loglevel error " + arguments;
  FFmpegSessionHandle session = ffmpeg_kit_execute(command.c_str());
  long return_code = ffmpeg_kit_session_get_return_code(session);
  ffmpeg_kit_handle_release(session);
  return return_code;
}

std::string read_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream content;
  content << in.rdbuf();
  return content.str();
}

} // namespace

TEST(FFmpeg91BehaviorTest, ExistingOutputNeedsOverwriteFlag) {
  std::filesystem::path output = test_dir() / "existing.mp4";
  {
    std::ofstream(output) << "keep";
  }

  long refused = run_ffmpeg("-i \"" TEST_VIDEO_FILE "\" -t 0.2 \"" +
                            output.string() + "\"");
  EXPECT_NE(refused, 0);
  EXPECT_EQ(read_file(output), "keep");

  long overwritten = run_ffmpeg("-y -i \"" TEST_VIDEO_FILE "\" -t 0.2 \"" +
                                output.string() + "\"");
  EXPECT_EQ(overwritten, 0);
  EXPECT_NE(read_file(output), "keep");
  std::filesystem::remove(output);
}

TEST(FFmpeg91BehaviorTest, ThreadQueueSizeIsOutputOnly) {
  std::filesystem::path output = test_dir() / "thread_queue.mp4";

  long on_input = run_ffmpeg("-y -thread_queue_size 8 -i \"" TEST_VIDEO_FILE
                             "\" -t 0.2 \"" + output.string() + "\"");
  EXPECT_NE(on_input, 0);

  long on_output = run_ffmpeg("-y -i \"" TEST_VIDEO_FILE
                              "\" -thread_queue_size 8 -t 0.2 \"" +
                              output.string() + "\"");
  EXPECT_EQ(on_output, 0);
  std::filesystem::remove(output);
}

TEST(FFmpeg91BehaviorTest, ReinitOptsEncodesAcrossResolutionChange) {
  std::filesystem::path dir = test_dir();
  std::filesystem::path large = dir / "large.mp4";
  std::filesystem::path small = dir / "small.mp4";
  std::filesystem::path list = dir / "sizes.txt";
  std::filesystem::path output = dir / "reinit.mp4";

  ASSERT_EQ(run_ffmpeg("-y -f lavfi -i testsrc=size=320x240:rate=10:duration=1 "
                       "-c:v mpeg4 \"" +
                       large.string() + "\""),
            0);
  ASSERT_EQ(run_ffmpeg("-y -f lavfi -i testsrc=size=160x120:rate=10:duration=1 "
                       "-c:v mpeg4 \"" +
                       small.string() + "\""),
            0);
  {
    std::ofstream(list) << "file '" << large.string() << "'\nfile '"
                        << small.string() << "'\n";
  }

  EXPECT_EQ(run_ffmpeg("-y -f concat -safe 0 -i \"" + list.string() +
                       "\" -c:v mpeg4 -reinit_opts \"pts=10|g=5\" \"" +
                       output.string() + "\""),
            0);
  std::filesystem::remove(large);
  std::filesystem::remove(small);
  std::filesystem::remove(list);
  std::filesystem::remove(output);
}

#ifndef _WIN32
#include <unistd.h>

// Without -y/-n the library must refuse an existing output. It must not read
// the host's stdin: stdin holds "y\n", which an interactive prompt would accept.
TEST(FFmpeg91BehaviorTest, ExistingOutputNeverPrompts) {
  std::filesystem::path output = test_dir() / "never_prompt.mp4";
  {
    std::ofstream(output) << "keep";
  }

  int fds[2];
  ASSERT_EQ(pipe(fds), 0);
  ASSERT_EQ(write(fds[1], "y\n", 2), 2);
  close(fds[1]);
  int saved_stdin = dup(STDIN_FILENO);
  ASSERT_GE(saved_stdin, 0);
  ASSERT_GE(dup2(fds[0], STDIN_FILENO), 0);
  close(fds[0]);

  // No -nostdin here: interaction stays enabled so a prompt would be reachable.
  std::string command = "-hide_banner -loglevel error -i \"" TEST_VIDEO_FILE
                        "\" -t 0.2 \"" + output.string() + "\"";
  FFmpegSessionHandle session = ffmpeg_kit_execute(command.c_str());
  long return_code = ffmpeg_kit_session_get_return_code(session);
  ffmpeg_kit_handle_release(session);

  dup2(saved_stdin, STDIN_FILENO);
  close(saved_stdin);

  EXPECT_NE(return_code, 0);
  EXPECT_EQ(read_file(output), "keep");
  std::filesystem::remove(output);
}
#endif
