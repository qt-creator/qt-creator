// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "searchresult_test.h"

#include "searchresulttreeitemroles.h"
#include "searchresulttreemodel.h"
#include "searchresulttreeview.h"
#include "searchresultwidget.h"
#include "searchresultwindow.h"

#include <utils/algorithm.h>
#include <utils/searchresultitem.h>

#include <QSignalSpy>
#include <QTest>

using namespace Utils;

namespace Core::Internal {

static SearchResultItem result(
    const QStringList &path, const QString &text, const std::optional<FilePath> &filePath = {})
{
    SearchResultItem item;
    if (filePath)
        item.setFilePath(*filePath);
    item.setPath(path);
    item.setLineText(text);
    return item;
}

static FilePath fileA()
{
    return FilePath::fromUserInput("/a.cpp");
}

static FilePath fileC()
{
    return FilePath::fromUserInput("/c.cpp");
}

static SearchResultItems flatAndNestedResults()
{
    return {result({"a.cpp"}, "a", fileA()),
            result({"b.cpp"}, "b"),
            result({"Group", "c.cpp"}, "c", fileC()),
            result({"Group", "d.cpp"}, "d")};
}

class LineTextFilter final : public SearchResultFilter
{
public:
    explicit LineTextFilter(const QStringList &rejected)
        : m_rejected(rejected)
    {}

    QWidget *createWidget() final { return nullptr; }
    bool matches(const SearchResultItem &item) const final
    {
        return !m_rejected.contains(item.lineText());
    }

private:
    const QStringList m_rejected;
};

static QModelIndex rowNamed(
    const SearchResultFilterModel *model, const QModelIndex &parent, const QString &text)
{
    for (int row = 0; row < model->rowCount(parent); ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        if (model->data(index, ItemDataRoles::ResultLineRole).toString() == text)
            return index;
    }
    return {};
}

class SearchResultTest final : public QObject
{
    Q_OBJECT

private slots:
    // A match in a file that is not text shows by its offset and the bytes around it.
    void testBytesShowInsteadOfTheLine()
    {
        SearchResultItem binary = result({"data.bin"}, "decoded line with NEEDLE");
        binary.setMainRange(333, 18, 6);
        binary.setBytes(SearchResultItem::Bytes{20, 26, 16, "abcdNEEDLEefgh"});
        SearchResultItem text = result({"data.txt"}, "a line with NEEDLE");
        text.setMainRange(3, 12, 6);
        SearchResultTreeView view;
        view.addResults({binary, text}, SearchResult::AddOrdered);
        const SearchResultFilterModel *model = view.model();

        const QModelIndex binaryFile = rowNamed(model, {}, "data.bin");
        QVERIFY(binaryFile.isValid());
        const QModelIndex binaryMatch = model->index(0, 0, binaryFile);
        QCOMPARE(model->data(binaryMatch, Qt::DisplayRole).toString(), "abcdNEEDLEefgh");
        QCOMPARE(model->data(binaryMatch, ItemDataRoles::ResultLineRole).toString(),
                 "abcdNEEDLEefgh");
        QCOMPARE(model->data(binaryMatch, ItemDataRoles::ResultByteOffsetRole).toLongLong(), 20);
        QCOMPARE(model->data(binaryMatch, ItemDataRoles::ResultBeginColumnNumberRole).toInt(), 4);
        QCOMPARE(model->data(binaryMatch, ItemDataRoles::ResultEndColumnNumberRole).toInt(), 10);
        QCOMPARE(model->data(binaryMatch, ItemDataRoles::SearchTermLengthRole).toInt(), 6);

        const QModelIndex textFile = rowNamed(model, {}, "data.txt");
        QVERIFY(textFile.isValid());
        const QModelIndex textMatch = model->index(0, 0, textFile);
        QCOMPARE(model->data(textMatch, Qt::DisplayRole).toString(), "a line with NEEDLE");
        QVERIFY(!model->data(textMatch, ItemDataRoles::ResultByteOffsetRole).isValid());
        QCOMPARE(model->data(textMatch, ItemDataRoles::ResultBeginColumnNumberRole).toInt(), 12);
    }

    void testItemsAreTheResultsAtAnyDepth()
    {
        SearchResultWidget widget;
        widget.addResults(flatAndNestedResults(), SearchResult::AddOrdered);

        QStringList texts = Utils::transform(widget.items(false), &SearchResultItem::lineText);
        texts.sort();
        QCOMPARE(texts, QStringList({"a", "b", "c", "d"}));
    }

