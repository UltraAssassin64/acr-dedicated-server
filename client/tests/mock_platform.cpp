// Stand-ins for Ubisoft's loader DLLs: if the injector works, the mock game never reaches them.
#include <cstdio>
#include <cstdlib>
extern "C" int mock_orbit_called() { std::printf("FAIL: the real ubiorbitapi_r2_loader.dll was called\n"); std::fflush(stdout); std::exit(3); }
extern "C" int mock_uplay_called() { std::printf("FAIL: the real uplay_r1_loader.dll was called\n"); std::fflush(stdout); std::exit(3); }
