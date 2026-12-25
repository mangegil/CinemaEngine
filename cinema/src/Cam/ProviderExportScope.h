#pragma once
#include "Control/PoseLibrary.h"
namespace Cinema::Control {
    // Internal staged command only; normalize to Export before any file policy,
    // persistence or native disk call. No ABI or on-disk format change.
    inline constexpr PoseFileAction ExportActiveProviderRole = static_cast<PoseFileAction>(0x80);
}
