#ifndef TOOLS_NO_ERROR_DIALOGS_H
#define TOOLS_NO_ERROR_DIALOGS_H

// Command-line programs (RouteBoard, the tests) must never stop at a dialog:
// on Windows, Debug builds report failed assertions in a message box and a
// crash can bring up Windows Error Reporting. Both would hang an unattended
// run (CI, scripts). This sends them to stderr and exits instead. No-op elsewhere.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#endif

inline void DisableErrorDialogs()
{
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
    // Checked iterators and other invalid-parameter errors: report and stop.
    _set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
        std::fputs("fatal: invalid parameter (e.g. a vector index out of range)\n", stderr);
        std::fflush(stderr);
        std::_Exit(134);
    });
#endif
}

#endif // TOOLS_NO_ERROR_DIALOGS_H
