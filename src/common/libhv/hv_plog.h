#pragma once

// libhv's hlog.h defines LOGD/LOGI/LOGW/LOGE/LOGF as hlogd()-style function-like macros,
// and plog/Log.h defines the same six names for its stream style. Both headers end up in
// the same translation unit wherever libhv and plog are both used, and whichever lands
// second redefines the first.
//
// Only the PLOG* forms are used in this project, so the winner does not matter — but the
// redefinition warns (C4005) under /W4, and the order was previously fixed per file with a
// local pragma. Including this instead makes the order and the suppression one thing, in
// one place.
//
// hv first, so the macro set ends up being plog's, matching what the per-file pragmas did.

#pragma warning(push)
#pragma warning(disable : 4005)

#include <hv/hlog.h>
#include <plog/Log.h>

#pragma warning(pop)