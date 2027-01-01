/**
 * Tests the dialogs that DialogPrompts shows. The file dialogs belong to the system, so nothing here opens them.
 */
#include "dialogs/dialog_prompts.hpp"
#include "support/user_prompts.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QLabel>
#include <QList>
#include <QMessageBox>
#include <QObject>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QTimer>
#include <Qt>

#include <functional>

using namespace logapp;

namespace
{

/** Looks at the next message box and closes it. The box blocks its caller, so call this first. */
void OnNextMessageBox(const std::function<void(QMessageBox &)> &look)
{
    QTimer::singleShot(0, qApp, [look] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box != nullptr);
        look(*box);
        if (box->isVisible())
        {
            box->reject();
        }
    });
}

void ClickButton(const QMessageBox &box, const QString &label)
{
    for (QAbstractButton *button : box.buttons())
    {
        if (button->text() == label)
        {
            button->click();
            return;
        }
    }
    QFAIL(qPrintable(QStringLiteral("no button %1").arg(label)));
}

[[nodiscard]] UserPrompts::Question SaveQuestion()
{
    return {
        .severity = UserPrompts::Severity::Warning,
        .title = QStringLiteral("Close"),
        .text = QStringLiteral("a<b>.log has changes."),
        .explanation = QStringLiteral("Rows are not saved."),
        .details = QStringLiteral("one\ntwo"),
        .accept = QStringLiteral("Save it"),
        .discard = QStringLiteral("Drop it"),
    };
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class DialogPromptsTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestAMessageIsShownAsPlainText()
    {
        QString text;
        auto icon = QMessageBox::NoIcon;
        auto format = Qt::AutoText;
        OnNextMessageBox([&](const QMessageBox &box) {
            text = box.text();
            icon = box.icon();
            format = box.textFormat();
        });
        DialogPrompts().Show(
            nullptr, UserPrompts::Severity::Warning, QStringLiteral("Title"), QStringLiteral("a<b>.log is damaged")
        );
        QCOMPARE(text, QStringLiteral("a<b>.log is damaged"));
        QCOMPARE(icon, QMessageBox::Warning);
        QCOMPARE(format, Qt::PlainText);
    }

    static void TestEachButtonGivesItsAnswer()
    {
        OnNextMessageBox([](const QMessageBox &box) { ClickButton(box, QStringLiteral("Save it")); });
        QCOMPARE(DialogPrompts().Ask(nullptr, SaveQuestion()), UserPrompts::Answer::Accept);
        OnNextMessageBox([](const QMessageBox &box) { ClickButton(box, QStringLiteral("Drop it")); });
        QCOMPARE(DialogPrompts().Ask(nullptr, SaveQuestion()), UserPrompts::Answer::Discard);
        OnNextMessageBox([](const QMessageBox &box) { box.button(QMessageBox::Cancel)->click(); });
        QCOMPARE(DialogPrompts().Ask(nullptr, SaveQuestion()), UserPrompts::Answer::Cancel);
    }

    static void TestEscapeCancels()
    {
        OnNextMessageBox([](QMessageBox &box) { QTest::keyClick(&box, Qt::Key_Escape); });
        QCOMPARE(DialogPrompts().Ask(nullptr, SaveQuestion()), UserPrompts::Answer::Cancel);
    }

    static void TestEnterAcceptsOnlyWhereNothingIsLost()
    {
        UserPrompts::Question question = SaveQuestion();
        bool cancelIsDefault = false;
        OnNextMessageBox([&](const QMessageBox &box) {
            cancelIsDefault = box.defaultButton() == box.button(QMessageBox::Cancel);
        });
        (void)DialogPrompts().Ask(nullptr, question);
        QVERIFY(cancelIsDefault);

        question.acceptIsDefault = true;
        QString defaultLabel;
        OnNextMessageBox([&](const QMessageBox &box) { defaultLabel = box.defaultButton()->text(); });
        (void)DialogPrompts().Ask(nullptr, question);
        QCOMPARE(defaultLabel, question.accept);
    }

    static void TestAQuestionWithoutDiscardHasTwoButtons()
    {
        UserPrompts::Question question = SaveQuestion();
        question.discard.clear();
        question.details.clear();
        qsizetype buttons = 0;
        QString explanation;
        OnNextMessageBox([&](const QMessageBox &box) {
            buttons = box.buttons().size();
            explanation = box.informativeText();
        });
        (void)DialogPrompts().Ask(nullptr, question);
        QCOMPARE(buttons, 2);
        QCOMPARE(explanation, question.explanation);
    }

    /** The explanation can be the name of a file, and an image in it could make Windows sign in to another computer. */
    static void TestNoTextOfAQuestionIsShownAsHtml()
    {
        UserPrompts::Question question = SaveQuestion();
        question.explanation = QStringLiteral("<b>app</b>.log");
        QStringList shown;
        QList<Qt::TextFormat> formats;
        OnNextMessageBox([&](const QMessageBox &box) {
            for (const QLabel *label : box.findChildren<QLabel *>())
            {
                if (!label->text().isEmpty())
                {
                    shown.append(label->text());
                    formats.append(label->textFormat());
                }
            }
        });
        (void)DialogPrompts().Ask(nullptr, question);
        QVERIFY(shown.contains(question.text));
        QVERIFY(shown.contains(question.explanation));
        QCOMPARE(formats, QList<Qt::TextFormat>(formats.size(), Qt::PlainText));
    }
};

QTEST_MAIN(DialogPromptsTest)
#include "dialog_prompts_test.moc"
