#include <gtest/gtest.h>
#include "ffmpegkit_wrapper.h"

extern "C" {
const char *__tsan_default_suppressions() {
    return "race:SDL_RunThread\n";
}

const char *__lsan_default_suppressions() {
    return "leak:SDL_DBus_Init\n"
           "leak:SDL_Init\n"
           "leak:SDL_InitSubSystem\n"
           "leak:libX11\n"
           "leak:libLLVM\n"
           "leak:libGL\n"
           "leak:libglapi\n"
           "leak:libGLX_mesa\n"
           "leak:<unknown module>\n";
}
}

namespace {
// Several suites end with callback redirection disabled. Test registration
// order is platform dependent (MinGW runs static constructors in reverse), so
// restore the library default before every test.
class RestoreRedirectionListener : public ::testing::EmptyTestEventListener {
    void OnTestStart(const ::testing::TestInfo &) override {
        ffmpeg_kit_config_enable_redirection();
    }
};
} // namespace

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::UnitTest::GetInstance()->listeners().Append(
        new RestoreRedirectionListener);
    return RUN_ALL_TESTS();
}
