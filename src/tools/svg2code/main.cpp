// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "codegenerator.h"

#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSvgRenderer>

#include <cstdlib>
#include <iostream>
#include <optional>

using namespace Qt::StringLiterals;

struct Options
{
    QString svgFileName;
    QStringList elementIds;
    QString nameSpace;
    QString output; // The path of the header and source file without their extensions
};

// Unlike the keywords of C++, starts with an uppercase letter, and unlike reserved identifiers and
// the macros of Qt, has no underscore
static bool isSupportedName(const QString &name)
{
    static const QRegularExpression supportedName(
        QRegularExpression::anchoredPattern(u"[A-Z][A-Za-z0-9]*"_s));
    return supportedName.match(name).hasMatch();
}

// Exits for --help and unknown options. Returns nullopt after reporting any other usage error.
static std::optional<Options> parseCommandLine(const QCoreApplication &app)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(
        u"Generates QPainter code that draws SVG elements, as a C++ header and source file. The"
        " code starts with the lines of the comments before the root element of the SVG file"
        " that start with \"Copyright\" or \"SPDX-\".\n\nsvg2code is for icons that consist of"
        " paths, rectangles, circles and ellipses with solid fills and strokes. It refuses"
        " compressed SVG files, and elements that use anything else, such as lines, text, dashes,"
        " gradients, patterns or images."_s);
    parser.addHelpOption();
    const QCommandLineOption outputOption({u"o"_s, u"output"_s},
                                          u"Write the code to the files <path>.h and <path>.cpp."
                                          " Required."_s,
                                          u"path"_s);
    const QCommandLineOption nameOption({u"n"_s, u"name"_s},
                                        u"Namespace of the generated functions: an uppercase"
                                        " ASCII letter, followed by ASCII letters and digits."
                                        " Required."_s,
                                        u"name"_s);
    parser.addOptions({outputOption, nameOption});
    parser.addPositionalArgument(u"svgfile"_s, u"The SVG file to read."_s);
    parser.addPositionalArgument(u"elementid"_s, u"The IDs of the SVG elements to convert."_s,
                                 u"elementid..."_s);
    parser.process(app);

    QStringList arguments = parser.positionalArguments();
    if (arguments.size() < 2) {
        std::cerr << qPrintable(parser.helpText());
        return std::nullopt;
    }

    Options options;
    options.svgFileName = arguments.takeFirst();
    options.elementIds = arguments;
    options.elementIds.removeDuplicates();

    options.nameSpace = parser.value(nameOption);
    if (!isSupportedName(options.nameSpace)) {
        std::cerr << "Give a namespace that starts with an uppercase ASCII letter, followed by"
                     " ASCII letters and digits, with --name.\n";
        return std::nullopt;
    }

    options.output = parser.value(outputOption);
    if (options.output.isEmpty()) {
        std::cerr << "Give the path of the header and source file without their extensions with"
                     " --output.\n";
        return std::nullopt;
    }

    return options;
}

// Loads the SVG file and checks that it contains all elements. Reports why it returns false.
static bool loadSvg(QSvgRenderer &svg, const Options &options)
{
    if (!svg.load(options.svgFileName)) {
        std::cerr << "Unable to load SVG file '"
                  << qPrintable(QDir::toNativeSeparators(options.svgFileName)) << "'\n";
        return false;
    }

    for (const QString &id : options.elementIds) {
        if (!svg.elementExists(id)) {
            std::cerr << "SVG element '" << qPrintable(id) << "' not found.\n";
            return false;
        }
    }

    return true;
}

// Reports why it returns nullopt
static std::optional<QStringList> readLicenseLines(const QString &svgFileName)
{
    QFile file(svgFileName);
    if (!file.open(QIODevice::ReadOnly)) {
        std::cerr << "Cannot read '" << qPrintable(QDir::toNativeSeparators(svgFileName))
                  << "': " << qPrintable(file.errorString()) << '\n';
        return std::nullopt;
    }

    QString errorString;
    const std::optional<QStringList> lines = licenseLines(file.readAll(), &errorString);
    if (!lines) {
        std::cerr << "'" << qPrintable(QDir::toNativeSeparators(svgFileName))
                  << "' is not an uncompressed SVG file: " << qPrintable(errorString) << '\n';
    }
    return lines;
}

// Reports why it returns false
static bool writeFile(const QString &fileName, const QString &contents)
{
    QSaveFile file(fileName);
    const QByteArray data = contents.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        std::cerr << "Cannot write '" << qPrintable(QDir::toNativeSeparators(fileName))
                  << "': " << qPrintable(file.errorString()) << '\n';
        return false;
    }
    return true;
}

int main(int argc, char *argv[])
{
    // QtSvg lays out text, which svg2code refuses, with the font database of a QGuiApplication.
    // Its offscreen platform needs no display. Other platform plugins can take options off the
    // command line, like xcb takes --name.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    const std::optional<Options> options = parseCommandLine(app);
    if (!options)
        return EXIT_FAILURE;

    QSvgRenderer svg;
    if (!loadSvg(svg, *options))
        return EXIT_FAILURE;
    const std::optional<QStringList> license = readLicenseLines(options->svgFileName);
    if (!license)
        return EXIT_FAILURE;

    const QString headerFileName = options->output + u".h"_s;
    const GeneratedCode code = generateCode(svg, options->elementIds, options->nameSpace,
                                            QFileInfo(headerFileName).fileName(), *license);
    if (!code.errors.isEmpty()) {
        for (const QString &error : code.errors)
            std::cerr << qPrintable(error) << '\n';
        return EXIT_FAILURE;
    }

    if (!writeFile(headerFileName, code.header)
        || !writeFile(options->output + u".cpp"_s, code.source)) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
