/* The native half of ImeProbe.java: the test of typing on a real device (tools/android/ime_probe.py). Nothing of it runs in the ordinary
 * example. */
#ifndef LNV_EXAMPLE_IME_PROBE_H
#define LNV_EXAMPLE_IME_PROBE_H

#include "lunivect/app.h"
#include "lunivect/ui.h"

/* After the interface is built: `field` and `area` are the example's own; a password and a field for ten characters are added to `column`. */
void ime_probe_controls(LnvUi *ui, LnvNode column, LnvNode field, LnvNode area);
/* The mode without an interface: what the window hears, and once a frame. */
void ime_probe_event(const LnvEvent *event);
void ime_probe_frame(LnvWindow *window);

#endif
