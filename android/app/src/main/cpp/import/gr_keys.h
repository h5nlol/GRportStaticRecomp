/* Key material gate: the real values live in keys_private.h (git-ignored, never committed).
 * Create it with:  python android/tools/gen_keys_private.py   (reads the local Vita3K reference tree)
 * keys_example.h documents the layout with zeroed placeholders. */
#ifndef GR_KEYS_H
#define GR_KEYS_H
#if defined(__has_include)
#  if !__has_include("keys_private.h")
#    error "keys_private.h is missing: run `python android/tools/gen_keys_private.py` (see android/app/src/main/cpp/import/keys_example.h). It is intentionally not part of the repository."
#  endif
#endif
#include "keys_private.h"
#endif
