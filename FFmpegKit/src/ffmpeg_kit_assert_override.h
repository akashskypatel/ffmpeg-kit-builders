/*
 * Copyright (c) 2025 Akash Patel
 *
 * This file is part of FFmpegKit.
 *
 * FFmpegKit is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * FFmpegKit is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with FFmpegKit.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef FFMPEG_KIT_ASSERT_OVERRIDE_H
#define FFMPEG_KIT_ASSERT_OVERRIDE_H

#include <setjmp.h>
#include "ffmpeg_tls.h"


#ifdef __cplusplus
extern "C" {
#endif

#include "libavutil/avassert.h"

#ifdef __cplusplus
}
#endif


#undef av_assert0
#define av_assert0(cond) do {                                        \
    if (!(cond)) {                                                   \
        ffmpeg_kit_assert_log(#cond, __FILE__, __LINE__);            \
        ffmpeg_kit_assert_triggered = 1;                             \
        if (ffmpeg_kit_assert_jmp_ptr)                               \
            longjmp(*ffmpeg_kit_assert_jmp_ptr, 1);                  \
    }                                                                \
} while (0)

/* avassert.h defines av_unreachable() as abort() or __builtin_unreachable();
 * route it through the overridden av_assert0 instead. */
#undef av_unreachable
#define av_unreachable(msg) av_assert0(0 && (msg))

#ifdef __cplusplus
extern "C" {
#endif
extern FFMPEG_THREAD_LOCAL jmp_buf *ffmpeg_kit_assert_jmp_ptr;
extern FFMPEG_THREAD_LOCAL int      ffmpeg_kit_assert_triggered;
void ffmpeg_kit_assert_log(const char *cond, const char *file, int line);

#ifdef FFMPEG_KIT_TEST_HOOKS
/* Test-only: returns 1 once for the first worker thread that asks for target. */
#define FFMPEG_KIT_TEST_WORKER_SCHED  1
#define FFMPEG_KIT_TEST_WORKER_FFPLAY 2
int ffmpeg_kit_test_worker_assert_take(int target);
#endif

#ifdef __cplusplus
}
#endif

#endif /* FFMPEG_KIT_ASSERT_OVERRIDE_H */