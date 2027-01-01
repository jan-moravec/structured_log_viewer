/**
 * @brief The parse and open errors of a tab, as a list that a view can show.
 *
 * Errors arrive in batches, and each batch has a heading. The model keeps at most MAX_ERRORS errors. It drops the
 * oldest ones and counts them in a last row. LogSession owns one model for each tab, and ParseErrorsDock shows the
 * model of the selected tab.
 */
#pragma once

#include <loglib/core/row_batch.hpp>

#include <QAbstractListModel>
#include <QString>

#include <deque>
#include <vector>

namespace logapp
{

class ParseErrorModel : public QAbstractListModel
{
    Q_OBJECT

public:
    /** @brief Number of errors that are kept. Older ones are dropped and only counted. */
    static constexpr int MAX_ERRORS = 1000;

    /** @brief What a view needs to know about a row besides its text. */
    // NOLINTNEXTLINE(cppcoreguidelines-use-enum-class): Qt takes a role as an int.
    enum Role
    {
        /** @brief First line of an error, counted from 1. Zero if the error is about no line. */
        FirstLineRole = Qt::UserRole + 1,
        /** @brief Last line of an error. */
        LastLineRole,
        /** @brief Path of the source that the lines belong to. Empty if there is no single one. */
        SourceRole,
    };

    explicit ParseErrorModel(QObject *parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex &parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    /** @brief Only errors can be selected, not the headings and not the count of dropped errors. */
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex &index) const override;

    /**
     * @brief Adds errors under a heading. No errors add nothing.
     * @param source Path of the source the lines of the errors belong to, as LineSource reports it. Leave it empty if
     * there is no single one, and a jump to a line searches every source.
     */
    void Append(const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source = {});

    /** @brief Removes all errors. The next ones do not count as the first. */
    void Clear();

    /** @brief Removes all errors and starts over, for another source. */
    void Reset();

    [[nodiscard]] int ErrorCount() const noexcept
    {
        return mErrorCount;
    }

    [[nodiscard]] int DroppedCount() const noexcept
    {
        return mDroppedCount;
    }

    /**
     * @brief Returns some errors as text to copy, in the order of the list.
     *
     * The heading of each group comes first, and the count of dropped errors comes last. The result is empty if none of
     * the rows is an error.
     */
    [[nodiscard]] QString TextOf(const QModelIndexList &rows) const;

signals:
    /** @brief Emitted before errors are added, while the list is still as it was. */
    void aboutToAppend();

    /** @brief Emitted when errors were added and the list is complete again. */
    void appended();

    /** @brief Emitted when the number of kept or of dropped errors changed. */
    void countsChanged(int errorCount, int droppedCount);

    /** @brief Emitted for the first errors since the model was created or reset. */
    void firstBatchArrived();

private:
    /** @brief A heading or an error. */
    struct Row
    {
        QString text;
        QString source;
        quint64 firstLine = 0;
        quint64 lastLine = 0;
        bool isError = false;
    };

    /** @brief Removes the oldest errors beyond the limit, and the headings that lose all of theirs. */
    int DropOldest();

    void RemoveRange(int first, int last);

    /** @brief Adds to the count of dropped errors, and shows it in the last row. */
    void CountDropped(int count);

    std::deque<Row> mRows;
    int mErrorCount = 0;
    int mDroppedCount = 0;
    bool mHasSeenFirstBatch = false;
};

} // namespace logapp
