#include "docks/session_bind_context.hpp"

#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QAbstractItemView>
#include <QItemSelectionModel>

namespace logapp
{

SessionBindContext SessionBindContext::FromSessionAndView(LogSession *session, LogSessionView *view)
{
    // A session without its view, or the other way around, binds nothing.
    if (session == nullptr || view == nullptr)
    {
        return SessionBindContext::MakeUnbound();
    }

    SessionBindContext context;
    context.session = session;
    context.model = session->Model();
    context.rowOrderProxy = session->RowOrderProxy();
    context.filterProxy = session->FilterProxy();
    context.anchors = session->Anchors();
    context.highlights = session->Highlights();

    context.view = view;
    // The table may already be unavailable during teardown.
    if (auto *table = view->TableView(); table != nullptr)
    {
        context.selection = table->selectionModel();
    }

    return context;
}

} // namespace logapp
