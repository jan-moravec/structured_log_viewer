#include "session/log_session_presentation.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

void SessionParseErrorLog::Append(SessionParseErrorBatch batch)
{
    batches.push_back(std::move(batch));

    std::size_t total = 0;
    for (const SessionParseErrorBatch &stored : batches)
    {
        total += stored.errors.size();
    }
    std::size_t excess = total > std::size_t{MAX_ERRORS} ? total - std::size_t{MAX_ERRORS} : 0;
    droppedCount += static_cast<int>(excess);
    // A batch that lost all its errors goes too, so its heading does not stay behind alone.
    while (!batches.empty() && (excess > 0 || batches.front().errors.empty()))
    {
        std::vector<loglib::ParseError> &oldest = batches.front().errors;
        const std::size_t count = std::min(excess, oldest.size());
        oldest.erase(oldest.begin(), oldest.begin() + static_cast<std::ptrdiff_t>(count));
        excess -= count;
        if (oldest.empty())
        {
            batches.erase(batches.begin());
        }
    }
}
