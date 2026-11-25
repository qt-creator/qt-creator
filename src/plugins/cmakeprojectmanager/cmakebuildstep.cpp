// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cmakebuildstep.h"

#include "cmakeautogenparser.h"
#include "cmakebuildconfiguration.h"
#include "cmakebuildsystem.h"
#include "cmakekitaspect.h"
#include "cmakeoutputparser.h"
#include "cmakeproject.h"
#include "cmakeprojectconstants.h"
#include "cmakeprojectmanagertr.h"
#include "cmaketoolmanager.h"

#include <android/androidconstants.h>

#include <baremetal/baremetalconstants.h>

#include <harmonyos/harmonyosconstants.h>

#include <ios/iosconstants.h>

#include <webassembly/webassemblyconstants.h>

#include <coreplugin/find/itemviewfind.h>
#include <projectexplorer/buildsteplist.h>
#include <projectexplorer/deploymentdata.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/environmentwidget.h>
#include <projectexplorer/gnumakeparser.h>
#include <projectexplorer/processparameters.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runconfiguration.h>
#include <projectexplorer/target.h>
#include <projectexplorer/toolchainkitaspect.h>
#include <projectexplorer/xcodebuildparser.h>

#include <utils/algorithm.h>
#include <utils/layoutbuilder.h>
#include <utils/pathchooser.h>

#include <QListWidget>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QTreeView>
#include <QCheckBox>
#include <QLabel>

using namespace Core;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace CMakeProjectManager::Internal {

const char BUILD_TARGETS_KEY[] = "CMakeProjectManager.MakeStep.BuildTargets";
const char CMAKE_ARGUMENTS_KEY[] = "CMakeProjectManager.MakeStep.CMakeArguments";
const char TOOL_ARGUMENTS_KEY[] = "CMakeProjectManager.MakeStep.AdditionalArguments";
const char USE_STAGING_KEY[] = "CMakeProjectManager.MakeStep.UseStaging";
const char STAGING_DIR_KEY[] = "CMakeProjectManager.MakeStep.StagingDir";
const char IOS_AUTOMATIC_PROVISIONG_UPDATES_ARGUMENTS_KEY[] =
        "CMakeProjectManager.MakeStep.iOSAutomaticProvisioningUpdates";
const char CLEAR_SYSTEM_ENVIRONMENT_KEY[] = "CMakeProjectManager.MakeStep.ClearSystemEnvironment";
const char USER_ENVIRONMENT_CHANGES_KEY[] = "CMakeProjectManager.MakeStep.UserEnvironmentChanges";
const char BUILD_PRESET_KEY[] = "CMakeProjectManager.MakeStep.BuildPreset";

class ProjectParserTaskAdapter final
{
public:
    void operator()(QPointer<BuildSystem> *task, QTaskInterface *iface)
    {
        BuildSystem *bs = *task;
        if (!bs) {
            iface->reportDone(DoneResult::Error);
            return;
        }
        QObject::connect(bs, &BuildSystem::parsingFinished, iface, [iface](bool success) {
            iface->reportDone(toDoneResult(success));
        }, Qt::SingleShotConnection);
    }
};

using ProjectParserTask = QCustomTask<QPointer<BuildSystem>, ProjectParserTaskAdapter>;

class CMakeProgressParser : public Utils::OutputLineParser
{
    Q_OBJECT

public:
    CMakeProgressParser(const QString &cmakeGenerator)
    {
        if (cmakeGenerator.startsWith("Ninja")) {
            m_progressType = ProgressType::Ninja;
        } else {
            m_progressType = ProgressType::Make;
        }
    }

signals:
    void progress(int percentage, const QString &message);

private:
    Result handleLine(const QString &line, Utils::OutputFormat format) override
    {
        if (format != Utils::StdOutFormat)
            return Status::NotHandled;

        static const QRegularExpression percentProgress("^\\[(\\s*(\\d*)%)\\]");
        static const QRegularExpression ninjaProgress("^\\[(\\s*(\\d*)/\\s*(\\d*).*)\\]");

        QRegularExpressionMatch match;
        if (m_progressType == ProgressType::Make) {
            match = percentProgress.match(line);
            if (match.hasMatch()) {
                bool ok = false;
                const int percent = match.captured(2).toInt(&ok);
                if (ok)
                    emit progress(percent, match.captured(1));
                return Status::Done;
            }
        } else if (m_progressType == ProgressType::Ninja) {
            match = ninjaProgress.match(line);
            if (match.hasMatch()) {
                bool ok = false;
                const int done = match.captured(2).toInt(&ok);
                if (ok) {
                    const int all = match.captured(3).toInt(&ok);
                    if (ok && all != 0) {
                        const int percent = static_cast<int>(100.0 * done / all);
                        emit progress(percent, match.captured(1));
                    }
                }
                return Status::Done;
            }
        }
        return Status::NotHandled;
    }
    bool hasDetectedRedirection() const override { return m_progressType == ProgressType::Ninja; }

    enum class ProgressType { Make, Ninja };
    ProgressType m_progressType{ProgressType::Make};
};

// CmakeTargetItem

CMakeTargetItem::CMakeTargetItem(const QString &target, CMakeBuildStep *step, bool special)
    : m_target(target), m_step(step), m_special(special)
{
}

QVariant CMakeTargetItem::data(int column, int role) const
{
    if (column == 0) {
        if (role == Qt::DisplayRole) {
            if (m_target.isEmpty())
                return Tr::tr("Current executable");
            return m_target;
        }

        if (role == Qt::ToolTipRole) {
            if (m_target.isEmpty()) {
                return Tr::tr("Build the executable used in the active run "
                                          "configuration. Currently: %1")
                        .arg(m_step->activeRunConfigTarget());
            }
            return Tr::tr("Target: %1").arg(m_target);
        }

        if (role == Qt::CheckStateRole)
            return m_step->buildsBuildTarget(m_target) ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::FontRole) {
            if (m_special) {
                QFont italics;
                italics.setItalic(true);
                return italics;
            }
        }
    }

    return QVariant();
}

