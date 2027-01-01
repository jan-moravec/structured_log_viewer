#include "tabs/tab_notices.hpp"

#include <utility>

namespace logapp
{

void TabNotices::AddStatus(SessionInstanceId tab, const QString &message, int timeoutMs)
{
    TabNotice &notice = mNotices[tab];
    notice.statusMessage = message;
    notice.statusTimeoutMs = timeoutMs;
    emit changed(tab);
}

void TabNotices::AddFailure(SessionInstanceId tab, const QString &title, const QString &message)
{
    TabNotice &notice = mNotices[tab];
    notice.failureTitle = title;
    notice.failureMessage = message;
    emit changed(tab);
}

void TabNotices::OfferParseErrors(SessionInstanceId tab)
{
    mNotices[tab].offerParseErrors = true;
    emit changed(tab);
}

TabNotice TabNotices::Of(SessionInstanceId tab) const
{
    const auto found = mNotices.find(tab);
    return found != mNotices.end() ? found->second : TabNotice{};
}

TabNotice TabNotices::Take(SessionInstanceId tab)
{
    const auto node = mNotices.extract(tab);
    if (node.empty())
    {
        return {};
    }
    emit changed(tab);
    return std::move(node.mapped());
}

} // namespace logapp
