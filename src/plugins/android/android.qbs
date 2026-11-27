import qbs.FileInfo
import qbs.Probes
import qbs.Utilities

QtcPlugin {
    name: "Android"

    Depends { name: "Qt"; submodules: ["widgets", "xml", "network"] }
    Depends { name: "CmdBridgeClient" }
    Depends { name: "Core" }
    Depends { name: "Debugger" }
    Depends { name: "Java" }
    Depends { name: "McpServerLib" }
    Depends { name: "ProParser" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "QtSupport" }
    Depends { name: "Spinner" }
    Depends { name: "TextEditor" }
    Depends { name: "Utils" }

    Depends { name: "Qt.grpc"; required: false }
    Depends { name: "Qt.protobuf"; required: false }
    Depends { name: "Qt.protobufwellknowntypes"; required: false }

    Probes.BinaryProbe {
        id: protocProbe
        names: ["protoc"]
    }

    property string protocFilePath: protocProbe.filePath
    property bool withEmulatorView: Qt.grpc.present && Qt.protobufwellknowntypes.present
        && protocProbe.found && Utilities.versionCompare(Qt.core.version, "6.10") >= 0

    Properties {
        condition: withEmulatorView
        cpp.defines: base.concat("ANDROID_EMULATOR_VIEW")
        cpp.includePaths: base.concat(FileInfo.joinPaths(product.buildDirectory, "emulator"))
    }

    files: [
        "androidtr.h",
        "androidconfigurations.cpp",
        "androidconfigurations.h",
        "androidconstants.h",
        "androidbuildapkstep.cpp",
        "androidbuildapkstep.h",
        "androiddeployqtstep.cpp",
        "androiddeployqtstep.h",
        "androiddebugsupport.cpp",
        "androiddebugsupport.h",
        "androiddevice.cpp",
        "androiddevice.h",
        "androiddeviceinfo.cpp",
        "androiddeviceinfo.h",
        "androidjavaclasspath.cpp",
        "androidjavaclasspath.h",
        "androidlogcat.cpp",
        "androidlogcat.h",
        "androidlogcatcrashparser.cpp",
        "androidlogcatcrashparser.h",
        "androidmanifesteditor.cpp",
        "androidmanifesteditor.h",
        "androidmanifestutils.cpp",
        "androidmanifestutils.h",
        "androidmcpsupport.cpp",
        "androidmcpsupport.h",
        "androidpackageinstallationstep.cpp",
        "androidpackageinstallationstep.h",
        "androidplugin.cpp",
        "androidqmltoolingsupport.cpp",
        "androidqmltoolingsupport.h",
        "androidqtversion.cpp",
        "androidqtversion.h",
        "androidrunconfiguration.cpp",
        "androidrunconfiguration.h",
        "androidrunner.cpp",
        "androidrunner.h",
        "androidrunnerworker.cpp",
        "androidrunnerworker.h",
        "androidsdkdownloader.cpp",
        "androidsdkdownloader.h",
        "androidsdkmanager.cpp",
        "androidsdkmanager.h",
        "androidsdkmanagerdialog.cpp",
        "androidsdkmanagerdialog.h",
        "androidsdkpackage.cpp",
        "androidsdkpackage.h",
        "androidsettingswidget.cpp",
        "androidsettingswidget.h",
        "androidtoolchain.cpp",
        "androidtoolchain.h",
        "androidtoolmenu.cpp",
        "androidtoolmenu.h",
        "androidutils.cpp",
        "androidutils.h",
        "avdcreatordialog.cpp",
        "avdcreatordialog.h",
        "avdmanageroutputparser.cpp",
        "avdmanageroutputparser.h",
        "iconcontainerwidget.cpp",
        "iconcontainerwidget.h",
        "keystorecertificatedialog.cpp",
        "keystorecertificatedialog.h",
        "manifestwizard.h",
        "manifestwizard.cpp",
        "permissionscontainerwidget.cpp",
        "permissionscontainerwidget.h",
        "splashscreencontainerwidget.cpp",
        "splashscreencontainerwidget.h",
        "sdkmanageroutputparser.cpp",
        "sdkmanageroutputparser.h"
    ]

    Group {
        name: "Emulator view"
        condition: withEmulatorView
        files: [
            "emulatorconnection.cpp",
            "emulatorconnection.h",
            "emulatormcp.cpp",
            "emulatormcp.h",
            "emulatorscreen.cpp",
            "emulatorscreen.h",
            "emulatorskin.cpp",
            "emulatorskin.h",
            "emulatorview.cpp",
            "emulatorview.h",
        ]
    }

    Group {
        name: "Emulator gRPC interface"
        condition: withEmulatorView
        files: "emulator/emulator_controller.proto"
        fileTags: "android.emulatorproto"
    }

    Rule {
        condition: withEmulatorView
        inputs: "android.emulatorproto"
        outputFileTags: ["hpp", "cpp"]
        outputArtifacts: {
            var dir = FileInfo.joinPaths(product.buildDirectory, "emulator");
            var base = input.completeBaseName;
            return [
                { filePath: FileInfo.joinPaths(dir, base + ".qpb.h"), fileTags: "hpp" },
                { filePath: FileInfo.joinPaths(dir, base + ".qpb.cpp"), fileTags: "cpp" },
                { filePath: FileInfo.joinPaths(dir, base + "_qtprotoreg.cpp"), fileTags: "cpp" },
                { filePath: FileInfo.joinPaths(dir, base + "_client.grpc.qpb.h"),
                  fileTags: "hpp" },
                { filePath: FileInfo.joinPaths(dir, base + "_client.grpc.qpb.cpp"),
                  fileTags: "cpp" },
            ];
        }
        prepare: {
            var dir = FileInfo.joinPaths(product.buildDirectory, "emulator");
            var commands = [];
            ["qtprotobufgen", "qtgrpcgen"].forEach(function(generator) {
                var args = [
                    "--plugin=protoc-gen-" + generator + "="
                        + FileInfo.joinPaths(product.Qt.core.libExecPath, generator),
                    "--" + generator + "_out=" + dir,
                    "-I" + FileInfo.path(input.filePath),
                    input.filePath
                ];
                var cmd = new Command(product.protocFilePath, args);
                cmd.description = "running " + generator + " on " + input.fileName;
                cmd.highlight = "codegen";
                commands.push(cmd);
            });
            return commands;
        }
    }

    Group {
        name: "license"
        files: "LICENSE.md"
        fileTags: "pluginjson.license"
    }

    Group {
        name: "long description"
        files: "plugindescription.md"
        fileTags: "pluginjson.longDescription"
    }

    Group {
        name: "images"
        prefix: "images/"
        files: [
            "androiddevice.png",
            "androiddevice@2x.png",
            "androiddevicesmall.png",
            "androiddevicesmall@2x.png",
            "emulator_overview.png",
            "emulator_overview@2x.png",
            "emulator_powervolumedown.png",
            "emulator_powervolumedown@2x.png",
            "emulator_powervolumeup.png",
            "emulator_powervolumeup@2x.png",
            "emulator_volumedown.png",
            "emulator_volumedown@2x.png",
            "emulator_volumeup.png",
            "emulator_volumeup@2x.png",
        ]
        fileTags: "qt.core.resource_data"
    }

    QtcTestResources {
        name: "Emulator skin test data"
        condition: withEmulatorView
        Qt.core.resourcePrefix: "/android"
        files: [
            "testdata/emulatorskin/foldable/closed/back.png",
            "testdata/emulatorskin/foldable/closed/layout",
            "testdata/emulatorskin/foldable/default/back.png",
            "testdata/emulatorskin/foldable/default/layout",
            "testdata/emulatorskin/foldable/open/back.png",
            "testdata/emulatorskin/foldable/open/layout",
            "testdata/emulatorskin/malformed/layout",
            "testdata/emulatorskin/noimages/layout",
            "testdata/emulatorskin/phone/back.png",
            "testdata/emulatorskin/phone/layout",
            "testdata/emulatorskin/phone/mask.png",
            "testdata/emulatorskin/rotated/back.png",
            "testdata/emulatorskin/rotated/layout",
        ]
    }

    QtcTestFiles {
        files: [
            "android_tst.qrc",
            "androidsdkmanager_test.cpp",
            "androidsdkmanager_test.h",
            "sdkmanageroutputparser_test.cpp",
            "sdkmanageroutputparser_test.h",
        ]
    }
}
