/**
 * @brief The panels around the table of a window, and the actions that show and hide them.
 *
 * WindowDocks creates the parse errors, the record details, the anchors and the histogram, and connects them to the
 * table of the selected tab. All tabs share the docks. A dock stores what belongs to a tab in the session of that tab
 * when another one is selected.
 *
 * A panel that the user opens gets the focus, and a panel that is closed gives it back to the table.
 */
#pragma once

#include <loglib/core/row_batch.hpp>

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <vector>

class AnchorsDock;
class AppSettings;
class FilterController;
class HistogramDock;
class LogSession;
class LogSessionView;
class ParseErrorsDock;
class QAction;
class QDockWidget;
class QEvent;
class QKeySequence;
class QMainWindow;
class QMenu;
class QModelIndex;
class RecordDetailDock;
class RecordDetails;
class RememberedState;
class ThemeControl;

/** @brief The docks of a window and their actions. */
class WindowDocks : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the docks, all of them hidden. The histogram sets a time filter through filters. */
    WindowDocks(
        QAction *showRecordDetails,
        FilterController *filters,
        AppSettings &settings,
        RememberedState &remembered,
        const ThemeControl &theme,
        QMainWindow *window
    );

    /** @brief Shows a tab in all docks until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Puts docks that share a side into tabs, for a window without a saved arrangement. */
    void ArrangeByDefault();

    /**
     * @brief Keeps the widths of a layout that was just restored.
     *
     * Without it, the first panel that opens at the left or right side gets a quarter of the window. A side at which no
     * panel was open yet still gets that.
     */
    void KeepRestoredWidths();

    /** @brief Adds the actions that show and hide the docks and the overview rail. */
    void AppendToggles(QMenu *menu) const;

    /** @brief Adds errors to the list of a session. If its tab is not selected, they are shown when it is. */
    void ShowParseErrors(
        LogSession *session, const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source
    );

    /** @brief Clears the errors of a session, because it gets a new source. */
    void ForgetParseErrors(const LogSession *session);

    /** @brief Shows the fields of a row in the Record Details panel. The row is a position in the table. */
    void ShowRecordDetails(const QModelIndex &row);

    /** @brief Shows the parse errors and brings them to the front, because the user asked for them. */
    void RevealParseErrors();

    /**
     * @brief Shows that there are parse errors, without covering the histogram.
     *
     * If the histogram is shown and shares its place with the errors, only their tab appears. Otherwise the panel comes
     * to the front.
     */
    void OfferParseErrors();

    /** @brief All docks, in the order of the View menu. */
    [[nodiscard]] QList<QDockWidget *> Panels() const;

    /** @brief Gives the focus to the table before a dock that has it closes. */
    bool eventFilter(QObject *watched, QEvent *event) override;

    [[nodiscard]] ParseErrorsDock *ParseErrors() const noexcept
    {
        return mParseErrors;
    }

    [[nodiscard]] AnchorsDock *Anchors() const noexcept
    {
        return mAnchors;
    }

    [[nodiscard]] QAction *ToggleAnchors() const noexcept
    {
        return mToggleAnchors;
    }

    [[nodiscard]] QAction *ToggleHistogram() const noexcept
    {
        return mToggleHistogram;
    }

    [[nodiscard]] QAction *ToggleOverviewRail() const noexcept
    {
        return mToggleOverviewRail;
    }

private:
    void CreateParseErrors();

    /** @brief Sets the width of the side at which a dock has just opened, if no width was chosen for it yet. */
    void ChooseWidth(QDockWidget *dock);

    /** @brief Returns the side of a dock that has a width, or no area for a dock at the bottom, top or outside. */
    [[nodiscard]] Qt::DockWidgetArea SideOf(QDockWidget *dock) const;
    void CreateRecordDetails(FilterController *filters);
    void CreateAnchors();
    void CreateHistogram(FilterController *filters, AppSettings &settings);
    void CreateOverviewRailToggle(AppSettings &settings);

    /** @brief Selects a row in the table, given by its position in the model. */
    void SelectRow(int sourceRow);

    /** @brief Creates an action for a dock or the rail, and adds it to the window so that its shortcut works. */
    QAction *CreateToggle(const QString &text, const QString &objectName, const QKeySequence &shortcut);

    /**
     * @brief Makes an action show and hide a dock, and keeps its check mark right when the user closes the dock.
     *
     * A dock that is behind another one in a tab counts as shown.
     *
     * @param closed Signal of the dock for when it is closed, and not only covered.
     */
    template <class Dock> void Connect(Dock *dock, QAction *toggle, void (Dock::*closed)());

    QMainWindow *mWindow;
    RememberedState &mRemembered;
    const ThemeControl *mTheme;

    /** @brief The sides of the window that have the width of the user, or got one for the first time. */
    Qt::DockWidgetAreas mSidesWithWidth;

    ParseErrorsDock *mParseErrors = nullptr;
    RecordDetailDock *mRecordDetails = nullptr;
    AnchorsDock *mAnchors = nullptr;
    HistogramDock *mHistogram = nullptr;
    RecordDetails *mDetails = nullptr;

    QAction *mToggleParseErrors = nullptr;
    QAction *mToggleRecordDetails;
    QAction *mToggleAnchors = nullptr;
    QAction *mToggleHistogram = nullptr;
    QAction *mToggleOverviewRail = nullptr;

    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
};
