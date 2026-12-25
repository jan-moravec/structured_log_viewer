#include "loglib/core/internal/c_locale_strtod.hpp"

#include <clocale>
#include <cstdlib>

#ifdef __APPLE__
#include <xlocale.h>
#endif

namespace loglib::internal
{

double CLocaleStrtod(const char *text, char **end)
{
    // The locale object is made once and lives until the program ends, so any thread may use it at any time.
#ifdef _WIN32
    static const _locale_t C_LOCALE = _create_locale(LC_ALL, "C");
    return C_LOCALE != nullptr ? _strtod_l(text, end, C_LOCALE) : std::strtod(text, end);
#else
    static const locale_t C_LOCALE = newlocale(LC_ALL_MASK, "C", nullptr);
    return C_LOCALE != nullptr ? strtod_l(text, end, C_LOCALE) : std::strtod(text, end);
#endif
}

} // namespace loglib::internal
