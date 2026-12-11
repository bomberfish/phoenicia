#pragma once

#include "view_node.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Property name classification — which wire type a prop name maps to.
 * Used by the JSON parser to know how to decode a value. */
prop_type_t prop_classify(const char *prop_name);

/* Convenience: is this property name a known float/rect/color/int/bool? */
int prop_is_float(const char *name);
int prop_is_rect(const char *name);
int prop_is_color(const char *name);
int prop_is_int(const char *name);
int prop_is_bool(const char *name);

#ifdef __cplusplus
}
#endif
