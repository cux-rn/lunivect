/*
 * Lunivect Core - where Java is, on Android (RFC-0025 §8.5.2).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_CORE_ANDROID_H
#define LUNIVECT_CORE_ANDROID_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

/**
 * Tell Lunivect where Java is. A program that starts with lnv_android_main does not need this: its platform does it.
 *
 * One that uses only Lunivect::Audio, for example from a native library of its own Activity, calls it once before it opens an output. Then the
 * sound asks the system for the audio focus and stops for a call and when the headphones are pulled out. Without it the sound plays all the
 * same, over whatever else is playing. The class org.lunivect.audio.LnvAudioFocus has to be in the program; the AAR brings it along.
 *
 * `java_vm` is the `JavaVM *`, `context` a `jobject` that is any `android.content.Context`, of which the application's is kept. Calling it again
 * changes nothing.
 * @thread any-thread
 * @ownership Borrows both during the call.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO if Java does not answer, or LNV_ERR_UNSUPPORTED on other systems.
 * @stability experimental
 */
LNV_API LnvResult lnv_android_set_java(void *java_vm, void *context);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_ANDROID_H */
