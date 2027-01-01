/** Tests that dialogs have room for their content, also with a large font, and that panels leave room for the table. */

#include "apptest_support.hpp"
#include "dialogs/about_dialog.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/export_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/record_details_window.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "dialogs/shortcuts_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "models/log_model.hpp"
#include "settings/regex_template_registry.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/goto_dialogs.hpp"
#include "views/log_session_view.hpp"
#include "views/record_details_widget.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFont>
#include <QGroupBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMap>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QScopeGuard>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTest>
#include <QTextEdit>
#include <QToolTip>
#include <QWidget>

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES =
    R"({"time":"2024-05-01T10:00:00Z","level":"info","n":1,"flag":true,"msg":"one"}
{"time":"2024-05-01T10:00:01Z","level":"error","n":2,"flag":false,"msg":"two"}
)";

using Create = std::function<std::unique_ptr<QWidget>()>;

loglib::HighlightRule RuleOn(const char *key, decltype(loglib::FilterCondition::test) test)
{
    loglib::HighlightRule rule;
    rule.name = "rule";
    rule.condition = {.columnKeys = {key}, .test = std::move(test)};
    return rule;
}

/** Says whether a widget is a control of its own, and not a part of another one. */
bool IsControl(const QWidget *widget)
{
    const auto isWhole = [](const QWidget *candidate) {
        return qobject_cast<const QAbstractButton *>(candidate) != nullptr ||
               qobject_cast<const QLabel *>(candidate) != nullptr ||
               qobject_cast<const QLineEdit *>(candidate) != nullptr ||
               qobject_cast<const QComboBox *>(candidate) != nullptr ||
               qobject_cast<const QAbstractSpinBox *>(candidate) != nullptr ||
               qobject_cast<const QAbstractItemView *>(candidate) != nullptr ||
               qobject_cast<const QPlainTextEdit *>(candidate) != nullptr ||
               qobject_cast<const QTextEdit *>(candidate) != nullptr;
    };
    if (!isWhole(widget))
    {
        return false;
    }
    for (const QWidget *outer = widget->parentWidget(); outer != nullptr; outer = outer->parentWidget())
    {
        if (isWhole(outer))
        {
            return false;
        }
    }
    return true;
}

/** The part of a widget that its parents show, in the coordinates of the window. */
QRect ShownArea(const QWidget *widget)
{
    const QWidget *const window = widget->window();
    QRect area(widget->mapTo(window, QPoint(0, 0)), widget->size());
    for (const QWidget *outer = widget->parentWidget(); outer != nullptr && outer != window;
         outer = outer->parentWidget())
    {
        area &= QRect(outer->mapTo(window, QPoint(0, 0)), outer->size());
    }
    return area;
}

QString Describe(const QWidget *widget)
{
    QString text;
    if (const auto *const button = qobject_cast<const QAbstractButton *>(widget))
    {
        text = button->text();
    }
    else if (const auto *const label = qobject_cast<const QLabel *>(widget))
    {
        text = label->text().left(40);
    }
    return QStringLiteral("%1 %2 \"%3\"")
        .arg(QString::fromLatin1(widget->metaObject()->className()), widget->objectName(), text);
}

/**
 * Returns the access key in a text, or an empty string. QKeySequence::mnemonic gives nothing on macOS, so the letter is
 * taken from the text.
 */
QString AccessKeyOf(const QString &text)
{
    const QString single = QString(text).remove(QStringLiteral("&&"));
    const qsizetype at = single.indexOf(QLatin1Char('&'));
    return at >= 0 && at + 1 < single.size() ? QString(single[at + 1].toUpper()) : QString();
}

/** OK, Cancel and Close have Enter and Escape, so they need no access key. */
bool HasAKeyOfItsOwn(QAbstractButton *button)
{
    if (button->text() == QStringLiteral("Close"))
    {
        return true;
    }
    const auto *const box = qobject_cast<const QDialogButtonBox *>(button->parentWidget());
    if (box == nullptr)
    {
        return false;
    }
    const QDialogButtonBox::StandardButton standard = box->standardButton(button);
    return standard == QDialogButtonBox::Ok || standard == QDialogButtonBox::Cancel ||
           standard == QDialogButtonBox::Close;
}

