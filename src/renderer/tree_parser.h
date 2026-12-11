#pragma once

#include "view_node.h"

#ifdef __cplusplus
extern "C" {
#endif

// Parse a JSON view tree string into a view_node tree.
// The JSON format expected from Phoenix core:
// {
//   "kind": "view",
//   "key": "root",
//   "props": { "background": 4281545523, "padding": [8,8,8,8] },
//   "children": [ ... ]
// }
//
// Returns the root node, or NULL on parse error.
// Caller owns the returned tree and must call view_node_destroy_tree().
view_node_t *tree_parse(const char *json, int len);

// Diff two trees and produce a minimal set of changes.
// For day-1, we just do a full replace — real diffing is a later optimization.
// Returns 1 if trees differ, 0 if identical.
int tree_diff(view_node_t *old_tree, view_node_t *new_tree);

#ifdef __cplusplus
}
#endif
