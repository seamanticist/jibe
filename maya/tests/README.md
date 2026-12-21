# maya tests: host-only cases

Most tests run anywhere. These need a real pty, so they fail or skip inside a sandbox that blocks ptys (jibe's own included); run them on the host:

- `test_terminal_restore`, `test_shared_host`, `ctrl_c_test`, `host_pty_test`

`host_pty_test` reads the screen through the Python terminal emulator pyte. Without pyte it exits 77 and ctest reports it as **Skipped**, which is not a pass. To run it without a system-wide install:

```
python3 -m venv /tmp/venv_pyte && /tmp/venv_pyte/bin/pip install -q pyte
/tmp/venv_pyte/bin/python tests/host_pty_test.py <build>/host_probe
```

Want: `host_pty_test: ok` and exit 0.