/** Returns the label that stands for a field, or nullptr if there is none. */
const QLabel *LabelOf(const QWidget *field)
{
    for (const QLabel *const label : field->window()->findChildren<QLabel *>())
    {
        const QWidget *const buddy = label->buddy();
        if (buddy != nullptr && (buddy == field || buddy->focusProxy() == field))
        {
            return label;
        }
    }
    return nullptr;
}

/** Returns the buttons, check boxes and fields of a dialog that lack a name or an access key. */
QStringList ControlsWithoutNames(const QWidget *dialog)
{
    QStringList missing;
    for (QWidget *const child : dialog->findChildren<QWidget *>())
    {
        if (child->window() != dialog)
        {
            continue;
        }
        if (const auto *const group = qobject_cast<const QGroupBox *>(child); group != nullptr && group->isCheckable())
        {
            if (AccessKeyOf(group->title()).isEmpty())
            {
                missing.append(QStringLiteral("no access key: group box \"%1\"").arg(group->title()));
            }
            continue;
        }
        if (!IsControl(child) || qobject_cast<const QLabel *>(child) != nullptr)
        {
            continue;
        }
        if (auto *const button = qobject_cast<QAbstractButton *>(child))
        {
            // A button that shows only an icon has the key of its label.
            const QLabel *const label = LabelOf(button);
            const QString text = label != nullptr ? label->text() : button->text();
            if (!HasAKeyOfItsOwn(button) && AccessKeyOf(text).isEmpty())
            {
                missing.append(QStringLiteral("no access key: ") + Describe(button));
            }
            continue;
        }
        const QLabel *const label = LabelOf(child);
        if (label != nullptr ? AccessKeyOf(label->text()).isEmpty() : child->accessibleName().isEmpty())
        {
            missing.append(QStringLiteral("no name: ") + Describe(child));
        }
    }
    return missing;
}

