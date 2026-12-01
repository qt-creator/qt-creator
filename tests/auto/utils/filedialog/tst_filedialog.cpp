// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/fancylineedit.h>
#include <utils/filedialog.h>
#include <utils/filepath.h>
#include <utils/theme/theme.h>

#include <QAbstractButton>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>

using namespace Utils;

class DummyTheme : public Theme
{
public:
    DummyTheme() : Theme(QLatin1String("dummy")) {}
};

// Translates only QFileDialog's own texts, to see which context a text uses.
class QFileDialogTranslator : public QTranslator
{
public:
    bool isEmpty() const override { return false; }

    QString translate(const char *context,
                      const char *sourceText,
                      const char *disambiguation,
                      int n) const override
    {
        Q_UNUSED(disambiguation)
        Q_UNUSED(n)
        if (qstrcmp(context, "QFileDialog") == 0)
            return QString("[QFileDialog] ") + QString::fromUtf8(sourceText);
        return {};
    }
};

class tst_filedialog : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void confirmOverwrite_data();
    void confirmOverwrite();
    void overwritePromptUsesQtTranslation();

private:
    QTemporaryDir m_tempDir;
    FilePath m_existing;
};

void tst_filedialog::initTestCase()
{
    setCreatorTheme(new DummyTheme);
    QVERIFY(m_tempDir.isValid());
    m_existing = FilePath::fromString(m_tempDir.path()).pathAppended("existing.txt");
    QVERIFY(m_existing.writeFileContents("content"));
}

void tst_filedialog::cleanupTestCase()
{
    // setCreatorTheme() deletes the previous theme.
    setCreatorTheme(nullptr);
}

void tst_filedialog::confirmOverwrite_data()
{
    QTest::addColumn<QString>("fileName");
    QTest::addColumn<bool>("dontConfirm");
    QTest::addColumn<bool>("replace");
    QTest::addColumn<bool>("expectPrompt");
    QTest::addColumn<bool>("expectAccepted");

    QTest::newRow("existing, cancelled") << "existing.txt" << false << false << true << false;
    QTest::newRow("existing, replaced") << "existing.txt" << false << true << true << true;
    QTest::newRow("existing, DontConfirmOverwrite")
        << "existing.txt" << true << false << false << true;
    QTest::newRow("new file") << "new.txt" << false << false << false << true;
}

void tst_filedialog::confirmOverwrite()
{
    QFETCH(QString, fileName);
    QFETCH(bool, dontConfirm);
    QFETCH(bool, replace);
    QFETCH(bool, expectPrompt);
    QFETCH(bool, expectAccepted);

    FileDialog dialog;
    dialog.setMode(QFileDialog::AnyFile);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    if (dontConfirm)
        dialog.setOptions(QFileDialog::DontConfirmOverwrite);
    dialog.setDirectory(m_existing.parentDir());

    // Fill both file-name fields (classic and compact layout); the search field
    // is the one with a visible magnifier button.
    for (FancyLineEdit *edit : dialog.findChildren<FancyLineEdit *>()) {
        if (!edit->isButtonVisible(FancyLineEdit::Left))
            edit->setText(fileName);
    }
    QCOMPARE(dialog.selectedFiles(), FilePaths{m_existing.parentDir().pathAppended(fileName)});

    dialog.setResult(QDialog::Rejected);
    dialog.accept();

    auto box = dialog.findChild<QMessageBox *>();
    QCOMPARE(box != nullptr, expectPrompt);
    if (box) {
        QVERIFY2(box->text().contains(m_existing.fileName()), qPrintable(box->text()));
        QVERIFY(box->isVisible());
        QCOMPARE(dialog.result(), QDialog::Rejected);
        // The buttons name the action, not "Yes" and "No".
        QCOMPARE(box->standardButtons(), QMessageBox::StandardButtons(QMessageBox::Cancel));
        QAbstractButton *replaceButton = nullptr;
        for (QAbstractButton *button : box->buttons()) {
            if (box->buttonRole(button) == QMessageBox::AcceptRole)
                replaceButton = button;
        }
        QVERIFY(replaceButton);
        QCOMPARE(replaceButton->text(), "Replace");
        if (replace)
            replaceButton->click();
        else
            box->button(QMessageBox::Cancel)->click();
    }
    QCOMPARE(dialog.result() == QDialog::Accepted, expectAccepted);
    QCOMPARE(m_existing.fileContents().value_or(QByteArray()), QByteArray("content"));
}

void tst_filedialog::overwritePromptUsesQtTranslation()
{
    QFileDialogTranslator translator;
    QVERIFY(QCoreApplication::installTranslator(&translator));

    FileDialog dialog;
    dialog.setMode(QFileDialog::AnyFile);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDirectory(m_existing.parentDir());
    for (FancyLineEdit *edit : dialog.findChildren<FancyLineEdit *>()) {
        if (!edit->isButtonVisible(FancyLineEdit::Left))
            edit->setText(m_existing.fileName());
    }
    dialog.accept();

    auto box = dialog.findChild<QMessageBox *>();
    QCoreApplication::removeTranslator(&translator);
    QVERIFY(box);
    QCOMPARE(box->text(),
             "[QFileDialog] " + m_existing.fileName()
                 + " already exists.\nDo you want to replace it?");
}

QTEST_MAIN(tst_filedialog)

#include "tst_filedialog.moc"