    void testNestedFileCarriesItsFilePath()
    {
        SearchResultTreeView view;
        view.addResults(flatAndNestedResults(), SearchResult::AddOrdered);
        const SearchResultFilterModel *model = view.model();

        const QModelIndex group = rowNamed(model, {}, "Group");
        QVERIFY(group.isValid());
        const auto itemAt = [model](const QModelIndex &index) {
            return model->data(index, ItemDataRoles::ResultItemRole).value<SearchResultItem>();
        };
        QVERIFY(!itemAt(group).filePath());

        const QModelIndex fileWithPath = rowNamed(model, group, "c.cpp");
        QVERIFY(fileWithPath.isValid());
        QCOMPARE(itemAt(fileWithPath).filePath().value_or(FilePath()), fileC());
        const QModelIndex fileWithoutPath = rowNamed(model, group, "d.cpp");
        QVERIFY(fileWithoutPath.isValid());
        QVERIFY(!itemAt(fileWithoutPath).filePath());
        QCOMPARE(itemAt(rowNamed(model, {}, "a.cpp")).filePath().value_or(FilePath()), fileA());
    }

    void testReturnOnGroupTogglesInsteadOfJumping()
    {
        SearchResultTreeView view;
        view.addResults({result({"Group"}, "e")}, SearchResult::AddOrdered);
        view.addResults(flatAndNestedResults(), SearchResult::AddOrdered);
        QSignalSpy jumps(&view, &SearchResultTreeView::jumpToSearchResult);
        const QModelIndex group = rowNamed(view.model(), {}, "Group");
        QVERIFY(group.isValid());

        view.setCurrentIndex(group);
        const bool expanded = view.isExpanded(group);
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(jumps.count(), 0);
        QCOMPARE(view.isExpanded(group), !expanded);

        const QModelIndex fileWithoutPath = rowNamed(view.model(), group, "d.cpp");
        QVERIFY(fileWithoutPath.isValid());
        view.setCurrentIndex(fileWithoutPath);
        const bool fileExpanded = view.isExpanded(fileWithoutPath);
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(jumps.count(), 0);
        QCOMPARE(view.isExpanded(fileWithoutPath), !fileExpanded);

        view.setCurrentIndex(rowNamed(view.model(), group, "c.cpp"));
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(jumps.count(), 1);
        const SearchResultItem jumpedTo = jumps.at(0).at(0).value<SearchResultItem>();
        QCOMPARE(jumpedTo.filePath().value_or(FilePath()), fileC());

        view.setCurrentIndex(rowNamed(view.model(), {}, "a.cpp"));
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(jumps.count(), 2);
        QCOMPARE(jumps.at(1).at(0).value<SearchResultItem>().lineText(), QString("a.cpp"));
    }

    void testReturnOnFilteredGroupTogglesInsteadOfJumping()
    {
        SearchResultItems results = flatAndNestedResults();
        results.prepend(result({"Group"}, "e"));
        for (SearchResultItem &item : results)
            item.setUserData(true);
        SearchResultTreeView view;
        view.addResults(results, SearchResult::AddOrdered);
        view.setFilter(new LineTextFilter({"c", "d"}));
        QSignalSpy jumps(&view, &SearchResultTreeView::jumpToSearchResult);
        const QModelIndex group = rowNamed(view.model(), {}, "Group");
        QVERIFY(group.isValid());
        QVERIFY(!rowNamed(view.model(), group, "c.cpp").isValid());
        QVERIFY(!rowNamed(view.model(), group, "d.cpp").isValid());

        view.setCurrentIndex(group);
        const bool expanded = view.isExpanded(group);
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(jumps.count(), 0);
        QCOMPARE(view.isExpanded(group), !expanded);
    }

    void testHiddenReplaceTextIsNotReported()
    {
        SearchResultWidget widget;
        widget.addResults(flatAndNestedResults(), SearchResult::AddOrdered);
        widget.setTextToReplace("term");
        widget.setReplaceTextVisible(false);
        widget.setSupportsReplace(true, {});
        QCOMPARE(widget.textToReplace(), QString());

        QSignalSpy replaced(&widget, &SearchResultWidget::replaceButtonClicked);
        widget.triggerReplace();
        QCOMPARE(replaced.count(), 1);
        QCOMPARE(replaced.at(0).at(0).toString(), QString());
    }
};

QObject *createSearchResultTest()
{
    return new SearchResultTest;
}

} // namespace Core::Internal

#include "searchresult_test.moc"
