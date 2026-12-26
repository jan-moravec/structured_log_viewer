#include <loglib/core/internal/c_locale_strtod.hpp>
#include <loglib/parse/internal/classify_bare_scalar.hpp>
#include <loglib/query/internal/query_lexer.hpp>

#include <catch2/catch_all.hpp>

#include <clocale>
#include <string>

using namespace loglib::internal;

namespace
{

// NOLINTBEGIN(concurrency-mt-unsafe): the test case has no other threads.
/** Switches the numbers of the process to a locale with a decimal comma, and restores the locale at the end. */
class ScopedCommaLocale
{
public:
    ScopedCommaLocale()
        : mPrevious(std::setlocale(LC_NUMERIC, nullptr))
    {
        for (const char *name : {"de_DE.UTF-8", "cs_CZ.UTF-8", "fr_FR.UTF-8", "de-DE"})
        {
            if (std::setlocale(LC_NUMERIC, name) != nullptr && *std::localeconv()->decimal_point == ',')
            {
                mActive = true;
                return;
            }
        }
    }

    ~ScopedCommaLocale()
    {
        static_cast<void>(std::setlocale(LC_NUMERIC, mPrevious.c_str()));
    }

    ScopedCommaLocale(const ScopedCommaLocale &) = delete;
    ScopedCommaLocale &operator=(const ScopedCommaLocale &) = delete;
    ScopedCommaLocale(ScopedCommaLocale &&) = delete;
    ScopedCommaLocale &operator=(ScopedCommaLocale &&) = delete;

    [[nodiscard]] bool Active() const
    {
        return mActive;
    }

private:
    std::string mPrevious;
    bool mActive = false;
};
// NOLINTEND(concurrency-mt-unsafe)

} // namespace

TEST_CASE("Decimals are read with a dot under a locale with a decimal comma", "[c_locale_strtod]")
{
    const ScopedCommaLocale locale;
    if (!locale.Active())
    {
        SKIP("No locale with a decimal comma is installed");
    }

    char *end = nullptr;
    const std::string text = "0.5";
    CHECK(CLocaleStrtod(text.c_str(), &end) == 0.5);
    CHECK(end == text.c_str() + text.size());

    // The bound of an advanced filter.
    CHECK(query::ParseDouble("0.5") == 0.5);
    CHECK(query::ParseDouble("-2.5e3") == -2500.0);
    CHECK_FALSE(query::ParseDouble("0,5").has_value());

    // A bare value in a logfmt, CSV or regex log.
    double value = 0.0;
    CHECK(TryParseFiniteDouble("0.5", value));
    CHECK(value == 0.5);
    CHECK_FALSE(TryParseFiniteDouble("0,5", value));
}
