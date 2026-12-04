#include "common/profiler.h"

#include "common/emulatorConfig.h"

#include <cstdio>

#ifdef TRACY_ENABLE
#include <common/TracyProtocol.hpp>
#include <common/TracyVersion.hpp>
#include <tracy/Tracy.hpp>
#endif

namespace Profiler {

void SetThreadName(const char* name) {
#ifdef TRACY_ENABLE
	if (tracy::ProfilerAvailable() && name != nullptr) {
		tracy::SetThreadName(name);
	}
#else
	(void)name;
#endif
}

void Initialize() {
#ifdef TRACY_ENABLE
	if (Config::ProfilerEnabled() && !tracy::ProfilerAvailable()) {
		tracy::StartupProfiler();
		TracySetProgramName("KytyPS5");
#if defined(KYTY_PLATFORM_UWP)
		// (The viewer runs on another device: a PC connecting to the console.)
		::printf("Tracy profiler enabled: client %d.%d.%d, protocol %u, "
		         "broadcast %u, connect the viewer to this device's address, port 8086\n",
#else
		::printf("Tracy profiler enabled: client %d.%d.%d, protocol %u, "
		         "broadcast %u, connect to 127.0.0.1:8086\n",
#endif
		         tracy::Version::Major, tracy::Version::Minor, tracy::Version::Patch,
		         tracy::ProtocolVersion, tracy::BroadcastVersion);
	}
#else
	if (Config::ProfilerEnabled()) {
		::printf("Tracy profiler: not in this build (KYTY_PROFILER is off)\n");
	}
#endif
}

void Shutdown() {
#ifdef TRACY_ENABLE
	if (tracy::ProfilerAvailable()) {
		tracy::ShutdownProfiler();
	}
#endif
}

} // namespace Profiler
