#include <loglib_test/time_zones.hpp>

#include <loglib/support/tzdata_search.hpp>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace loglib_test
{

std::filesystem::path FindTestTzdata()
{
    std::vector<std::filesystem::path> searched;
    const loglib::TzdataSearchRoots roots{.startDirectory = std::filesystem::current_path()};
    if (auto found = loglib::FindTzdataDirectory(roots, searched); !found.empty())
    {
        return found;
    }

    throw std::runtime_error(
        "FindTestTzdata(): no `tzdata` directory found along the "
        "ancestor chain of the current working directory (" +
        std::filesystem::current_path().string() +
        "). Run the binary via `ctest --preset local` or invoke it from a "
        "directory whose ancestor chain contains the staged `tzdata/` "
        "(typically `build/<preset>/bin/<config>/`)."
    );
}

const loglib::TimeZoneContext &TestTimeZone()
{
    static const loglib::TimeZoneContext ZONE = loglib::TimeZoneContext::Load(FindTestTzdata());
    return ZONE;
}

void InitializeTimezoneData()
{
    static_cast<void>(TestTimeZone());
}

} // namespace loglib_test
