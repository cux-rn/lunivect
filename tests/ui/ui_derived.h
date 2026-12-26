/*
 * Lunivect UI tests: the same tests with classes that extend the built-in ones (RFC-0043 §5). With LNV_TEST_DERIVED in the
 * environment a test that includes this gets, for each node of a built-in class that others can extend, one of a class that
 * extends it and has a state of its own. It must not notice.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TESTS_UI_DERIVED_H
#define LNV_TESTS_UI_DERIVED_H

#include "lunivect/ui.h"

/* The class that extends `id` in `ui`; `id` itself if there is none. */
LnvWidgetClassId lnv_test_derived_class(LnvUi *ui, LnvWidgetClassId id);
LnvResult lnv_test_node_create(LnvUi *ui, LnvWidgetClassId id, LnvNode *out_node);

#define lnv_node_create lnv_test_node_create

#endif
