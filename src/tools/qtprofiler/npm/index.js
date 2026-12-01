// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

'use strict';

const fs = require('fs');
const path = require('path');

const directory = path.join(__dirname, 'dist');

// The headless recorder is a native executable, shipped in a package of its own for
// each platform (@qtproject/qtprofiler-cli-<platform>-<arch>, named as Node reports
// them). They are optional dependencies, so only the matching one gets installed.
function cliPath(platform = process.platform, arch = process.arch) {
    const name = platform === 'win32' ? 'qtprofiler-cli.exe' : 'qtprofiler-cli';
    try {
        const manifest = require.resolve(`@qtproject/qtprofiler-cli-${platform}-${arch}/package.json`);
        const file = path.join(path.dirname(manifest), name);
        return fs.existsSync(file) ? file : null;
    } catch (error) {
        return null;
    }
}

module.exports = {
    directory,
    files: {
        loader: path.join(directory, 'qtloader.js'),
        script: path.join(directory, 'qtprofiler.js'),
        wasm: path.join(directory, 'qtprofiler.wasm'),
        html: path.join(directory, 'qtprofiler.html'),
    },
    cliPath,
};