bool CMakeTargetItem::setData(int column, const QVariant &data, int role)
{
    if (column == 0 && role == Qt::CheckStateRole) {
        m_step->setBuildsBuildTarget(m_target, data.value<Qt::CheckState>() == Qt::Checked);
        return true;
    }
    return TreeItem::setData(column, data, role);
}

Qt::ItemFlags CMakeTargetItem::flags(int) const
{
    return Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

// CMakeBuildStep

static bool supportsStageForInstallation(const Kit *kit)
{
    IDeviceConstPtr runDevice = RunDeviceKitAspect::device(kit);
    Id runDeviceType = RunDeviceTypeKitAspect::deviceTypeId(kit);
    IDeviceConstPtr buildDevice = BuildDeviceKitAspect::device(kit);
    QTC_ASSERT(runDeviceType.isValid(), return false);
    QTC_ASSERT(buildDevice, return false);
    return (!runDevice || runDevice->id() != buildDevice->id())
           && runDeviceType != Android::Constants::ANDROID_DEVICE_TYPE
           && runDeviceType != Ios::Constants::IOS_DEVICE_TYPE
           && runDeviceType != Ios::Constants::IOS_SIMULATOR_TYPE
           && runDeviceType != BareMetal::Constants::BareMetalOsType
           && runDeviceType != HarmonyOs::Constants::HARMONYOS_DEVICE_TYPE
           && runDeviceType != WebAssembly::Constants::WEBASSEMBLY_DEVICE_TYPE;
}

CMakeBuildStep::CMakeBuildStep(BuildStepList *bsl, Id id) :
    CMakeAbstractProcessStep(bsl, id)
{
    cmakeArguments.setSettingsKey(CMAKE_ARGUMENTS_KEY);
    cmakeArguments.setLabelText(Tr::tr("CMake arguments:"));
    cmakeArguments.setDisplayStyle(StringAspect::LineEditDisplay);

    toolArguments.setSettingsKey(TOOL_ARGUMENTS_KEY);
    toolArguments.setLabelText(Tr::tr("Tool arguments:"));
    toolArguments.setDisplayStyle(StringAspect::LineEditDisplay);

    useStaging.setSettingsKey(USE_STAGING_KEY);
    useStaging
        .setLabel(Tr::tr("Install into staging directory:"), BoolAspect::LabelPlacement::AtCheckBox);
    useStaging.setDefaultValue(supportsStageForInstallation(kit()) && !isCleanStep());
    useStaging.setEnabled(!isCleanStep());
    useStaging.setToolTip(
        "<p>"
        //: %1 = the "install" CMake target, %2 = the DESTDIR environment variable
        + Tr::tr(
              "Implies the %1 target, but sets the %2 variable to install into the specified "
              "directory instead of into the default system directories. This does not affect the "
              "target location for deployment configurations.")
              .arg("<code>install</code>", "<code>DESTDIR</code>")
        + "</p><p>"
        + Tr::tr(
            "Use this option for example if you develop for a remote target device and do not "
            "want to install into the system directories of the build device, or to use "
            "separate installation directories on the build device for different build "
            "configurations."));

    stagingDir.setSettingsKey(STAGING_DIR_KEY);
    stagingDir.setDefaultValue(QString("%{BuildConfig:BuildDirectory:FilePath}/")
                                       + ProjectExplorer::Constants::PROJECT_QTC_DIR + "/staging");
    stagingDir.setExpectedKind(PathChooserKind::Directory);

    Kit *kit = this->kit();
    if (CMakeBuildConfiguration::isIos(kit) && CMakeGeneratorKitAspect::generator(kit) == "Xcode") {
        useiOSAutomaticProvisioningUpdates.setDefaultValue(true);
        useiOSAutomaticProvisioningUpdates.setSettingsKey(
                  IOS_AUTOMATIC_PROVISIONG_UPDATES_ARGUMENTS_KEY);
        useiOSAutomaticProvisioningUpdates.setLabel(
                  Tr::tr("Enable automatic provisioning updates:"));
        useiOSAutomaticProvisioningUpdates.setToolTip(
                  Tr::tr("Tells xcodebuild to create and download a provisioning profile "
                     "if a valid one does not exist."));
    } else {
        useiOSAutomaticProvisioningUpdates.setVisible(false);
    }

    m_buildTargetModel.setHeader({Tr::tr("Target")});

    setBuildTargets({defaultBuildTarget()});
    auto *bs = qobject_cast<CMakeBuildSystem *>(buildSystem());
    if (bs && !bs->buildTargets().isEmpty())
        recreateBuildTargetsModel();

    setLowPriority();

    setCommandLineProvider([this] { return cmakeCommand(); });

    setEnvironmentModifier([this](Environment &env) {
        const QString ninjaProgressString = "[%f/%t "; // ninja: [33/100
        env.setupEnglishOutput();
        if (!env.expandedValueForKey("NINJA_STATUS").startsWith(ninjaProgressString))
            env.set("NINJA_STATUS", ninjaProgressString + "%o/sec] ");
        m_userEnvironmentChanges.modifyEnvironment(env, macroExpander());

        env.setFallback("CLICOLOR_FORCE", "1");

        if (useStaging())
            env.set("DESTDIR", stagingDir().path());
    });

    connect(buildSystem(), &BuildSystem::parsingFinished, this, [this](bool success) {
        if (success) // Do not change when parsing failed.
            recreateBuildTargetsModel();
    });

    connect(buildConfiguration(), &BuildConfiguration::activeRunConfigurationChanged,
            this, &CMakeBuildStep::updateBuildTargetsModel);
}

void CMakeBuildStep::toMap(Utils::Store &map) const
{
    CMakeAbstractProcessStep::toMap(map);
    map.insert(BUILD_TARGETS_KEY, m_buildTargets);
    map.insert(CLEAR_SYSTEM_ENVIRONMENT_KEY, m_clearSystemEnvironment);
    map.insert(USER_ENVIRONMENT_CHANGES_KEY, m_userEnvironmentChanges.toVariant());
    map.insert(BUILD_PRESET_KEY, m_buildPreset);
}

void CMakeBuildStep::fromMap(const Utils::Store &map)
{
    setBuildTargets(map.value(BUILD_TARGETS_KEY).toStringList());

    m_clearSystemEnvironment = map.value(CLEAR_SYSTEM_ENVIRONMENT_KEY).toBool();
    m_userEnvironmentChanges = EnvironmentChanges::createFromVariant(
        map.value(USER_ENVIRONMENT_CHANGES_KEY));

    updateAndEmitEnvironmentChanged();

    m_buildPreset = map.value(BUILD_PRESET_KEY).toString();

    BuildStep::fromMap(map);
}

bool CMakeBuildStep::init()
{
    if (!CMakeAbstractProcessStep::init())
        return false;

    if (m_buildTargets.contains(QString())) {
        RunConfiguration *rc = buildConfiguration()->activeRunConfiguration();
        if (!rc || rc->buildKey().isEmpty()) {
            emit addTask(BuildSystemTask(
                Task::Error,
                Tr::tr("You asked to build the current Run Configuration's build target only, "
                       "but it is not associated with a build target. "
                       "Update the Make Step in your build settings.")));
            emitFaultyConfigurationMessage();
            return false;
        }
    }

    setIgnoreReturnValue(m_buildTargets == QStringList(CMakeBuildStep::cleanTarget()));

    return true;
}

void CMakeBuildStep::setupOutputFormatter(Utils::OutputFormatter *formatter)
{
    CMakeOutputParser *cmakeOutputParser = new CMakeOutputParser;
    auto cbs = qobject_cast<CMakeBuildSystem *>(this->buildSystem());
    CMakeProgressParser * const progressParser = new CMakeProgressParser(cbs->cmakeGenerator());
    connect(progressParser, &CMakeProgressParser::progress, this, &CMakeBuildStep::progress);
    formatter->addLineParser(progressParser);
    formatter->addLineParsers({new CMakeAutogenParser, cmakeOutputParser, new GnuMakeParser});
    Toolchain *tc = ToolchainKitAspect::cxxToolchain(kit());
    OutputTaskParser *xcodeBuildParser = nullptr;
    if (tc && tc->targetAbi().os() == Abi::DarwinOS) {
        xcodeBuildParser = new XcodebuildParser;
        formatter->addLineParser(xcodeBuildParser);
        progressParser->setRedirectionDetector(xcodeBuildParser);
    }
    const QList<Utils::OutputLineParser *> additionalParsers = kit()->createOutputParsers();
    for (Utils::OutputLineParser * const p : additionalParsers)
        p->setRedirectionDetector(progressParser);
    formatter->addLineParsers(additionalParsers);
    // Both only reach parsers already registered with the formatter, so they
    // have to come after every addLineParser() call above.
    cmakeOutputParser->setSourceDirectories(
        {project()->projectDirectory(), buildConfiguration()->buildDirectory()});
    formatter->addSearchDir(processParameters()->effectiveWorkingDirectory());
    CMakeAbstractProcessStep::setupOutputFormatter(formatter);
}

GroupItem CMakeBuildStep::runRecipe()
{
    const auto onParserSetup = [this](QPointer<BuildSystem> &buildSystem) {
        // Make sure CMake state was written to disk before trying to build:
        auto bs = qobject_cast<CMakeBuildSystem *>(this->buildSystem());
        QTC_ASSERT(bs, return SetupResult::StopWithError);
        QString message;
        if (bs->persistCMakeState())
            message = Tr::tr("Persisting CMake state...");
        else if (bs->isWaitingForParse())
            message = Tr::tr("Running CMake in preparation to build...");
        else
            return SetupResult::StopWithSuccess;
        emit addOutput(message, OutputFormat::NormalMessage);
        buildSystem = bs;
        return SetupResult::Continue;
    };
    const auto onParserError = [this] {
        emit addOutput(Tr::tr("Project did not parse successfully, cannot build."),
                       OutputFormat::ErrorMessage);
    };
    const Storage<FilePaths> previousManifest;
    const auto readPreviousManifest = [this, previousManifest] {
        if (useStaging())
            *previousManifest = readInstallManifest().value_or(FilePaths());
    };
    const auto onDone = [this, previousManifest] {
        if (useStaging())
            removeStaleStagedFiles(*previousManifest);
        updateDeploymentData();
    };
    Group root {
        previousManifest,
        ignoreReturnValue() ? finishAllAndSuccess : stopOnError,
        ProjectParserTask(onParserSetup, onParserError, CallDoneFlag::OnError),
        QSyncTask(readPreviousManifest),
        defaultProcessTask(),
        onGroupDone(onDone)
    };
    return root;
}

QString CMakeBuildStep::defaultBuildTarget() const
{
    const BuildStepList *const bsl = stepList();
    QTC_ASSERT(bsl, return {});
    const Utils::Id parentId = bsl->id();
    if (parentId == ProjectExplorer::Constants::BUILDSTEPS_CLEAN)
        return cleanTarget();
    if (parentId == ProjectExplorer::Constants::BUILDSTEPS_DEPLOY)
        return installTarget();
    return allTarget();
}

bool CMakeBuildStep::isCleanStep() const
{
    const BuildStepList *const bsl = stepList();
    QTC_ASSERT(bsl, return false);
    const Utils::Id parentId = bsl->id();
    return parentId == ProjectExplorer::Constants::BUILDSTEPS_CLEAN;
}

QStringList CMakeBuildStep::buildTargets() const
{
    return m_buildTargets;
}

bool CMakeBuildStep::buildsBuildTarget(const QString &target) const
{
    return m_buildTargets.contains(target);
}

void CMakeBuildStep::setBuildsBuildTarget(const QString &target, bool on)
{
    QStringList targets = m_buildTargets;
    if (on && !m_buildTargets.contains(target))
        targets.append(target);
    if (!on)
        targets.removeAll(target);
    setBuildTargets(targets);
}

// In the case of using a staging directory and having to build one target
// then use the `sub/dir/all` target for building. This will trigger also
// a `sub/dir/install` target which will affect a smaller part of the project
// than the `install` target which will trigger a build of `all`
// See QTCREATORBUG-33580 for details.
QStringList CMakeBuildStep::processSubDirStagingSingleTarget(const QStringList &targets)
{
    if (targets.size() != 1)
        return targets;

    const CMakeBuildSystem *cmakeBuildSystem = qobject_cast<const CMakeBuildSystem *>(buildSystem());
    // Only for staging and Ninja or Makefiles generators
    if (!useStaging() || !cmakeBuildSystem->hasSubprojectBuildSupport())
        return targets;

    // Skip the "all" "clean" "install" "pack" targets
    const QString targetName = targets.front();
    if (specialTargets(cmakeBuildSystem->isMultiConfig()).contains(targetName))
        return targets;

    // This can happen if you select and deselect targets in the UI
    // we get the already prepared target back
    if (targetName.endsWith("/all"))
        return targets;

    CMakeBuildTarget targetInfo = Utils::findOrDefault(
        cmakeBuildSystem->buildTargets(),
        [targetName](const CMakeBuildTarget &bt) { return bt.title == targetName; });

    if (targetInfo.backtrace.isEmpty() || targetInfo.targetType == UtilityType)
        return targets;

    const QString targetSubdir = targetInfo.backtrace.last()
                                     .path.parentDir()
                                     .relativeChildPath(buildSystem()->projectDirectory())
                                     .path();
    if (targetSubdir.isEmpty())
        return targets;

    return {targetSubdir + "/all"};
}

void CMakeBuildStep::setBuildTargets(const QStringList &buildTargets)
{
    if (buildTargets.isEmpty())
        m_buildTargets = QStringList(defaultBuildTarget());
    else
        m_buildTargets = processSubDirStagingSingleTarget(buildTargets);
    updateBuildTargetsModel();
}

CommandLine CMakeBuildStep::cmakeCommand() const
{
    CommandLine cmd{cmakeExecutable()};

    FilePath buildDirectory = ".";
    Project *project = nullptr;
    if (buildConfiguration()) {
        buildDirectory = buildConfiguration()->buildDirectory();
        project = buildConfiguration()->project();
    }

    auto bs = qobject_cast<CMakeBuildSystem *>(buildSystem());
    const bool hasSubprojectBuild = bs && bs->hasSubprojectBuildSupport();
    bool ninjaSubprojectClean = false;

    // Subprojects have subdir/<command> structure
    if (m_buildTargets.size() == 1 && m_buildTargets.front().contains("/") && hasSubprojectBuild) {
        QString target = m_buildTargets.front();
        const auto separator = target.lastIndexOf("/");
        const QString path = target.left(separator);
        const QString operation = target.mid(separator + 1);

        if (bs && bs->cmakeGenerator().contains("Makefiles")) {
            cmd.addArgs(
                {"--build",
                 CMakeToolManager::mappedFilePath(project, buildDirectory.pathAppended(path))
                     .path()});
            cmd.addArg("--target");
            cmd.addArg(operation);

            if (useStaging()) {
                cmd.addArg("--target");
                cmd.addArg("install");
            }
        } else {
            cmd.addArgs(
                {"--build", CMakeToolManager::mappedFilePath(project, buildDirectory).path()});

            cmd.addArg("--target");
            if (operation == "clean") {
                target = path + "/" + "all";
                ninjaSubprojectClean = true;
            }
            cmd.addArg(target);

            if (useStaging()) {
                cmd.addArg("--target");
                cmd.addArg(path + "/" + "install");
            }
        }
    } else {
        cmd.addArgs({"--build", CMakeToolManager::mappedFilePath(project, buildDirectory).path()});

        cmd.addArg("--target");
        cmd.addArgs(Utils::transform(m_buildTargets, [this](const QString &s) {
            if (s.isEmpty()) {
                if (RunConfiguration *rc = buildConfiguration()->activeRunConfiguration())
                    return rc->buildKey();
            }
            return s;
        }));

        // For the case when we have only one target to build, and this is an utility target
        // we don't need to do an "install" step when using staging
        auto isUtilityTarget = [bs, this]() -> bool {
            if (bs == nullptr)
                return false;

            if (m_buildTargets.size() != 1)
                return false;

            const QString targetName = m_buildTargets.front();
            if (specialTargets(bs->isMultiConfig()).contains(targetName))
                return false;

            const CMakeBuildTarget targetInfo
                = Utils::findOrDefault(bs->buildTargets(), [targetName](const CMakeBuildTarget &bt) {
                      return bt.title == targetName;
                  });
            return targetInfo.targetType == UtilityType;
        };

        if (useStaging() && !isUtilityTarget())
            cmd.addArg("install");
    }

    if (bs && bs->isMultiConfigReader()) {
        cmd.addArg("--config");
        if (m_configuration)
            cmd.addArg(*m_configuration);
        else
            cmd.addArg(bs->cmakeBuildType());
    }

    cmd.addArgs(cmakeArguments(), CommandLine::Raw);

    bool toolArgumentsSpecified = false;
    if (!toolArguments().isEmpty()) {
        cmd.addArg("--");
        cmd.addArgs(toolArguments(), CommandLine::Raw);
        toolArgumentsSpecified = true;
    }

    if (useiOSAutomaticProvisioningUpdates()) {
        // Only add the double dash if it wasn't added before.
        if (!toolArgumentsSpecified)
            cmd.addArg("--");
        cmd.addArgs("-allowProvisioningUpdates", CommandLine::Raw);
    }

    if (ninjaSubprojectClean) {
        if (!toolArgumentsSpecified)
            cmd.addArg("--");
        cmd.addArgs({"-t", "clean"});
    }

    return cmd;
}

QString CMakeBuildStep::cleanTarget() const
{
    return QString("clean");
}

QString CMakeBuildStep::allTarget() const
{
    return m_allTarget;
}

QString CMakeBuildStep::installTarget() const
{
    return m_installTarget;
}

QStringList CMakeBuildStep::specialTargets(bool allCapsTargets)
{
    if (!allCapsTargets)
        return {"all", "clean", "install", "install/strip", "package", "test"};
    else
        return {"ALL_BUILD", "clean", "INSTALL", "PACKAGE", "RUN_TESTS"};
}

QString CMakeBuildStep::activeRunConfigTarget() const
{
    RunConfiguration *rc = buildConfiguration()->activeRunConfiguration();
    return rc ? rc->buildKey() : QString();
}

void CMakeBuildStep::setBuildPreset(const QString &preset)
{
    m_buildPreset = preset;
}

QWidget *CMakeBuildStep::createConfigWidget()
{
    auto updateDetails = [this] {
        const bool haveCleanTarget = m_buildTargets.contains(cleanTarget());
        useStaging.setEnabled(!haveCleanTarget);
        if (useStaging() && haveCleanTarget)
            useStaging.setValue(false);

        ProcessParameters param;
        setupProcessParameters(&param);
        param.setCommandLine(cmakeCommand());

        QString summaryText = param.summary(displayName());

        stagingDir.setEnabled(useStaging());
        if (useStaging()) {
            //: Stage (for installation) at <staging_dir> for <installation_dir>
            summaryText.append(
                "; "
                + Tr::tr("Stage at %2 for %3").arg(stagingDir().path(), currentInstallPrefix()));
        }

        if (!m_buildPreset.isEmpty()) {
            const CMakeProject *cp = static_cast<const CMakeProject *>(project());

            const auto buildPresets = cp->presetsData().buildPresets;
            const PresetsDetails::BuildPreset preset
                = Utils::findOrDefault(buildPresets, [this](const PresetsDetails::BuildPreset &bp) {
                      return bp.name == m_buildPreset;
                  });

            const QString presetDisplayName = preset.displayName ? *preset.displayName
                                                                 : preset.name;
            if (!presetDisplayName.isEmpty())
                summaryText.append(QString("<br><b>Preset</b>: %1").arg(presetDisplayName));
        }

        setSummaryText(summaryText);
    };

    setDisplayName(Tr::tr("Build", "ConfigWidget display name."));

    auto buildTargetsView = new QTreeView;
    buildTargetsView->setMinimumHeight(200);
    buildTargetsView->setModel(&m_buildTargetModel);
    buildTargetsView->setRootIsDecorated(false);
    buildTargetsView->setHeaderHidden(true);

    auto frame = ItemViewFind::createSearchableWrapper(buildTargetsView,
                                                       ItemViewFind::LightColored);

    auto createAndAddEnvironmentWidgets = [this](Layouting::Form &builder) {
        auto clearBox = new QCheckBox(Tr::tr("Clear system environment"));
        clearBox->setChecked(useClearEnvironment());

        auto envWidget = new EnvironmentWidget(nullptr, EnvironmentWidget::TypeLocal, clearBox);
        envWidget->setBaseEnvironment(baseEnvironment());
        envWidget->setBaseEnvironmentText(baseEnvironmentText());
        envWidget->setChanges(userEnvironmentChanges());
        if (const IDeviceConstPtr &dev = BuildDeviceKitAspect::device(kit()))
            envWidget->setBrowseHint(dev->rootPath());

        connect(envWidget, &EnvironmentWidget::userChangesChanged, this, [this, envWidget] {
            setUserEnvironmentChanges(envWidget->changes());
        });

        connect(clearBox, &QAbstractButton::toggled, this, [this, envWidget](bool checked) {
            setUseClearEnvironment(checked);
            envWidget->setBaseEnvironment(baseEnvironment());
            envWidget->setBaseEnvironmentText(baseEnvironmentText());
        });

        connect(this, &CMakeBuildStep::environmentChanged, this, [this, envWidget] {
            envWidget->setBaseEnvironment(baseEnvironment());
            envWidget->setBaseEnvironmentText(baseEnvironmentText());
        });

        builder.addRow({clearBox});
        builder.addRow({envWidget});
    };

    Layouting::Form builder;
    builder.addRow({cmakeArguments});
    builder.addRow({toolArguments});
    builder.addRow({useStaging});
    builder.addRow({Layouting::empty, stagingDir});
    builder.addRow({useiOSAutomaticProvisioningUpdates});

    builder.addRow({new QLabel(Tr::tr("Targets:")), frame});

    if (!isCleanStep() && !m_buildPreset.isEmpty())
        createAndAddEnvironmentWidgets(builder);

    builder.setNoMargins();
    auto widget = builder.emerge();

    updateDetails();

    cmakeArguments.addOnChanged(this, updateDetails);
    toolArguments.addOnChanged(this, updateDetails);
    useStaging.addOnChanged(this, updateDetails);
    stagingDir.addOnChanged(this, updateDetails);
    useiOSAutomaticProvisioningUpdates.addOnChanged(this, updateDetails);

    connect(buildConfiguration(), &BuildConfiguration::environmentChanged, this, updateDetails);
    connect(this, &CMakeBuildStep::buildTargetsChanged, widget, updateDetails);

    return widget;
}

void CMakeBuildStep::recreateBuildTargetsModel()
{
    auto addItem = [this](const QString &target, bool special = false) {
        auto item = new CMakeTargetItem(target, this, special);
        m_buildTargetModel.rootItem()->appendChild(item);
    };

    m_buildTargetModel.clear();

    auto bs = qobject_cast<CMakeBuildSystem *>(buildSystem());
    QStringList targetList = bs ? bs->buildTargetTitles() : QStringList();

    bool usesAllCapsTargets = bs ? bs->usesAllCapsTargets() : false;
    if (usesAllCapsTargets) {
        m_allTarget = "ALL_BUILD";
        m_installTarget = "INSTALL";

        int idx = m_buildTargets.indexOf(QString("all"));
        if (idx != -1)
            m_buildTargets[idx] = QString("ALL_BUILD");
        idx = m_buildTargets.indexOf(QString("install"));
        if (idx != -1)
            m_buildTargets[idx] = QString("INSTALL");
    }
    targetList.removeDuplicates();

    addItem(QString(), true);

    // Remove the targets that do not exist in the build system
    // This can result when selected targets get renamed
    if (!targetList.empty()) {
        Utils::erase(m_buildTargets, [targetList](const QString &bt) {
            return !bt.isEmpty() /* "current executable" */ && !targetList.contains(bt);
        });
        if (m_buildTargets.empty())
            m_buildTargets.push_back(m_allTarget);
    }

    for (const QString &buildTarget : std::as_const(targetList))
        addItem(buildTarget, specialTargets(usesAllCapsTargets).contains(buildTarget));

    updateBuildTargetsModel();
}

void CMakeBuildStep::updateBuildTargetsModel()
{
    emit m_buildTargetModel.layoutChanged();
    emit buildTargetsChanged();
}

void CMakeBuildStep::setConfiguration(const QString &configuration)
{
    m_configuration = configuration;
}

void CMakeBuildStep::setToolArguments(const QStringList &nativeToolArguments)
{
    toolArguments.setValue(nativeToolArguments.join(" "));
}

void CMakeBuildStep::setCMakeArguments(const QStringList &cmakeArgs)
{
    cmakeArguments.setValue(cmakeArgs.join(" "));
}

Environment CMakeBuildStep::environment() const
{
    return m_environment;
}

void CMakeBuildStep::setUserEnvironmentChanges(const EnvironmentChanges &diff)
{
    if (m_userEnvironmentChanges == diff)
        return;
    m_userEnvironmentChanges = diff;
    updateAndEmitEnvironmentChanged();
}

EnvironmentChanges CMakeBuildStep::userEnvironmentChanges() const
{
    return m_userEnvironmentChanges;
}

bool CMakeBuildStep::useClearEnvironment() const
{
    return m_clearSystemEnvironment;
}

void CMakeBuildStep::setUseClearEnvironment(bool b)
{
    if (useClearEnvironment() == b)
        return;
    m_clearSystemEnvironment = b;
    updateAndEmitEnvironmentChanged();
}

void CMakeBuildStep::updateAndEmitEnvironmentChanged()
{
    Environment env = baseEnvironment();
    userEnvironmentChanges().modifyEnvironment(env, macroExpander());
    if (env == m_environment)
        return;
    m_environment = env;
    emit environmentChanged();
}

Environment CMakeBuildStep::baseEnvironment() const
{
    const IDevice::ConstPtr devicePtr = BuildDeviceKitAspect::device(kit());
    Environment result;
    if (!useClearEnvironment())
        result = devicePtr ? devicePtr->systemEnvironment() : Environment::systemEnvironment();
    else
        result = Environment::emptyComplete(devicePtr ? devicePtr->osType() : HostOsInfo::hostOs());
    if (buildConfiguration())
        buildConfiguration()->addToEnvironment(result);
    kit()->addToBuildEnvironment(result);
    project()->additionalEnvironment().modifyEnvironment(result, macroExpander());
    return result;
}

QString CMakeBuildStep::baseEnvironmentText() const
{
    if (useClearEnvironment())
        return Tr::tr("Clean Environment");
    else
        return Tr::tr("System Environment");
}

QString CMakeBuildStep::currentInstallPrefix() const
{
    auto bs = qobject_cast<CMakeBuildSystem *>(buildSystem());
    QTC_ASSERT(bs, return {});
    const CMakeConfig config = bs->configurationFromCMake();
    return QString::fromUtf8(config.valueOf("CMAKE_INSTALL_PREFIX"));
}

FilePath CMakeBuildStep::cmakeExecutable() const
{
    return CMakeKitAspect::cmakeExecutable(kit());
}

FilePath CMakeBuildStep::stagingRoot() const
{
    return cmakeExecutable().withNewPath(stagingDir().path());
}

/*!
    Reads the \c install_manifest.txt that CMake writes into the top-level build
    directory whenever the complete project is installed. Installing a subdirectory
    does not write it.
*/
std::optional<FilePaths> CMakeBuildStep::readInstallManifest() const
{
    const FilePath manifestFile = buildDirectory().pathAppended("install_manifest.txt");
    if (!manifestFile.exists())
        return {};
    const Result<QByteArray> contents = manifestFile.fileContents();
    if (!contents)
        return {};
    FilePaths files;
    // The manifest lists the installed files without DESTDIR. CMake drops the drive
    // letter when prepending DESTDIR to an absolute Windows path.
    const FilePath root = stagingRoot();
    const QByteArrayList lines = contents->split('\n');
    for (const QByteArray &line : lines) {
        QString path = QString::fromUtf8(line);
        if (path.endsWith('\r'))
            path.chop(1);
        if (path.size() >= 2 && path.at(1) == ':')
            path = path.mid(2);
        if (!path.isEmpty())
            files.append(root.pathAppended(path));
    }
    return files;
}

/*!
    Removes files from the staging directory that the previous complete installation
    put there but the current one did not, so they are not deployed anymore.
    Files that are still installed are kept untouched, so that CMake can skip them
    when installing next time.

    If the build did not install the complete project, the manifest is unchanged and
    nothing is removed.
*/
void CMakeBuildStep::removeStaleStagedFiles(const FilePaths &previousManifest)
{
    const std::optional<FilePaths> currentManifest = readInstallManifest();
    if (!currentManifest)
        return;
    const QSet<FilePath> currentFiles(currentManifest->cbegin(), currentManifest->cend());

    const FilePath root = stagingRoot();
    int removedCount = 0;
    for (const FilePath &file : previousManifest) {
        if (currentFiles.contains(file) || !file.isChildOf(root))
            continue;
        if (const Result<> res = file.removeFile(); !res) {
            if (file.exists()) {
                emit addOutput(Tr::tr("Could not remove \"%1\" from the staging directory: %2")
                                   .arg(file.toUserOutput(), res.error()),
                               OutputFormat::ErrorMessage);
            }
            continue;
        }
        ++removedCount;
        for (FilePath dir = file.parentDir(); dir.isChildOf(root); dir = dir.parentDir()) {
            const FilePaths entries = dir.dirEntries(
                DirFilterFlag::AllEntries | DirFilterFlag::Hidden | DirFilterFlag::System
                | DirFilterFlag::NoDotAndDotDot);
            if (!entries.isEmpty() || !dir.removeRecursively())
                break;
        }
    }
    if (removedCount > 0) {
        emit addOutput(Tr::tr("Removed %n file(s) from the staging directory that are no longer "
                              "installed.",
                              nullptr,
                              removedCount),
                       OutputFormat::NormalMessage);
    }
}

void CMakeBuildStep::updateDeploymentData()
{
    if (!useStaging()) {
        // Nothing has been staged to list, so what the parse read off the install rules
        // stands. Emptying the deployment instead would leave a deploy configuration with
        // nothing to upload: the step that installs the project to get a complete list is
        // added only while deployment knowledge is Bad, which the rules may well have
        // lifted.
        auto bs = qobject_cast<CMakeBuildSystem *>(buildSystem());
        QTC_ASSERT(bs, return);
        bs->updateDeploymentData();
        return;
    }

    QString install = currentInstallPrefix();
    FilePath rootDir = stagingRoot();
    Q_UNUSED(install)

    DeploymentData deploymentData;
    deploymentData.setLocalInstallRoot(rootDir);

    IDeviceConstPtr runDevice = RunDeviceKitAspect::device(buildSystem()->kit());

    if (!runDevice)
        return;

    const auto appFileNames = transform<QSet<QString>>(buildSystem()->applicationTargets(),
           [](const BuildTargetInfo &appTarget) { return appTarget.targetFilePath.fileName(); });

    auto handleFile =
        [&appFileNames, rootDir, &deploymentData, runDevice](const FilePath &filePath) {
            const DeployableFile::Type type = appFileNames.contains(filePath.fileName())
                                                  ? DeployableFile::TypeExecutable
                                                  : DeployableFile::TypeNormal;

            QString targetDirPath = filePath.parentDir().relativePathFromDir(rootDir);

            const FilePath targetDir = runDevice->rootPath().pathAppended(targetDirPath);
            deploymentData.addFile(filePath, targetDir.nativePath(), type);
            return IterationPolicy::Continue;
        };

    rootDir.iterateDirectory(handleFile,
                             {{}, DirFilterFlag::Files | DirFilterFlag::Hidden, DirIteratorFlag::Subdirectories});

    buildSystem()->setDeploymentData(deploymentData);
}

// CMakeBuildStepFactory

class CMakeBuildStepFactory final : public BuildStepFactory
{
public:
    CMakeBuildStepFactory()
    {
        registerStep<CMakeBuildStep>(Constants::CMAKE_BUILD_STEP_ID);
        setDisplayName(Tr::tr("CMake Build", "Display name for CMakeProjectManager::CMakeBuildStep id."));
        setSupportedProjectType(Constants::CMAKE_PROJECT_ID);
    }
};

void setupCMakeBuildStep()
{
    static CMakeBuildStepFactory theCMakeBuildStepFactory;
}

} // CMakeProjectManager::Internal

#include <cmakebuildstep.moc>
