#pragma once

#define INSANELUAU_VERSION_MAJOR 1
#define INSANELUAU_VERSION_MINOR 0
#define INSANELUAU_VERSION_PATCH 0
#define INSANELUAU_VERSION_STRING "1.0.0"

namespace insaneluau {

inline int versionMajor() noexcept { return INSANELUAU_VERSION_MAJOR; }
inline int versionMinor() noexcept { return INSANELUAU_VERSION_MINOR; }
inline int versionPatch() noexcept { return INSANELUAU_VERSION_PATCH; }
inline const char* versionString() noexcept { return INSANELUAU_VERSION_STRING; }

} // namespace insaneluau
