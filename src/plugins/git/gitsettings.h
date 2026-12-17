// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <vcsbase/vcsbaseclientsettings.h>

namespace Git::Internal {

enum CommitType
{
    SimpleCommit,
    AmendCommit,
    FixupCommit
};

enum BlameGutterField { BlameHash = 1, BlameAuthor = 2, BlameDate = 4, BlameSubject = 8 };

// Todo: Add user name and password?
class GitSettings final : public VcsBase::VcsBaseSettings
{
public:
    GitSettings();

    Utils::BoolAspect useInternalMergeTool{this};
    Utils::BoolAspect useInlineDiffEditor{this};
    Utils::BoolAspect pullRebase{this};
    Utils::BoolAspect rebaseMerges{this};
    Utils::BoolAspect updateRefs{this};
    Utils::BoolAspect showTags{this};
    Utils::BoolAspect omitAnnotationPath{this};
    Utils::BoolAspect omitAnnotationAuthor{this};
    Utils::BoolAspect omitAnnotationDate{this};
    Utils::BoolAspect ignoreSpaceChangesInDiff{this};
    Utils::BoolAspect ignoreSpaceChangesInBlame{this};
    Utils::IntegerAspect blameMoveDetection{this};
    Utils::BoolAspect blameSyntaxHighlighting{this};
    Utils::BoolAspect diffPatience{this};
    Utils::BoolAspect winSetHomeEnvironment{this};
    Utils::StringAspect gitkOptions{this};
    Utils::BoolAspect logDiff{this};
    Utils::FilePathAspect repositoryBrowserCmd{this};
    Utils::BoolAspect graphLog{this};
    Utils::BoolAspect allBranches{this};
    Utils::BoolAspect firstParent{this};
    Utils::BoolAspect followRenames{this};
    Utils::IntegerAspect lastResetIndex{this};
    Utils::BoolAspect refLogShowDate{this};
    Utils::IntegerAspect blameGutterFields{this};
    Utils::BoolAspect blameGutterHeatmap{this};
    Utils::BoolAspect blameGutterHeatmapOnly{this};
    Utils::BoolAspect instantBlame{this};
    Utils::BoolAspect instantBlameIgnoreSpaceChanges{this};
    Utils::BoolAspect instantBlameIgnoreLineMoves{this};
    Utils::BoolAspect instantBlameShowSubject{this};

    mutable Utils::FilePath resolvedBinPath;
    mutable bool tryResolve = true;

    Utils::Result<Utils::FilePath> gitExecutable() const;

    static QString trIgnoreWhitespaceChanges();
    static QString trIgnoreLineMoves();
};

GitSettings &settings();

} // Git::Internal
