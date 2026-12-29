/*
 * Lunivect - umbrella header. Includes every module enabled in this build.
 * SPDX-License-Identifier: MIT
 *
 * Status: Core, GPU, Platform, Image and App exist so far (see docs/status/feature-matrix.md).
 * Module headers are included when the module's CMake target is linked (it defines LNV_HAS_<MODULE>).
 */
#ifndef LUNIVECT_H
#define LUNIVECT_H

#include "lunivect/core.h"
#if defined(LNV_HAS_GPU)
#  include "lunivect/gpu.h"
#endif
#if defined(LNV_HAS_RENDER2D)
#  include "lunivect/render2d.h"
#  include "lunivect/drawing.h"
#  include "lunivect/render2d_effects.h"
#  include "lunivect/render2d_particles.h"
#endif
#if defined(LNV_HAS_PLATFORM)
#  include "lunivect/platform.h"
#endif
#if defined(LNV_HAS_IMAGE)
#  include "lunivect/image.h"
#endif
#if defined(LNV_HAS_APP)
#  include "lunivect/app.h"
#endif
#if defined(LNV_HAS_TEXT)
#  include "lunivect/text.h"
#endif
#if defined(LNV_HAS_ANIMATION)
#  include "lunivect/animation.h"
#endif
#if defined(LNV_HAS_RENDER2D) && defined(LNV_HAS_TEXT)
#  include "lunivect/render2d_text.h"
#endif
#if defined(LNV_HAS_UI)
#  include "lunivect/ui.h"
#  include "lunivect/ui_machine.h"
#  include "lunivect/ui_pro.h"
#endif
#if defined(LNV_HAS_INSPECT)
#  include "lunivect/inspect.h"
#endif
#if defined(LNV_HAS_LAYOUT)
#  include "lunivect/layout.h"
#endif
#if defined(LNV_HAS_AUDIO)
#  include "lunivect/audio.h"
#endif
#if defined(LNV_HAS_MEDIA)
#  include "lunivect/media.h"
#endif
#if defined(LNV_HAS_GAME2D)
#  include "lunivect/game2d.h"
#endif
#if defined(LNV_HAS_RENDER3D)
#  include "lunivect/render3d.h"
#endif
#if defined(LNV_HAS_SCENE3D)
#  include "lunivect/scene3d.h"
#endif
#if defined(LNV_HAS_MODEL_IMPORT)
#  include "lunivect/ext/model_import.h"
#endif
#if defined(LNV_HAS_SVG)
#  include "lunivect/ext/svg.h"
#endif
#if defined(LNV_HAS_VIEWPORT3D)
#  include "lunivect/ext/viewport3d.h"
#endif

#endif /* LUNIVECT_H */
