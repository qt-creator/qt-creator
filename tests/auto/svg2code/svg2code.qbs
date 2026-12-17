import qbs.FileInfo
import qbs.Utilities

QtcAutotest {
    name: "svg2code autotest"
    condition: base && Qt.svg.present && Utilities.versionCompare(Qt.core.version, "6.9.0") >= 0

    // svg2code converts the elements with the ids it gets, which are not all elements with an id:
    // here one element per drawing feature, without the ones they use
    property stringList elementIds: [
        "fillrules", "mask", "mirrored", "opacity", "rotated", "stretched", "strokes", "thinstrokes"
    ]
    property path svg2codeDir: project.ide_source_tree + "/src/tools/svg2code"

    Depends { name: "Qt.gui" }
    Depends { name: "Qt.svg"; required: false }
    Depends { name: "svg2code" }

    cpp.defines: base.concat(['SVG_FILE="' + FileInfo.joinPaths(path, "drawingfeatures.svg") + '"'])
    cpp.includePaths: base.concat([buildDirectory, svg2codeDir])

    files: "tst_svg2code.cpp"

    Group {
        name: "Code generator"
        prefix: svg2codeDir + '/'
        files: [
            "codegenerator.cpp",
            "codegenerator.h",
        ]
    }

    Group {
        name: "SVG file"
        files: "drawingfeatures.svg"
        fileTags: "svg2code.svg"
    }

    Rule {
        inputs: "svg2code.svg"
        // The only application among the dependencies is svg2code
        explicitlyDependsOnFromDependencies: "application"

        Artifact {
            filePath: input.completeBaseName + ".h"
            fileTags: "hpp"
        }
        Artifact {
            filePath: input.completeBaseName + ".cpp"
            fileTags: "cpp"
        }

        prepare: {
            var arguments = ["--name", "DrawingFeatures", "--output",
                             FileInfo.joinPaths(product.buildDirectory, input.completeBaseName),
                             input.filePath].concat(product.elementIds);
            var cmd = new Command(explicitlyDependsOn["application"][0].filePath, arguments);
            cmd.description = "generating QPainter code from " + input.fileName;
            return cmd;
        }
    }
}
