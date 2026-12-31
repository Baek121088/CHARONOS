# Known Issues (1.2.9)

## plugin_python_test / plugin_manager_ui_test hang under offscreen
- Symptom: with `QT_QPA_PLATFORM=offscreen`, both tests print nothing and never exit (waited 120 s / 300 s).
- The hung `plugin_python_test` process is idle (about 0.05 s CPU in 20 s) and has not loaded the Python DLL.
- The same hang occurs with the 1.2.7 binary (`1.2.7/build-plugin/plugin_python_test.exe`), so it is not a 1.2.8 regression.
- Status: root cause not investigated (decision: stop tracing). Real GUI load of official plugins is verified separately by the lead developer.
- Environment: Windows 11, Python 3.14, Qt offscreen platform.
