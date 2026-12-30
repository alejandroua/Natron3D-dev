/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpPlatform.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QThread>

#include <string>
#include <vector>

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <csignal>
#  include <unistd.h>
#endif

NATRON_NAMESPACE_ENTER

namespace McpPlatform {

bool
isProcessAlive(qint64 pid)
{
    if (pid <= 0) {
        return false;
    }
#ifdef Q_OS_WIN
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) {
        return false;
    }
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
#else
    if ( kill((pid_t)pid, 0) == 0 ) {
        return true;
    }
    return errno == EPERM;
#endif
}

bool
terminateProcess(qint64 pid, int timeoutMs)
{
    if (pid <= 0 || !isProcessAlive(pid)) {
        return true;
    }
#ifdef Q_OS_WIN
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) {
        return !isProcessAlive(pid);
    }
    TerminateProcess(h, 1);
    const DWORD wait = WaitForSingleObject(h, (DWORD)(timeoutMs > 0 ? timeoutMs : 0));
    CloseHandle(h);
    return wait == WAIT_OBJECT_0 || !isProcessAlive(pid);
#else
    kill((pid_t)pid, SIGTERM);
    QElapsedTimer t;
    t.start();
    while ( t.elapsed() < timeoutMs ) {
        if ( !isProcessAlive(pid) ) {
            return true;
        }
        QThread::msleep(50);
    }
    kill((pid_t)pid, SIGKILL);
    t.restart();
    while ( t.elapsed() < 1000 ) {
        if ( !isProcessAlive(pid) ) {
            return true;
        }
        QThread::msleep(20);
    }
    return !isProcessAlive(pid);
#endif
}

qint64
spawnDetached(const QString& program, const QStringList& args, const QString& workingDir)
{
#ifdef Q_OS_WIN
    // Spawn without inheriting handles: QProcess::startDetached lets the child
    // inherit the parent's stdio pipes (if any), which can keep an external
    // caller's pipe open after the GUI exits.
    QString cmdLine;
    cmdLine += QLatin1Char('"');
    cmdLine += program;
    cmdLine += QLatin1Char('"');
    for (int i = 0; i < args.size(); ++i) {
        QString a = args.at(i);
        a.replace(QLatin1Char('"'), QString::fromUtf8("\\\""));
        cmdLine += QLatin1Char(' ');
        cmdLine += QLatin1Char('"');
        cmdLine += a;
        cmdLine += QLatin1Char('"');
    }
    std::vector<wchar_t> cmdBuf( (size_t)cmdLine.size() + 1, L'\0' );
    cmdLine.toWCharArray(&cmdBuf[0]);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const std::wstring exeW = program.toStdWString();
    const std::wstring dirW = workingDir.toStdWString();
    const DWORD flags = CREATE_NEW_PROCESS_GROUP;
    const BOOL ok = CreateProcessW(exeW.c_str(), &cmdBuf[0], 0, 0, FALSE, flags, 0,
                                   dirW.empty() ? 0 : dirW.c_str(), &si, &pi);
    if (!ok) {
        return -1;
    }
    const qint64 pid = (qint64)pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
#else
    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    proc.setWorkingDirectory(workingDir);
    proc.setStandardInputFile( QProcess::nullDevice() );
    proc.setStandardOutputFile( QProcess::nullDevice() );
    proc.setStandardErrorFile( QProcess::nullDevice() );
    qint64 pid = -1;
    if ( !proc.startDetached(&pid) ) {
        return -1;
    }
    return pid;
#endif
}

} // namespace McpPlatform

NATRON_NAMESPACE_EXIT
