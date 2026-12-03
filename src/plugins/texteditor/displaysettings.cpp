// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "displaysettings.h"

#include "fontsettings.h"
#include "marginsettings.h"
#include "spellchecksettings.h"
#include "texteditorconstants.h"
#include "texteditortr.h"

#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/icore.h>

#include <utils/layoutbuilder.h>
#include <utils/spellchecker.h>

#include <QLabel>

using namespace Utils;

namespace TextEditor {

DisplaySettings &displaySettings()
{
    static DisplaySettings theDisplaySettings;
    return theDisplaySettings;
}

DisplaySettings::DisplaySettings()
{
    setAutoApply(false);
    setSettingsGroup("textDisplaySettings");

    displayLineNumbers.setSettingsKey("DisplayLineNumbers");
    displayLineNumbers.setDefaultValue(true);
    displayLineNumbers.setLabelText(Tr::tr("Display line &numbers"));

    textWrapping.setSettingsKey("TextWrapping");
    textWrapping.setDefaultValue(false);
    textWrapping.setLabelText(Tr::tr("Enable text &wrapping"));

    breakindent.setSettingsKey("BreakIndent");
    breakindent.setDefaultValue(false);
    breakindent.setLabelText(Tr::tr("Indent wrapped lines"));
    breakindent.setToolTip(Tr::tr("Aligns the continuation of a wrapped line with the "
                                  "indentation of the line (vim's \"breakindent\")."));

    breakindentMin.setSettingsKey("BreakIndentMin");
    breakindentMin.setDefaultValue(20);
    breakindentMin.setRange(0, 200);
    breakindentMin.setLabelText(Tr::tr("Minimum text width:"));
    breakindentMin.setToolTip(Tr::tr("Columns of text kept after the indent of a wrapped "
                                     "line (vim's \"breakindentopt=min\")."));

    breakindentShift.setSettingsKey("BreakIndentShift");
    breakindentShift.setDefaultValue(0);
    breakindentShift.setRange(-200, 200);
    breakindentShift.setLabelText(Tr::tr("Extra indent:"));
    breakindentShift.setToolTip(Tr::tr("Columns added to (or, if negative, removed from) the "
                                       "indent of a wrapped line (vim's "
                                       "\"breakindentopt=shift\")."));

    showBreak.setSettingsKey("ShowBreak");
    showBreak.setDisplayStyle(StringAspect::LineEditDisplay);
    showBreak.setPlaceHolderText(Tr::tr("Wrapped line marker"));
    showBreak.setToolTip(Tr::tr("Text shown at the beginning of a wrapped line "
                                "(vim's \"showbreak\"). Applies whether or not "
                                "wrapped lines are indented."));

    breakindentSbr.setSettingsKey("BreakIndentSbr");
    breakindentSbr.setDefaultValue(false);
    breakindentSbr.setLabelText(Tr::tr("Show marker before the indent"));
    breakindentSbr.setToolTip(Tr::tr("Draws the wrapped line marker before the indent of the "
                                     "wrapped line instead of in front of its text (vim's "
                                     "\"breakindentopt=sbr\"). Has no visible effect unless "
                                     "\"Indent wrapped lines\" is also enabled."));

    visualizeWhitespace.setSettingsKey("VisualizeWhitespace");
    visualizeWhitespace.setDefaultValue(false);
    visualizeWhitespace.setLabelText(Tr::tr("&Visualize whitespace"));
    visualizeWhitespace.setToolTip(Tr::tr("Shows tabs and spaces."));



    highlightTrailingWhitespace.setSettingsKey("HighlightTrailingWhitespace");
    highlightTrailingWhitespace.setLabelText(Tr::tr("Highlight trailing whitespace"));
    highlightTrailingWhitespace.setToolTip(Tr::tr("Shows brighter markers for trailing spaces "
                                                  "and tabs, even when whitespace visualization "
                                                  "is off."));

    visualizeIndent.setSettingsKey("VisualizeIndent");
    visualizeIndent.setDefaultValue(true);
    visualizeIndent.setLabelText(Tr::tr("Visualize indent"));

    displayFoldingMarkers.setSettingsKey("DisplayFoldingMarkers");
    displayFoldingMarkers.setDefaultValue(true);
    displayFoldingMarkers.setLabelText(Tr::tr("Display &folding markers"));

    highlightCurrentLine.setSettingsKey("HighlightCurrentLine2Key");
    highlightCurrentLine.setDefaultValue(false);
    highlightCurrentLine.setLabelText(Tr::tr("Highlight current &line"));

    highlightBlocks.setSettingsKey("HighlightBlocksKey");
    highlightBlocks.setDefaultValue(false);
    highlightBlocks.setLabelText(Tr::tr("Highlight &blocks"));

    animateMatchingParentheses.setSettingsKey("AnimateMatchingParenthesesKey");
    animateMatchingParentheses.setDefaultValue(true);
    animateMatchingParentheses.setLabelText(Tr::tr("&Animate matching parentheses"));

    highlightMatchingParentheses.setSettingsKey("HightlightMatchingParenthesesKey");
    highlightMatchingParentheses.setDefaultValue(true);
    highlightMatchingParentheses.setLabelText(Tr::tr("&Highlight matching parentheses"));

    markTextChanges.setSettingsKey("MarkTextChanges");
    markTextChanges.setDefaultValue(true);
    markTextChanges.setLabelText(Tr::tr("Mark &text changes"));

    autoFoldFirstComment.setSettingsKey("AutoFoldFirstComment");
    autoFoldFirstComment.setDefaultValue(true);
    autoFoldFirstComment.setLabelText(Tr::tr("First &comment"));
    autoFoldFirstComment.setToolTip(
        Tr::tr("Folds the first comment of a file, such as a license header, when the file is "
               "opened for the first time. Applies to all languages. Files that were opened "
               "before keep their previous folding."));

    autoFoldFunctions.setSettingsKey("AutoFoldFunctions");
    autoFoldFunctions.setDefaultValue(false);
    autoFoldFunctions.setLabelText(Tr::tr("F&unction bodies"));
    autoFoldFunctions.setToolTip(
        Tr::tr("Folds the bodies of functions when a file is opened for the first time. "
               "Applies only to supported file types. Files that were opened before keep "
               "their previous folding."));

    autoFoldClasses.setSettingsKey("AutoFoldClasses");
    autoFoldClasses.setDefaultValue(false);
    autoFoldClasses.setLabelText(Tr::tr("Class, st&ruct and enum bodies"));
    autoFoldClasses.setToolTip(
        Tr::tr("Folds the bodies of classes, structs, unions and enums when a file is opened "
               "for the first time. Applies only to supported file types. Files that were "
               "opened before keep their previous folding."));

    centerCursorOnScroll.setSettingsKey("CenterCursorOnScroll");
    centerCursorOnScroll.setDefaultValue(false);
    centerCursorOnScroll.setLabelText(Tr::tr("Center &cursor on scroll"));

    openLinksInNextSplit.setSettingsKey("OpenLinksInNextSplitKey");
    openLinksInNextSplit.setDefaultValue(false);
    openLinksInNextSplit.setLabelText(Tr::tr("Always open links in another split"));

    forceOpenLinksInNextSplit.setDefaultValue(false);

    displayFileEncoding.setDefaultValue(false);
    displayFileEncoding.setSettingsKey("DisplayFileEncoding");
    displayFileEncoding.setLabelText(Tr::tr("Display file encoding"));

    displayFileLineEnding.setDefaultValue(true);
    displayFileLineEnding.setSettingsKey("DisplayFileLineEnding");
    displayFileLineEnding.setLabelText(Tr::tr("Display file line ending"));

    displayTabSettings.setDefaultValue(true);
    displayTabSettings.setSettingsKey("DisplayTabSettings");
    displayTabSettings.setLabelText(Tr::tr("Display tab settings"));

    scrollBarHighlights.setSettingsKey("ScrollBarHighlights");
    scrollBarHighlights.setDefaultValue(true);
    scrollBarHighlights.setLabelText(Tr::tr("Highlight search results on the scrollbar"));

    animateNavigationWithinFile.setSettingsKey("AnimateNavigationWithinFile");
    animateNavigationWithinFile.setDefaultValue(false);
    animateNavigationWithinFile.setLabelText(Tr::tr("Animate navigation within file"));

    highlightSelection.setSettingsKey("HighlightSelection");
    highlightSelection.setDefaultValue(true);
    highlightSelection.setLabelText(Tr::tr("&Highlight selection"));
    highlightSelection.setToolTip(Tr::tr("Adds a colored background and a marker to the "
                                         "scrollbar to occurrences of the selected text."));

    markDiffChangeSigns.setSettingsKey("MarkDiffChangeSigns");
    markDiffChangeSigns.setDefaultValue(false);
    markDiffChangeSigns.setLabelText(Tr::tr("Mark diff changes with &signs"));
    markDiffChangeSigns.setToolTip(
        Tr::tr("Shows plus, minus, and dot signs next to added, removed, and "
               "whitespace-only lines in diff views, so the changes can be told apart "
               "without relying on color."));

    animateWithinFileTimeMax.setSettingsKey("AnimateWithinFileTimeMax");
    animateWithinFileTimeMax.setDefaultValue(333); // read only setting

    displayAnnotations.setSettingsKey("DisplayAnnotations");
    displayAnnotations.setDefaultValue(true);

    annotationAlignment.setSettingsKey("AnnotationAlignment");
    annotationAlignment.addOption(Tr::tr("Next to editor content"));
    annotationAlignment.addOption(Tr::tr("Next to right margin"));
    annotationAlignment.addOption(Tr::tr("Aligned at right side"));
    annotationAlignment.addOption(Tr::tr("Between lines"));
    annotationAlignment.setDefaultValue(AnnotationAlignment::RightSide);

    minimalAnnotationContent.setSettingsKey("MinimalAnnotationContent");
    minimalAnnotationContent.setDefaultValue(15);

    displayScopeEnds.setSettingsKey("DisplayScopeEnds");
    displayScopeEnds.setDefaultValue(false);
    displayScopeEnds.setToolTip(
        Tr::tr("Names the line that opens a long scope next to its closing brace."));

    scopeEndDisplay.setSettingsKey("ScopeEndDisplay");
    scopeEndDisplay.setLabelText(Tr::tr("Show the scope:"));
    scopeEndDisplay.addOption(Tr::tr("Show annotation"));
    scopeEndDisplay.addOption(Tr::tr("Show tooltip"));
    scopeEndDisplay.addOption(Tr::tr("Show on hovering"));
    scopeEndDisplay.setDefaultValue(ScopeEndDisplay::Annotation);

    scopeEndMinimumLines.setSettingsKey("ScopeEndMinimumLines");
    scopeEndMinimumLines.setDefaultValue(20);
    scopeEndMinimumLines.setRange(2, 1000);
    scopeEndMinimumLines.setLabelText(Tr::tr("Minimum scope length in lines:"));

    displayMinimap.setSettingsKey("DisplayMinimap");
    displayMinimap.setDefaultValue(false);
    displayMinimap.setLabelText(Tr::tr("Enable minimap"));

    mergeConflictPreviewMode.setSettingsKey("MergeConflictPreviewMode");
    mergeConflictPreviewMode.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
    mergeConflictPreviewMode.setLabelText(Tr::tr("Preview of a hovered resolution:"));
    mergeConflictPreviewMode.setToolTip(
        Tr::tr("How the editor shows a merge conflict while one of the links resolving "
               "it is hovered."));
    mergeConflictPreviewMode.addOption(Tr::tr("Disable markers and dropped lines"));
    mergeConflictPreviewMode.addOption(Tr::tr("Hide markers, disable dropped lines"));
    mergeConflictPreviewMode.addOption(Tr::tr("Show only the result"));
    mergeConflictPreviewMode.setDefaultValue(MergeConflictPreviewMode::HighlightOnly);

    displayInlayHints.setSettingsKey("DisplayInlayHints");
    displayInlayHints.setDefaultValue(false);
    displayInlayHints.setLabelText(Tr::tr("Display inlay hints"));
    displayInlayHints.setToolTip(
        Tr::tr("Shows type and parameter name hints provided by a language server inline "
               "in the code."));

    readSettings();

    breakindentMin.setEnabler(&breakindent);
    breakindentShift.setEnabler(&breakindent);
}

void DisplaySettings::apply()
{
    AspectContainer::apply();
    AspectContainer::writeSettings();
}

class DisplaySettingsContainer final : public AspectContainer
{
public:
    DisplaySettingsContainer()
    {
        // Options pages must not auto-apply: registerAspect() propagates this
        // container's mode onto the registered settings, and the settings
        // dialog refuses to write back (and thus persist) a page whose aspects
        // auto-apply. Without this the whole Display page was never saved.
        setAutoApply(false);
        registerAspect(&displaySettings());
        registerAspect(&marginSettings());
        registerAspect(&spellCheckSettings());
        setLayouter([] {
            DisplaySettings &s = displaySettings();
            MarginSettings &m = marginSettings();
            SpellCheckSettings &c = spellCheckSettings();
            auto *label =
                new QLabel(Tr::tr("<i>Set <a href=\"font zoom\">font line spacing</a> "
                                  "to 100% to enable text wrapping option.</i>"));
            const auto updateWrapping = [label] {
                const bool normalLineSpacing =
                    globalFontSettings().lineSpacing() == 100;
                if (!normalLineSpacing)
                    displaySettings().textWrapping.setVolatileValue(false);
                displaySettings().textWrapping.setEnabled(normalLineSpacing);
                label->setVisible(!normalLineSpacing);
            };
            // do not use updateWrapping() before label got parented
            if (globalFontSettings().lineSpacing() != 100) {
                displaySettings().textWrapping.setVolatileValue(false);
                displaySettings().textWrapping.setEnabled(false);
            } else {
                label->setVisible(false);
            }
            connect(&globalFontSettings(), &FontSettings::changed,
                    label, updateWrapping);
            connect(label, &QLabel::linkActivated, [] {
                Core::ICore::showSettings(Constants::TEXT_EDITOR_FONT_SETTINGS); });
            using namespace Layouting;
            Column column {
                Group {
                    title(Tr::tr("Margin")),
                    Column {
                        Row { m.showMargin, m.marginColumn, m.tintMarginArea, st },
                        Row { m.useIndenter, st },
                        Row { m.centerEditorContentWidthPercent, st }
                    }
                },
                Group {
                    title(Tr::tr("Wrapping")),
                    Column {
                        s.textWrapping,
                        Row { label, st },
                        Row { s.breakindent, s.breakindentMin, s.breakindentShift, st },
                        Row { s.showBreak, st },
                        s.breakindentSbr
                    }
                },
                Group {
                    title(Tr::tr("Display")),
                    Row {
                        Column {
                            s.displayLineNumbers,
                            s.displayFoldingMarkers,
                            s.markTextChanges,
                            s.visualizeWhitespace,
                            s.highlightTrailingWhitespace,
                            s.centerCursorOnScroll,
                            s.scrollBarHighlights,
                            s.animateNavigationWithinFile,
                            s.highlightSelection,
                        },
                        Column {
                            s.highlightCurrentLine,
                            s.highlightBlocks,
                            s.animateMatchingParentheses,
                            s.visualizeIndent,
                            s.highlightMatchingParentheses,
                            s.openLinksInNextSplit,
                            s.displayFileEncoding,
                            s.displayFileLineEnding,
                            s.displayTabSettings,
                            s.displayMinimap,
                            s.markDiffChangeSigns,
                            s.displayInlayHints,
                        }
                    }
                },
                Group {
                    title(Tr::tr("Fold When Opening a File")),
                    Column {
                        s.autoFoldFirstComment,
                        s.autoFoldFunctions,
                        s.autoFoldClasses
                    }
                },
                Group {
                    title(Tr::tr("Line Annotations")),
                    groupChecker(s.displayAnnotations.groupChecker()),
                    Column {
                        s.annotationAlignment
                    }
                },
                Group {
                    title(Tr::tr("Scope End Annotations")),
                    groupChecker(s.displayScopeEnds.groupChecker()),
                    Column {
                        s.scopeEndDisplay,
                        Row { s.scopeEndMinimumLines, st }
                    }
                },
                Group {
                    title(Tr::tr("Merge Conflicts")),
                    Row { s.mergeConflictPreviewMode, st }
                }
            };

            // Nothing in the group has an effect on a platform that provides no spell
            // checking service, and the language combo box would have no language to
            // offer.
            if (SpellChecker::instance()->isAvailable()) {
                column.addItem(Group {
                    title(Tr::tr("Check Spelling")),
                    Column {
                        c.checkText,
                        c.checkStrings,
                        Row { c.language, st }
                    }
                });
            }
            column.addItem(st);

            return column;
        });
    }
};

DisplaySettingsData DisplaySettings::data() const
{
    DisplaySettingsData d;

    d.m_displayLineNumbers = displayLineNumbers();
    d.m_textWrapping = textWrapping();
    d.m_breakindent = breakindent();
    d.m_breakindentMin = breakindentMin();
    d.m_breakindentShift = breakindentShift();
    d.m_showBreak = showBreak();
    d.m_breakindentSbr = breakindentSbr();
    d.m_visualizeWhitespace = visualizeWhitespace();
    d.m_highlightTrailingWhitespace = highlightTrailingWhitespace();
    d.m_visualizeIndent = visualizeIndent();
    d.m_displayFoldingMarkers = displayFoldingMarkers();
    d.m_highlightCurrentLine = highlightCurrentLine();
    d.m_highlightBlocks = highlightBlocks();
    d.m_animateMatchingParentheses = animateMatchingParentheses();
    d.m_highlightMatchingParentheses = highlightMatchingParentheses();
    d.m_markTextChanges = markTextChanges();
    d.m_autoFoldFirstComment = autoFoldFirstComment();
    d.m_autoFoldFunctions = autoFoldFunctions();
    d.m_autoFoldClasses = autoFoldClasses();
    d.m_centerCursorOnScroll = centerCursorOnScroll();
    d.m_openLinksInNextSplit = openLinksInNextSplit();
    d.m_displayFileEncoding = displayFileEncoding();
    d.m_displayFileLineEnding = displayFileLineEnding();
    d.m_displayTabSettings = displayTabSettings();
    d.m_scrollBarHighlights = scrollBarHighlights();
    d.m_animateNavigationWithinFile = animateNavigationWithinFile();
    d.m_animateWithinFileTimeMax = animateWithinFileTimeMax();
    d.m_displayAnnotations = displayAnnotations();
    d.m_annotationAlignment = annotationAlignment();
    d.m_minimalAnnotationContent = minimalAnnotationContent();
    d.m_displayScopeEnds = displayScopeEnds();
    d.m_scopeEndDisplay = scopeEndDisplay();
    d.m_scopeEndMinimumLines = scopeEndMinimumLines();
    d.m_highlightSelection = highlightSelection();
    d.m_displayMinimap = displayMinimap();
    d.m_markDiffChangeSigns = markDiffChangeSigns();

    return d;
}

class DisplaySettingsPage final : public Core::IOptionsPage
{
public:
    DisplaySettingsPage()
    {
        setId(Constants::TEXT_EDITOR_DISPLAY_SETTINGS);
        setDisplayName(Tr::tr("Display"));
        setCategory(TextEditor::Constants::TEXT_EDITOR_SETTINGS_CATEGORY);
        setSettingsProvider([this] { return &thePage; });
    }

    DisplaySettingsContainer thePage;
};

void Internal::setupDisplaySettings()
{
    static DisplaySettingsPage theDisplaySettings;
}

} // TextEditor
