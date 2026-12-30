/*
 * Instead of the pages: how long frames take on this device (benchmarks/app). The results are lines of the report, the file
 * lunivect-bench.txt next to it, and lines on the standard output.
 * SPDX-License-Identifier: MIT
 */
#ifndef DEVICE_TEST_MEASURE_H
#define DEVICE_TEST_MEASURE_H

#include "lunivect/app.h"

#include "report.h"

#define DT_MEASURE_FILE_NAME "lunivect-bench.txt"

/* `arguments`: see bs_read (bench_arguments.h). The window has a UI, and nothing in it. The application is told to quit when all is done. */
LnvResult dt_measure_begin(LnvContext *ctx, LnvApp *app, LnvWindow *win, DtReport *report, const char *folder, const char *arguments);
/* After the window is gone. Whether everything went well. */
bool dt_measure_end(void);

#endif /* DEVICE_TEST_MEASURE_H */
