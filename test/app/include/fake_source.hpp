/**
 * @brief Changes the source of a session by hand, for tests that have no loader do it.
 *
 * Some tests feed the model of a session with rows of their own, or check how one state is shown. In the program only
 * SessionLoader changes a SessionSource, so the others get it as a constant.
 */
#pragma once

#include "session/log_session.hpp"
#include "session/session_source.hpp"

using namespace logapp;

namespace apptest_support
{

/** @brief The source of a session, so that a test can change it as the loader would. */
[[nodiscard]] inline SessionSource &FakeSource(const LogSession &session)
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the loader owns it as a non-constant object.
    return const_cast<SessionSource &>(session.Source());
}

} // namespace apptest_support
