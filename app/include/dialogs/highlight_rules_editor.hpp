/**
 * @brief The window in which the user edits the highlight rules.
 *
 * It shows the list of rules and a form for the selected one, and reports every change at once. It holds no changes of
 * its own: whoever owns it stores the rules. HighlightRulesDialog connects it to the selected tab.
 */
#pragma once

#include <loglib/config/highlight_rule.hpp>
#include <loglib/config/log_configuration.hpp>

#include <QIcon>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QToolButton;
class ThemeControl;

/**
 * @brief Modeless editor for highlight rules.
 *
 * An edit changes only the part of the rule that the edited field shows. The form cannot show everything that a rule
 * can have, such as a column that the log does not have, and the rest has to stay as it is.
 *
 * Time and enumeration conditions have no fields here. They are edited in the configuration file.
 */
class HighlightRulesEditor : public QWidget
{
    Q_OBJECT

public:
    HighlightRulesEditor(std::vector<loglib::Column> columns, const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Offers other columns. The rules stay as they are. */
    void SetColumns(std::vector<loglib::Column> columns);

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

private:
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

    /** @brief Fills the fields of one rule's condition, and empties those of the other kinds. */
    void LoadCondition(const loglib::FilterCondition &condition);

    /** @brief Selects the column of a rule. A column that the log does not have gets an entry of its own. */
    void SelectColumn(const std::vector<std::string> &keys);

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

    void OnSelectionChanged();
    void OnTypeChanged();
    void OnNewClicked();
    void OnDuplicateClicked();
    void OnDeleteClicked();
    void OnMoveUpClicked();
    void OnMoveDownClicked();
    void OnUndoClicked();

    /** @brief The size of the color pictures. */
    [[nodiscard]] int SwatchIconSizePx() const;

    /** @brief The column that has all keys of a rule, or -1. */
    [[nodiscard]] int ResolveColumnIndex(const loglib::HighlightRule &rule) const;

    /** @brief Fills the column list from the columns. */
    void RepopulateColumnCombo();

    /** @brief Why a rule highlights nothing, whether it is turned on or not. Empty if it can highlight rows. */
    [[nodiscard]] QString InactiveReason(const loglib::HighlightRule &rule) const;

    std::vector<loglib::Column> mColumns;
    const ThemeControl *mTheme;

    std::vector<loglib::HighlightRule> mRules;
    std::vector<loglib::HighlightRule> mRulesBeforeEditing;

    /** @brief The selected row, or -1. */
    int mCurrentRow = -1;

    /** @brief Set while the form is filled, because the fields report that as changes too. */
    bool mLoading = false;

    QListWidget *mListWidget = nullptr;

    QLineEdit *mNameEdit = nullptr;
    QCheckBox *mEnabledCheck = nullptr;
    QComboBox *mColumnCombo = nullptr;
    QComboBox *mTypeCombo = nullptr;

    /** @brief The fields of each kind of condition, in the order of the entries of mTypeCombo. */
    QStackedWidget *mMatchStack = nullptr;

    // Text.
    QComboBox *mStringMatchCombo = nullptr;
    QLineEdit *mStringNeedleEdit = nullptr;

    // Number.
    QCheckBox *mNumberMinEnabled = nullptr;
    QDoubleSpinBox *mNumberMinValue = nullptr;
    QCheckBox *mNumberMaxEnabled = nullptr;
    QDoubleSpinBox *mNumberMaxValue = nullptr;

    // Boolean.
    QCheckBox *mBoolIncludeTrue = nullptr;
    QCheckBox *mBoolIncludeFalse = nullptr;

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
