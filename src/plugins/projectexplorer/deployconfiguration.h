// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "projectexplorer_export.h"

#include "buildsteplist.h"
#include "deploymentdata.h"
#include "projectconfiguration.h"

namespace ProjectExplorer {

class BuildConfiguration;
class BuildStepList;
class BuildSystem;
class Target;
class DeployConfigurationFactory;

class PROJECTEXPLORER_EXPORT DeployConfiguration final : public ProjectConfiguration
{
    Q_OBJECT

private:
    friend class DeployConfigurationFactory;
    explicit DeployConfiguration(BuildConfiguration *bc, Utils::Id id);

public:
    ~DeployConfiguration() override = default;

    BuildStepList *stepList();
    const BuildStepList *stepList() const;

    QWidget *createConfigWidget();

    void fromMap(const Utils::Store &map) override;
    void toMap(Utils::Store &map) const override;

    bool isActive() const;

    bool usesCustomDeploymentData() const { return m_usesCustomDeploymentData; }
    void setUseCustomDeploymentData(bool enabled);

    DeploymentData customDeploymentData() const { return m_customDeploymentData; }
    void setCustomDeploymentData(const DeploymentData &data);

    BuildConfiguration *buildConfiguration() const { return m_buildConfiguration; }
    BuildSystem *buildSystem() const;

private:
    BuildConfiguration * const m_buildConfiguration;
    BuildStepList m_stepList;
    using WidgetCreator = std::function<QWidget *(DeployConfiguration *)>;
    WidgetCreator m_configWidgetCreator;
    DeploymentData m_customDeploymentData;
    bool m_usesCustomDeploymentData = false;
};

class PROJECTEXPLORER_EXPORT DeployConfigurationFactory
{
public:
    DeployConfigurationFactory();
    DeployConfigurationFactory(const DeployConfigurationFactory &) = delete;
    DeployConfigurationFactory operator=(const DeployConfigurationFactory &) = delete;
    virtual ~DeployConfigurationFactory();

    // return possible addition to a target, invalid if there is none
    Utils::Id creationId() const;
    // the name to display to the user
    QString defaultDisplayName() const;

    DeployConfiguration *create(BuildConfiguration *bc);

    static const QList<DeployConfigurationFactory *> find(Target *parent);
    static DeployConfiguration *restore(BuildConfiguration *bc, const Utils::Store &map);
    static DeployConfiguration *clone(BuildConfiguration *bc, const DeployConfiguration *dc);

    void addSupportedTargetDeviceType(Utils::Id id);
    QList<Utils::Id> supportedTargetDeviceTypes() const;
    void setDefaultDisplayName(const QString &defaultDisplayName);
    void setSupportedProjectType(Utils::Id id);
    Utils::Id supportedProjectType() const;

    // Step is only added if condition is not set, or returns true when called.
    void addInitialStep(
        Utils::Id stepId, const std::function<bool(BuildConfiguration *)> &condition = {});

    bool canHandle(ProjectExplorer::Target *target) const;

    using IsPreferred = std::function<bool(BuildConfiguration *)>;
    void setIsPreferred(const IsPreferred &isPreferred);
    bool isPreferred(BuildConfiguration *bc) const;

    void setConfigWidgetCreator(const DeployConfiguration::WidgetCreator &configWidgetCreator);
    void setUseDeploymentDataView();

    using PostRestore = std::function<void(DeployConfiguration *dc, const Utils::Store &)>;
    void setPostRestore(const PostRestore &postRestore) {  m_postRestore = postRestore; }
    PostRestore postRestore() const { return m_postRestore; }

protected:
    using DeployConfigurationCreator = std::function<DeployConfiguration *(Target *)>;
    void setConfigBaseId(Utils::Id deployConfigBaseId);

private:
    DeployConfiguration *createDeployConfiguration(BuildConfiguration *bc);
    Utils::Id m_deployConfigBaseId;
    Utils::Id m_supportedProjectType;
    QList<Utils::Id> m_supportedTargetDeviceTypes;
    QList<BuildStepList::StepCreationInfo> m_initialSteps;
    QString m_defaultDisplayName;
    DeployConfiguration::WidgetCreator m_configWidgetCreator;
    PostRestore m_postRestore;
};

} // namespace ProjectExplorer
