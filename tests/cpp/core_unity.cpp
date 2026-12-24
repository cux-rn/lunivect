// Compiles every Core source file as C++17 in a single translation unit.
// Guards two requirements at once (docs/architecture/05-context-and-embedding.md §5.1):
//   1. Lunivect's own C17 code must also be valid C++17;
//   2. file-local (static) names must be unique across files, as the amalgamated
//      distribution concatenates all sources.
// SPDX-License-Identifier: MIT
#include "../../src/core/base.c"
#include "../../src/core/alloc.c"
#include "../../src/core/memory.c"
#include "../../src/core/containers.c"
#include "../../src/core/text.c"
#include "../../src/core/text_natural.c"
#include "../../src/core/file_path.c"
#include "../../src/core/os_path.c"
#include "../../src/core/files.c"
#include "../../src/core/files_ops.c"
#include "../../src/core/files_save.c"
#include "../../src/core/json_read.c"
#include "../../src/core/json_write.c"
#include "../../src/core/math.c"
#include "../../src/core/shape_params.c"
#include "../../src/core/color_ops.c"
#include "../../src/core/path.c"
#include "../../src/core/log.c"
#include "../../src/core/thread.c"
#include "../../src/core/job.c"
#include "../../src/core/time.c"
#include "../../src/core/fs.c"
#include "../../src/core/pak.c"
#include "../../src/core/native.c"
#include "../../src/core/event.c"
#include "../../src/core/context.c"
#include "../../src/core/undo.c"
#include "../../src/core/settings.c"
