/**
 * @brief The window in which the user edits the highlight rules.
 *
 * It shows the list of rules and the selected one, and reports every change at once. ConditionForm has the fields of
 * what the rule looks for, and the editor adds the name and the looks. It holds no changes of its own: whoever owns it
 * stores the rules. HighlightRulesController connects it to the selected tab.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <loglib/config/highlight_rule.hpp>

#include <QIcon>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QCloseEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QLayout;
class QToolButton;
class QVBoxLayout;

namespace logapp
{

class ConditionForm;
class LogModel;
class ThemeControl;

/**
 * @brief Modeless editor for highlight rules.
 *
 * An edit changes only the part of the rule that the edited field shows, so that what the log at hand cannot show,
 * such as a column that it does not have, stays as it is.
 */
class HighlightRulesEditor : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates an editor without a log. The theme is not owned. */
    explicit HighlightRulesEditor(const ThemeControl &theme, QWidget *parent = nullptr);

    /**
     * @brief Offers the columns of another log, with new fields for what a rule looks for. The rules stay as they are.
     *
     * @param model The log, which must stay until the next call or its destruction. Null if there is none.
     */
    void SetModel(const LogModel *model);

    /**
     * @brief Shows other rules, such as those of another tab. Reports nothing.
     *
     * @param rules The rules to edit.
     * @param rulesBeforeEditing What Undo Changes goes back to.
     * @param selectedRow The rule to select. It is clamped to the list.
     */
    void ShowRules(
        std::vector<loglib::HighlightRule> rules, std::vector<loglib::HighlightRule> rulesBeforeEditing, int selectedRow
    );

    /** @brief The rules as the editor shows them. */
    [[nodiscard]] const std::vector<loglib::HighlightRule> &Rules() const noexcept
    {
        return mRules;
    }

signals:
    /** @brief The user changed the rules. Their order matters, because the last match wins. */
    void rulesEdited(const std::vector<loglib::HighlightRule> &rules);

    /** @brief The user selected another rule. */
    void ruleSelected(int row);

    /** @brief The user closed the editor. */
    void closed();

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    /** @brief Creates the list of rules with the buttons that add, remove and move them. */
    [[nodiscard]] QWidget *CreateListPane();

    /** @brief Creates the side of the selected rule: its name, the place for what it looks for and its looks. */
    [[nodiscard]] QWidget *CreateRulePane();

    /** @brief Creates the fields for the colors and the text style. */
    [[nodiscard]] QWidget *CreateStyleBox();

    /** @brief Creates the line with the reason and the buttons Undo Changes and Close. */
    [[nodiscard]] QLayout *CreateBottomBar();

    /** @brief A button with a menu of the colors of the theme. The first entry inherits the color. */
    [[nodiscard]] QToolButton *BuildSwatchButton(bool isForeground);

    /** @brief Fills the menu of such a button again, so that it follows the theme. */
    void RebuildSwatchMenu(QToolButton *button, bool isForeground);

    /** @brief The name of a rule in the list, with a note if it is turned off or has no effect. */
    [[nodiscard]] QString FormatListLabel(const loglib::HighlightRule &rule) const;

    /** @brief The colors of a rule as a small picture. */
    [[nodiscard]] QIcon FormatListIcon(const loglib::HighlightRule &rule) const;

    /** @brief The picture of one color of the theme. Slot 0 stands for an inherited color. */
    [[nodiscard]] QIcon SwatchIcon(std::uint8_t slot) const;

    /** @brief Fills the list again and shows the given row in the form. */
    void RebuildList(int selectRow);

    /** @brief Updates the label and picture of one row. The form is left alone, so the cursor stays. */
    void RefreshListItem(int row);

    /** @brief Fills the form from a rule. With a negative row, empties it. */
    void LoadIntoForm(int row);

    /** @brief Puts the colors of the selected rule on their buttons. */
    void ShowStyle();

    /** @brief Whether a rule of the list is selected. */
    [[nodiscard]] bool HasSelection() const noexcept;

    /**
     * @brief Applies a change that the user made in the form to the selected rule.
     *
     * A name that was made from what the rule looks for follows the change. Does nothing while the form is filled.
     */
    void EditRule(const std::function<void(loglib::HighlightRule &)> &change);

    /** @brief Shows the list after the user added, removed or moved a rule, and reports the rules. */
    void RulesRearranged(int selectRow);

    /** @brief Updates the buttons and the reason, and reports the rules. */
    void Publish();

    void UpdateFormEnabled();
    void UpdateButtons();

    /** @brief Says below the form why the selected rule highlights nothing, if it does not. */
    void UpdateReason();

    /** @brief Says again which rules can be used, after the columns of the log changed. */
    void RefreshProblems();

    /** @brief Takes what the user changed in the fields of the condition. */
    void OnConditionChanged();

    void OnSelectionChanged();
    void OnNewClicked();
    void OnDuplicateClicked();
    void OnDeleteClicked();
    void OnMoveUpClicked();
    void OnMoveDownClicked();
    void OnUndoClicked();

    /** @brief The size of the color pictures. */
    [[nodiscard]] int SwatchIconSizePx() const;

    /** @brief Why a rule highlights nothing, whether it is turned on or not. Empty if it can highlight rows. */
    [[nodiscard]] QString InactiveReason(const loglib::HighlightRule &rule) const;

    const ThemeControl *mTheme;

    std::vector<loglib::HighlightRule> mRules;
    std::vector<loglib::HighlightRule> mRulesBeforeEditing;

    /** @brief The selected row, or -1. */
    int mCurrentRow = -1;

    /** @brief Set while the form is filled, because the fields report that as changes too. */
    bool mLoading = false;

    QListWidget *mListWidget = nullptr;

    QLabel *mNameLabel = nullptr;
    QLineEdit *mNameEdit = nullptr;
    QCheckBox *mEnabledCheck = nullptr;

    /** @brief The fields of what a rule looks for, and the layout that holds them. Null without a log. */
    ConditionForm *mForm = nullptr;
    QVBoxLayout *mFormSlot = nullptr;

    const LogModel *mModel = nullptr;
    ScopedConnections mModelConnections;

    QToolButton *mForegroundButton = nullptr;
    QToolButton *mBackgroundButton = nullptr;
    QCheckBox *mBoldCheck = nullptr;
    QCheckBox *mItalicCheck = nullptr;

    QPushButton *mNewButton = nullptr;
    QPushButton *mDuplicateButton = nullptr;
    QPushButton *mDeleteButton = nullptr;
    QPushButton *mMoveUpButton = nullptr;
    QPushButton *mMoveDownButton = nullptr;
    QPushButton *mUndoButton = nullptr;
    QPushButton *mCloseButton = nullptr;

    QLabel *mStatusLabel = nullptr;
};

} // namespace logapp
