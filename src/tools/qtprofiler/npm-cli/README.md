# @qtproject/qtprofiler-cli-*

The `qtprofiler-cli` headless recorder for one platform, named in the package
name (`linux-x64`, `linux-arm64`, `darwin-arm64`, `darwin-x64`, `win32-arm64`, `win32-x64`).
Do not install it directly: `@qtproject/qtprofiler-wasm` depends on all of
them as optional dependencies, so npm installs only the one that matches the
machine, and its `cliPath()` finds it.

The name, version, `os` and `cpu` fields are set when the package is packed;
see `.github/workflows/qtprofiler_wasm.yml`.
