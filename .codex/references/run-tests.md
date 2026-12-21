# DAL Full-Suite Test Reference

Start in the repository root. The initial redirection creates a
fresh `test_output.txt` for the selected platform.

## Windows

In Command Prompt, `--full-tests` includes the examples and slow qualification
cases. CTest excludes the `benchmark` label.

```bat
build_windows.bat --full-tests > test_output.txt 2>&1
```

## Linux

The build script runs CTest with `-LE "benchmark|examples"`. For full
non-benchmark coverage, run the enabled example tests from the same build
tree after the script succeeds. The `examples` label expression matches both
`examples` and `examples_slow`.

```bash
build_dir=${DAL_BUILD_DIR:-build/${BUILD_TYPE:-Release}-linux}
bash ./build_linux.sh > test_output.txt 2>&1 &&
    ctest --test-dir "$build_dir" -L examples -LE benchmark --output-on-failure >> test_output.txt 2>&1
```

## Python bindings

For Python-facing changes, include the bindings in the workspace build.
On Linux, use `bash ./build_linux.sh --full` in the sequence above. With
`DAL_PYTHON_BUILD_TESTS=ON`, its CTest pass already runs `dal_python_pytest`.
To run that suite alone on an existing build, use the configured interpreter
and package through CTest. The [test launcher](../../dal-python/tests/run_build_pytest.py)
keeps editable installs from shadowing the built extension.

```bash
build_dir=${DAL_BUILD_DIR:-build/${BUILD_TYPE:-Release}-linux}
DAL_NUM_THREADS=4 ctest --test-dir "$build_dir" -R '^dal_python_pytest$' --no-tests=error --output-on-failure
```

For standalone tests against a staged install, run `./run_tests.sh --python 3.9`
or `.\run_tests.ps1 -Python 3.9` from `dal-python/`. See the
[Python guide](../../dal-python/README.md).

## Requirements

Check the command exit status and report the fresh CTest summary for each
pass from `test_output.txt`. A passing summary has the form

```text
100% tests passed, 0 tests failed out of <N>
```

Here `<N>` is the number of CTest entries selected for the active configuration,
including discovered Google Test cases, configuration checks, and enabled example
smoke tests. Do not pin a historical count: selected entries vary with build options,
labels, and platform. If an entry fails, CTest names it and
`--output-on-failure` prints its diagnostics.
