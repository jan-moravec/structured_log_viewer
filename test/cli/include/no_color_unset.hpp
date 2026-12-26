/**
 * @brief Keeps the NO_COLOR variable of the person who runs the tests out of a test.
 *
 * NO_COLOR overrides --color always, so a test that checks colors would fail where the variable is set. The slp process
 * that the test starts inherits the changed environment.
 */
#pragma once

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>

namespace slp::test
{

/** @brief Removes NO_COLOR from the environment, so that --color always is honored, and restores it at the end. */
class NoColorUnset
{
public:
    NoColorUnset()
    {
#ifdef _WIN32
        char *value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, "NO_COLOR") == 0 && value != nullptr)
        {
            mSaved = value;
            // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): `_dupenv_s` allocates with `malloc`.
            std::free(value);
        }
#else
        // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
        if (const char *value = std::getenv("NO_COLOR"); value != nullptr)
        {
            mSaved = value;
        }
#endif
        Set(nullptr);
    }

    ~NoColorUnset()
    {
        Set(mSaved ? mSaved->c_str() : nullptr);
    }

    NoColorUnset(const NoColorUnset &) = delete;
    NoColorUnset &operator=(const NoColorUnset &) = delete;
    NoColorUnset(NoColorUnset &&) = delete;
    NoColorUnset &operator=(NoColorUnset &&) = delete;

private:
    static void Set(const char *value)
    {
#ifdef _WIN32
        // An empty value removes the variable from the process environment.
        (void)_putenv_s("NO_COLOR", value != nullptr ? value : "");
#else
        if (value != nullptr)
        {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
            (void)setenv("NO_COLOR", value, 1);
        }
        else
        {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
            (void)unsetenv("NO_COLOR");
        }
#endif
    }

    std::optional<std::string> mSaved;
};

} // namespace slp::test
