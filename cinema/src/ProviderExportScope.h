#pragma once
#include "Control/PoseLibrary.h"
namespace Cinema::Control {
    // Internal staged command only; normalize to Export before any file policy,
    // persistence or native disk call. No ABI or on-disk format change.
    inline constexpr PoseFileAction ExportActiveProviderRole = static_cast<PoseFileAction>(0x80);
    // F4: not a write. The Export dialog asks which actors an export would hold; the answer is ExportPresets::sources.
    inline constexpr PoseFileAction ListExportRoles = static_cast<PoseFileAction>(0x81);
}