/** Returns the access keys that two controls of the page that is shown have. */
QStringList RepeatedAccessKeys(const QWidget *dialog)
{
    QMap<QString, QString> users;
    QStringList repeated;
    const auto add = [&users, &repeated](const QString &text, const QWidget *user) {
        const QString key = AccessKeyOf(text);
        if (key.isEmpty())
        {
            return;
        }
        if (users.contains(key))
        {
            repeated.append(QStringLiteral("%1: %2 and %3").arg(key, users.value(key), Describe(user)));
        }
        users.insert(key, Describe(user));
    };
    for (QWidget *const child : dialog->findChildren<QWidget *>())
    {
        if (child->window() != dialog || !child->isVisible())
        {
            continue;
        }
        if (auto *const button = qobject_cast<QAbstractButton *>(child))
        {
            if (!HasAKeyOfItsOwn(button))
            {
                add(button->text(), child);
            }
        }
        else if (const auto *const label = qobject_cast<const QLabel *>(child); label && label->buddy())
        {
            add(label->text(), child);
        }
        else if (const auto *const group = qobject_cast<const QGroupBox *>(child); group && group->isCheckable())
        {
            add(group->title(), child);
        }
    }
    return repeated;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class DialogLayoutTest : public QObject
{
    Q_OBJECT

private:
    /** Every dialog, with a name. A dialog that looks different for some inputs is listed once for each. */
    [[nodiscard]] std::vector<std::pair<QByteArray, Create>> Dialogs()
    {
        LogModel *const model = mTab->Model();
        std::vector<std::pair<QByteArray, Create>> dialogs{
            {"about", [] { return std::make_unique<AboutDialog>(); }},
            {
                "advanced filter",
                [model] {
                    auto dialog = std::make_unique<AdvancedFilterEditor>(loglib::TimeZoneContext());
                    dialog->SetColumns(model->Layout());
                    dialog->SetQueryText(QStringLiteral("mesg:a and elsewhere:b"));
                    return dialog;
                },
            },
            {"column editor", [model] { return std::make_unique<ColumnEditor>(model, 0); }},
            {"columns", [model] { return std::make_unique<ColumnsManagerDialog>(model); }},
            {"diagnostics", [model] { return std::make_unique<ConfigurationDiagnosticsDialog>(model); }},
            {
                "export",
                [] {
                    return std::make_unique<ExportDialog>(
                        TestPrompts(),
                        TestRemembered(),
                        100,
                        10,
                        QStringLiteral("log"),
                        QStringLiteral("/tmp"),
                        /*isLiveTail=*/true
                    );
                },
            },
            {
                "highlight rules",
                [this, model] {
                    auto dialog = std::make_unique<HighlightRulesEditor>(*mTheme);
                    dialog->SetModel(model);
                    return dialog;
                },
            },
            {"go to line", [] { return AskForLine(100, QString()); }},
            {"go to timestamp", [] { return AskForTimestamp(QString()); }},
            {
                "record window",
                [model] {
                    return std::make_unique<RecordDetailsWindow>(
                        BuildRecordDetailsContent(*model, 0), TestRemembered()
                    );
                },
            },
            {
                "network stream",
                [] {
                    return std::make_unique<NetworkStreamDialog>(TestPrompts(), TestRemembered(), Services().templates);
                },
            },
            {
                "network stream with every field",
                [] {
                    auto dialog =
                        std::make_unique<NetworkStreamDialog>(TestPrompts(), TestRemembered(), Services().templates);
                    // The last choices are the ones with more fields.
                    auto *const format = dialog->findChild<QComboBox *>(QStringLiteral("networkFormat"));
                    format->setCurrentIndex(format->count() - 1);
                    auto *const listenOn = dialog->findChild<QComboBox *>(QStringLiteral("networkListenOn"));
                    listenOn->setCurrentIndex(listenOn->count() - 1);
                    dialog->findChild<QLineEdit *>(QStringLiteral("networkBindAddress"))
                        ->setText(QStringLiteral("192.168.1.20"));
                    return dialog;
                },
            },
            {
                "regex templates",
                [this] { return std::make_unique<RegexTemplatesEditor>(Services().templates, TestPrompts()); },
            },
            {
                "session bundle",
                [] {
                    return std::make_unique<SessionBundleDialog>(
                        TestPrompts(),
                        TestRemembered(),
                        100,
                        QStringLiteral("log"),
                        QStringLiteral("/tmp"),
                        /*isLiveTail=*/true
                    );
                },
            },
            {"shortcuts", [this] { return std::make_unique<ShortcutsDialog>(&mHost); }},
        };
        for (const loglib::Column &column : model->Layout().Columns())
        {
            const int index = FindColumnByKeys(*mTab->session.Model(), column.keys);
            dialogs.emplace_back(QByteArray::fromStdString("filter on " + column.header), [model, index] {
                auto dialog = std::make_unique<FilterEditor>(*model, QStringLiteral("filter"), Services().theme);
                dialog->SetInitialColumn(index);
                return dialog;
            });
        }
        const QStringList pages = PreferencesPages();
        for (int page = 0; page < pages.size(); ++page)
        {
            dialogs.emplace_back(QByteArray("preferences, ") + pages[page].toUtf8(), [this, page] {
                auto dialog =
                    std::make_unique<PreferencesEditor>(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
                dialog->UpdateFields();
                dialog->findChild<QListWidget *>(QStringLiteral("preferencesPages"))->setCurrentRow(page);
                return dialog;
            });
        }
        // The fields of the editor of rules depend on what the selected rule looks for.
        const std::pair<const char *, loglib::HighlightRule> rules[] = {
            {"text", RuleOn("n", loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = ""})},
            {"time", RuleOn("time", loglib::TimeCondition{})},
            {"number", RuleOn("n", loglib::NumberCondition{.min = 1.0, .max = 0.0})},
            {"values", RuleOn("level", loglib::EnumerationCondition{.values = {"Info", "Fatal"}})},
            {"true or false", RuleOn("flag", loglib::BooleanCondition{})},
            {"missing column", RuleOn("nowhere", loglib::NumberCondition{})},
        };
        for (const auto &[kind, rule] : rules)
        {
            dialogs.emplace_back(QByteArray("highlight rule for ") + kind, [this, model, rule] {
                auto dialog = std::make_unique<HighlightRulesEditor>(*mTheme);
                dialog->SetModel(model);
                dialog->ShowRules({rule}, {}, 0);
                return dialog;
            });
        }
        return dialogs;
    }

    [[nodiscard]] QStringList PreferencesPages()
    {
        const PreferencesEditor dialog(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        const auto *const pages = dialog.findChild<QListWidget *>(QStringLiteral("preferencesPages"));
        QStringList names;
        for (int row = 0; pages != nullptr && row < pages->count(); ++row)
        {
            names.append(pages->item(row)->text());
        }
        return names;
    }

    /** @param isStartSize A text that wraps may be cut when the user makes the dialog small, but not before. */
    static void CheckThatNothingOverlaps(const QWidget *dialog, bool isStartSize)
    {
        QList<const QWidget *> controls;
        for (const QWidget *const child : dialog->findChildren<QWidget *>())
        {
            if (child->window() == dialog && child->isVisible() && IsControl(child) && !ShownArea(child).isEmpty())
            {
                controls.append(child);
            }
        }
        QVERIFY(!controls.isEmpty());
        for (qsizetype index = 0; index < controls.size(); ++index)
        {
            const QWidget *const control = controls[index];
            const QString name = Describe(control);
            QVERIFY2(dialog->rect().contains(ShownArea(control)), qPrintable(name + QStringLiteral(" is cut")));
            const auto *const label = qobject_cast<const QLabel *>(control);
            const bool hasFixedText =
                qobject_cast<const QAbstractButton *>(control) != nullptr || (label != nullptr && !label->wordWrap());
            if (hasFixedText)
            {
                const int needed = control->minimumSizeHint().width();
                const QString widths = QStringLiteral(" has %1 of %2 pixels").arg(control->width()).arg(needed);
                QVERIFY2(control->width() >= needed, qPrintable(name + widths));
            }
            if (isStartSize && label != nullptr && label->wordWrap())
            {
                QVERIFY2(
                    control->height() >= control->heightForWidth(control->width()),
                    qPrintable(name + QStringLiteral(" is cut at the bottom"))
                );
            }
            for (const QWidget *const other : controls.sliced(index + 1))
            {
                QVERIFY2(
                    !ShownArea(control).intersects(ShownArea(other)),
                    qPrintable(name + QStringLiteral(" covers ") + Describe(other))
                );
            }
        }
    }

    QMainWindow mHost;
    std::optional<ThemeControl> mTheme;
    std::optional<TestTab> mTab;

private slots:
    void initTestCase()
    {
        UseTestProfile();
        mTheme.emplace(TestSettings(), TestFolders().themes, QApplication::font());
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
    }

    void cleanupTestCase()
    {
        mTab.reset();
        mTheme.reset();
    }

    void TestDialogsDoNotOverlapWithALargeFont_data()
    {
        QTest::addColumn<int>("dialog");
        QTest::addColumn<int>("percent");
        int index = 0;
        for (const auto &[name, create] : Dialogs())
        {
            for (const int percent : {100, 150})
            {
                QTest::addRow("%s at %d", name.constData(), percent) << index << percent;
            }
            ++index;
        }
    }

    void TestDialogsDoNotOverlapWithALargeFont()
    {
        QFETCH(const int, dialog);
        QFETCH(const int, percent);
        const QFont before = QApplication::font();
        const auto restore = qScopeGuard([&before] { QApplication::setFont(before); });
        QFont font = before;
        font.setPointSizeF(font.pointSizeF() * percent / 100.0);
        QApplication::setFont(font);

        const std::unique_ptr<QWidget> widget = Dialogs()[static_cast<std::size_t>(dialog)].second();
        widget->show();
        QVERIFY(QTest::qWaitForWindowExposed(widget.get()));
        CheckThatNothingOverlaps(widget.get(), /*isStartSize=*/true);
        // The window gets the smallest size that it allows.
        widget->resize(1, 1);
        QCoreApplication::processEvents();
        CheckThatNothingOverlaps(widget.get(), /*isStartSize=*/false);
    }

    void TestPanelsLeaveRoomForTheTable_data()
    {
        QTest::addColumn<QString>("action");
        QTest::newRow("anchors") << QStringLiteral("actionToggleAnchors");
        QTest::newRow("record details") << QStringLiteral("actionToggleRecordDetails");
        QTest::newRow("parse errors") << QStringLiteral("actionToggleParseErrors");
    }

    static void TestPanelsLeaveRoomForTheTable()
    {
        QFETCH(const QString, action);
        TestStore().remove(QStringLiteral("ui/mainWindow"));
        TestWindow window;
        window.resize(900, 600);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.Trigger(action.toLatin1().constData());
        QCoreApplication::processEvents();
        const int width = window.ActiveView()->width();
        QVERIFY2(width >= 900 * 0.6, qPrintable(QString::number(width)));
    }

    /** The first width is only a start. What the user chooses comes back, also in the next window. */
    static void TestAPanelKeepsTheWidthOfTheUser()
    {
        TestStore().remove(QStringLiteral("ui/mainWindow"));
        constexpr int WIDTH = 370;
        {
            TestWindow window;
            window.resize(1200, 700);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *const anchors = window.findChild<AnchorsDock *>();
            window.Trigger("actionToggleAnchors");
            QTRY_COMPARE(anchors->width(), 1200 / 4);
            window.resizeDocks({anchors}, {WIDTH}, Qt::Horizontal);
            QTRY_COMPARE(anchors->width(), WIDTH);
            window.Trigger("actionToggleAnchors");
            window.Trigger("actionToggleAnchors");
            QTRY_COMPARE(anchors->width(), WIDTH);
            window.Trigger("actionToggleAnchors");
            window.close();
        }
        TestWindow next;
        next.show();
        QVERIFY(QTest::qWaitForWindowExposed(&next));
        auto *const anchors = next.findChild<AnchorsDock *>();
        QVERIFY(anchors->isHidden());
        next.Trigger("actionToggleAnchors");
        QCoreApplication::processEvents();
        QCOMPARE(anchors->width(), WIDTH);
        TestStore().remove(QStringLiteral("ui/mainWindow"));
    }

    void TestALongFieldNameLeavesRoomForTheValue()
    {
        RecordDetailsWidget widget(TestRemembered());
        RecordDetailsContent content;
        content.valid = true;
        const QString longName(80, QLatin1Char('n'));
        content.fields.append({longName, QStringLiteral("a value")});
        content.fields.append({QStringLiteral("short"), QStringLiteral("another value")});
        widget.SetContent(content);
        widget.resize(400, 500);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        auto *const table = widget.findChild<QTableWidget *>(QStringLiteral("fieldsTable"));
        QVERIFY(table != nullptr);
        const int width = table->viewport()->width();
        QVERIFY2(table->columnWidth(1) >= width / 2, qPrintable(QString::number(table->columnWidth(1))));
        // The cut name is whole in its tooltip.
        QVERIFY(table->item(0, 0)->toolTip().contains(longName));
        QVERIFY(table->item(1, 0)->toolTip().isEmpty());
        // A name does not wrap.
        QCOMPARE(table->rowHeight(0), table->rowHeight(1));

        // A dragged width stays for other records and other tables.
        constexpr int DRAGGED = 250;
        table->horizontalHeader()->resizeSection(0, DRAGGED);
        widget.SetContent(content);
        QCOMPARE(table->columnWidth(0), DRAGGED);
        RecordDetailsWidget other(TestRemembered());
        other.SetContent(content);
        other.resize(600, 500);
        other.show();
        QVERIFY(QTest::qWaitForWindowExposed(&other));
        QCOMPARE(other.findChild<QTableWidget *>(QStringLiteral("fieldsTable"))->columnWidth(0), DRAGGED);
        // It never pushes the values out of a narrow table.
        widget.resize(widget.minimumSizeHint().width(), 500);
        QTRY_VERIFY(table->columnWidth(1) > 0);
    }

    static void TestTheRawJsonShowsOnlyWhileItsBoxIsChecked()
    {
        RecordDetailsWidget widget(TestRemembered());
        RecordDetailsContent content;
        content.valid = true;
        content.rawJson = QStringLiteral("{}");
        content.formattedJson = content.rawJson;
        widget.SetContent(content);
        auto *const box = widget.findChild<QCheckBox *>(QStringLiteral("showRawJsonCheckBox"));
        const auto *const edit = widget.findChild<QPlainTextEdit *>(QStringLiteral("rawJsonEdit"));
        QVERIFY(box != nullptr && edit != nullptr);
        QVERIFY(!edit->isVisibleTo(&widget));
        box->click();
        QVERIFY(edit->isVisibleTo(&widget));
        widget.SetContent(RecordDetailsContent{});
        QVERIFY(!edit->isVisibleTo(&widget));
        widget.SetContent(content);
        QVERIFY(edit->isVisibleTo(&widget));
    }

    void TestTheTemplateListShowsItsNamesWithALargeFont()
    {
        const QFont before = QApplication::font();
        QFont large = before;
        large.setPointSizeF(before.pointSizeF() * 1.5);
        QApplication::setFont(large);
        const auto restore = qScopeGuard([&before] { QApplication::setFont(before); });
        RegexTemplatesEditor editor(Services().templates, TestPrompts());
        editor.show();
        QVERIFY(QTest::qWaitForWindowExposed(&editor));

        const auto *const list = editor.findChild<QListWidget *>();
        QVERIFY(list != nullptr && list->count() > 0);
        QVERIFY(list->width() <= (editor.width() * 2 / 5) + 1);
        for (int row = 0; row < list->count(); ++row)
        {
            const QListWidgetItem *const item = list->item(row);
            QVERIFY2(
                list->visualItemRect(item).width() >=
                        static_cast<const QAbstractItemView *>(list)->sizeHintForColumn(0) ||
                    !item->toolTip().isEmpty(),
                qPrintable(item->text())
            );
        }
    }

    void TestEveryControlOfADialogHasANameAndAnAccessKey()
    {
        QStringList problems;
        for (const auto &[name, create] : Dialogs())
        {
            const std::unique_ptr<QWidget> dialog = create();
            dialog->show();
            QVERIFY(QTest::qWaitForWindowExposed(dialog.get()));
            QStringList found = ControlsWithoutNames(dialog.get()) + RepeatedAccessKeys(dialog.get());
            // The keys of a page can meet those around it, so each page has to be shown once.
            for (QStackedWidget *const stack : dialog->findChildren<QStackedWidget *>())
            {
                for (int page = 0; page < stack->count(); ++page)
                {
                    stack->setCurrentIndex(page);
                    found += RepeatedAccessKeys(dialog.get());
                }
            }
            found.removeDuplicates();
            for (const QString &problem : std::as_const(found))
            {
                problems.append(QString::fromUtf8(name) + QStringLiteral(": ") + problem);
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(QLatin1Char('\n') + problems.join(QLatin1Char('\n'))));
    }

    void TestHelpTextsNameNoInternalKeys()
    {
        const TestWindow window(&*mTheme);
        QStringList texts;
        const auto collect = [&texts](const QWidget *top) {
            texts.append(top->toolTip());
            for (const QWidget *const widget : top->findChildren<QWidget *>())
            {
                texts.append(widget->toolTip());
            }
            for (const QAction *const action : top->findChildren<QAction *>())
            {
                texts.append(action->toolTip());
                texts.append(action->statusTip());
            }
        };
        collect(&window);
        for (const auto &[name, create] : Dialogs())
        {
            collect(create().get());
        }
        for (const QString &text : std::as_const(texts))
        {
            for (const char *const internal : {"levelColumnOverride", "levelsHighContrast", "<AppData>", "&lt;AppData"})
            {
                QVERIFY2(!text.contains(QLatin1String(internal)), qPrintable(text));
            }
        }
    }
};

QTEST_MAIN(DialogLayoutTest)

#include "dialog_layout_test.moc"
