/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// natron-mcp: optional standalone stdio <-> HTTP shim for MCP clients that
// can only launch a subprocess speaking MCP over stdin/stdout.
//
// It contains NO tool implementations and does not link against
// NatronEngine. Each request received on stdin is forwarded to the built-in
// MCP Streamable HTTP endpoint of a running Natron GUI instance:
//
//   MCP client (stdio)  <->  natron-mcp  <->  http://127.0.0.1:<port>/mcp
//
// On Windows it also provides an OS-level modal-dialog fallback for
// session_modal_status / session_modal_dismiss when the in-process server
// cannot answer (hard-wedged GUI).

#include <QtGlobal>

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <io.h>
#  include <fcntl.h>
#else
#  include <cerrno>
#  include <csignal>
#  include <unistd.h>
#endif

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QSet>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVector>

#include <cstring>
#include <iostream>
#include <string>

#if defined(Q_OS_MACOS)
#  include <ApplicationServices/ApplicationServices.h>
#  include <CoreGraphics/CoreGraphics.h>
#endif

#if defined(Q_OS_LINUX) && defined(NATRON_MCP_HAVE_X11)
#  include <X11/Xlib.h>
#  include <X11/Xatom.h>
#  include <X11/Xutil.h>
#endif

namespace {

const char* kOrgName = "INRIA";
const char* kAppName = "Natron";

// ---------------------------------------------------------------------------
// small process / registry helpers (kept local so the shim links only QtCore
// and QtNetwork)
// ---------------------------------------------------------------------------

// Starts a detached GUI process without inheriting any of our handles. On
// Windows this matters: CreateProcess with bInheritHandles=TRUE (QProcess
// startDetached) lets the spawned GUI inherit the shim's stdout pipe, which
// keeps the MCP client's pipe open after the shim exits.
qint64
spawnDetachedNoInherit(const QString& exe, const QString& workingDir)
{
#ifdef Q_OS_WIN
    const QString nativeExe = QDir::toNativeSeparators(exe);
    const QString nativeDir = QDir::toNativeSeparators(workingDir);
    QString cmdLine = QLatin1Char('"') + nativeExe + QLatin1Char('"');
    std::wstring cmdW = cmdLine.toStdWString();
    const std::wstring exeW = nativeExe.toStdWString();
    const std::wstring dirW = nativeDir.toStdWString();
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const DWORD flags = CREATE_NEW_PROCESS_GROUP;
    const BOOL ok = CreateProcessW(exeW.c_str(), &cmdW[0], 0, 0, FALSE, flags, 0,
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
    proc.setProgram(exe);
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

bool
processAlive(qint64 pid)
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

QString
registryDirPath()
{
    const QByteArray env = qgetenv("NATRON_MCP_HOME");
    if ( !env.isEmpty() ) {
        return QString::fromLocal8Bit(env);
    }
    return QDir::homePath() + QString::fromUtf8("/.Natron/natron-mcp");
}

QString
registryFilePath()
{
    return registryDirPath() + QString::fromUtf8("/running.json");
}

QJsonArray
readRegistrySessions()
{
    QFile f( registryFilePath() );
    if ( !f.open(QIODevice::ReadOnly) ) {
        return QJsonArray();
    }
    const QByteArray data = f.readAll();
    f.close();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return QJsonArray();
    }
    return doc.object().value(QString::fromUtf8("sessions")).toArray();
}

QString
readSettingsToken()
{
    QSettings settings( QString::fromLatin1(kOrgName), QString::fromLatin1(kAppName) );
    return settings.value( QString::fromLatin1("mcpAuthToken") ).toString();
}

QString
envValue(const char* name)
{
    const QByteArray v = qgetenv(name);
    return QString::fromLocal8Bit(v);
}

QJsonObject
jsonRpcError(const QJsonValue& id, int code, const QString& message)
{
    QJsonObject err;
    err.insert(QString::fromUtf8("code"), code);
    err.insert(QString::fromUtf8("message"), message);
    QJsonObject resp;
    resp.insert(QString::fromUtf8("jsonrpc"), QString::fromUtf8("2.0"));
    resp.insert(QString::fromUtf8("id"), (id.isUndefined() || id.isNull()) ? QJsonValue(QJsonValue::Null) : id);
    resp.insert(QString::fromUtf8("error"), err);
    return resp;
}

QByteArray
compact(const QJsonDocument& doc)
{
    return doc.toJson(QJsonDocument::Compact);
}

QByteArray
compact(const QJsonObject& obj)
{
    return compact( QJsonDocument(obj) );
}

QJsonObject
toolResultObject(const QJsonObject& data, bool isError)
{
    QJsonObject res;
    QJsonArray content;
    QJsonObject item;
    item.insert(QString::fromUtf8("type"), QString::fromUtf8("text"));
    item.insert(QString::fromUtf8("text"), QString::fromUtf8( compact(data) ));
    content.append(item);
    res.insert(QString::fromUtf8("content"), content);
    res.insert(QString::fromUtf8("isError"), isError);
    if (!isError) {
        res.insert(QString::fromUtf8("structuredContent"), data);
    }
    return res;
}

bool
docHasRequestIds(const QJsonDocument& doc)
{
    if ( doc.isObject() ) {
        return doc.object().contains( QString::fromUtf8("id") );
    }
    if ( doc.isArray() ) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < arr.size(); ++i) {
            if ( arr.at(i).isObject() && arr.at(i).toObject().contains( QString::fromUtf8("id") ) ) {
                return true;
            }
        }
    }
    return false;
}

QByteArray
errorForDoc(const QJsonDocument& req, int code, const QString& message)
{
    if ( req.isObject() ) {
        const QJsonObject o = req.object();
        if ( !o.contains( QString::fromUtf8("id") ) ) {
            return QByteArray(); // notification: no response
        }
        return compact( jsonRpcError( o.value( QString::fromUtf8("id") ), code, message ) );
    }
    if ( req.isArray() ) {
        QJsonArray out;
        const QJsonArray arr = req.array();
        for (int i = 0; i < arr.size(); ++i) {
            if ( arr.at(i).isObject() ) {
                const QJsonObject o = arr.at(i).toObject();
                if ( o.contains( QString::fromUtf8("id") ) ) {
                    out.append( jsonRpcError( o.value( QString::fromUtf8("id") ), code, message ) );
                }
            }
        }
        if ( out.isEmpty() ) {
            return QByteArray();
        }
        return compact( QJsonDocument(out) );
    }
    // invalid document (treated as a single request with a null id)
    return compact( jsonRpcError( QJsonValue(QJsonValue::Null), code, message ) );
}

// ---------------------------------------------------------------------------
// Windows OS-level modal dialog inspection / dismissal (mirror of the old
// Python modal_windows.py fallback). On non-Windows platforms the functions
// return the same "supported: false" payload as before.
// ---------------------------------------------------------------------------

#ifdef Q_OS_WIN

struct WinButton
{
    HWND hwnd;
    QString text;
};

struct WinInfo
{
    HWND hwnd;
    QString title;
    QString cls;
    int w;
    int h;
    QVector<WinButton> buttons;
    QStringList buttonTexts;
};

QString
windowText(HWND hwnd)
{
    const int n = GetWindowTextLengthW(hwnd);
    if (n <= 0) {
        return QString();
    }
    std::wstring buf((size_t)n + 1, L'\0');
    const int got = GetWindowTextW(hwnd, &buf[0], n + 1);
    if (got <= 0) {
        return QString();
    }
    return QString::fromWCharArray(buf.c_str(), got);
}

QString
classNameOf(HWND hwnd)
{
    wchar_t buf[256];
    buf[0] = L'\0';
    GetClassNameW(hwnd, buf, 256);
    return QString::fromWCharArray(buf);
}

bool
getWindowSize(HWND hwnd, int* w, int* h)
{
    RECT rc;
    if ( !GetWindowRect(hwnd, &rc) ) {
        return false;
    }
    *w = (int)(rc.right - rc.left);
    *h = (int)(rc.bottom - rc.top);
    return true;
}

void
collectChildButtons(HWND parent, QVector<WinButton>* out, QStringList* texts)
{
    struct Ctx {
        QVector<WinButton>* out;
        QStringList* texts;
    } ctx = { out, texts };
    EnumChildWindows(parent, [](HWND child, LPARAM lp) -> BOOL {
        Ctx* c = reinterpret_cast<Ctx*>(lp);
        if ( IsWindowVisible(child) ) {
            const QString text = windowText(child);
            if ( !text.isEmpty() ) {
                WinButton b;
                b.hwnd = child;
                b.text = text;
                c->out->append(b);
                c->texts->append(text);
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
}

QVector<WinInfo>
listWindowsOfPid(qint64 pid)
{
    struct Ctx {
        DWORD pid;
        QVector<WinInfo>* out;
    } ctx = { (DWORD)pid, 0 };
    QVector<WinInfo> found;
    ctx.out = &found;

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        Ctx* c = reinterpret_cast<Ctx*>(lp);
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        if (owner != c->pid || !IsWindowVisible(hwnd)) {
            return TRUE;
        }
        const QString title = windowText(hwnd);
        const QString cls = classNameOf(hwnd);
        int w = 0, h = 0;
        const bool hasRect = getWindowSize(hwnd, &w, &h);
        if ( title.isEmpty() && !(hasRect && w > 0 && h > 0) ) {
            return TRUE;
        }
        WinInfo info;
        info.hwnd = hwnd;
        info.title = title;
        info.cls = cls;
        info.w = hasRect ? w : 0;
        info.h = hasRect ? h : 0;
        collectChildButtons(hwnd, &info.buttons, &info.buttonTexts);
        c->out->append(info);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return found;
}

bool
isMainWindow(const WinInfo& w)
{
    return (qint64)w.w * (qint64)w.h > (qint64)800 * 600;
}

QVector<WinInfo>
dialogCandidates(qint64 pid)
{
    const QVector<WinInfo> wins = listWindowsOfPid(pid);
    if ( wins.isEmpty() ) {
        return QVector<WinInfo>();
    }
    HWND mainHwnd = 0;
    for (int i = 0; i < wins.size(); ++i) {
        if ( isMainWindow(wins[i]) ) {
            mainHwnd = wins[i].hwnd;
            break;
        }
    }
    QVector<WinInfo> cands;
    for (int i = 0; i < wins.size(); ++i) {
        const WinInfo& w = wins[i];
        if ( w.hwnd == mainHwnd ) {
            continue;
        }
        if ( w.title.isEmpty() || w.w == 0 || w.w >= 1200 ) {
            continue;
        }
        cands.append(w);
    }
    return cands;
}

QJsonObject
osModalStatus(qint64 pid)
{
    QJsonObject out;
    out.insert(QString::fromUtf8("supported"), true);
    out.insert(QString::fromUtf8("pid"), (double)pid);
    const QVector<WinInfo> cands = dialogCandidates(pid);
    out.insert(QString::fromUtf8("modal_active"), !cands.isEmpty());
    QJsonArray wins;
    for (int i = 0; i < cands.size(); ++i) {
        const WinInfo& w = cands[i];
        QJsonObject o;
        o.insert(QString::fromUtf8("title"), w.title);
        o.insert(QString::fromUtf8("class"), w.cls);
        QJsonObject size;
        size.insert(QString::fromUtf8("w"), w.w);
        size.insert(QString::fromUtf8("h"), w.h);
        o.insert(QString::fromUtf8("size"), size);
        QJsonArray buttons;
        for (int b = 0; b < w.buttonTexts.size(); ++b) {
            buttons.append(w.buttonTexts[b]);
        }
        o.insert(QString::fromUtf8("buttons"), buttons);
        wins.append(o);
    }
    out.insert(QString::fromUtf8("windows"), wins);
    return out;
}

QJsonObject
osModalDismiss(qint64 pid, const QString& action, const QString& titleSub)
{
    QStringList keys;
    if (action == QLatin1String("discard")) {
        keys << QString::fromUtf8("discard") << QString::fromUtf8("don't save")
             << QString::fromUtf8("dont save") << QString::fromUtf8("no");
    } else if (action == QLatin1String("save")) {
        keys << QString::fromUtf8("save") << QString::fromUtf8("yes");
    } else if (action == QLatin1String("cancel")) {
        keys << QString::fromUtf8("cancel");
    } else if (action == QLatin1String("close")) {
        keys << QString::fromUtf8("close") << QString::fromUtf8("ok") << QString::fromUtf8("dismiss");
    }

    const QVector<WinInfo> cands = dialogCandidates(pid);
    if ( cands.isEmpty() ) {
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), false);
        return out;
    }
    const WinInfo* target = 0;
    if ( !titleSub.isEmpty() ) {
        const QString sub = titleSub.toLower();
        for (int i = 0; i < cands.size(); ++i) {
            if ( cands[i].title.toLower().contains(sub) ) {
                target = &cands[i];
                break;
            }
        }
        if (!target) {
            QJsonObject out;
            out.insert(QString::fromUtf8("dismissed"), false);
            out.insert(QString::fromUtf8("modal_active"), true);
            QJsonArray titles;
            for (int i = 0; i < cands.size(); ++i) {
                titles.append(cands[i].title);
            }
            out.insert(QString::fromUtf8("windows"), titles);
            out.insert(QString::fromUtf8("note"), QString::fromUtf8("no dialog title matches title_sub"));
            return out;
        }
    } else if (cands.size() == 1) {
        target = &cands[0];
    } else {
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), true);
        QJsonArray titles;
        for (int i = 0; i < cands.size(); ++i) {
            titles.append(cands[i].title);
        }
        out.insert(QString::fromUtf8("windows"), titles);
        out.insert(QString::fromUtf8("note"), QString::fromUtf8("multiple dialog windows; pass title_sub to pick one"));
        return out;
    }

    if ( action == QLatin1String("save") || action == QLatin1String("discard") ) {
        for (int i = 0; i < target->buttons.size(); ++i) {
            QString text = target->buttons[i].text;
            text.remove(QLatin1Char('&'));
            text = text.trimmed().toLower();
            if ( text.isEmpty() ) {
                continue;
            }
            if (action == QLatin1String("save")
                && ( text.contains(QString::fromUtf8("discard"))
                     || text.contains(QString::fromUtf8("don't"))
                     || text.contains(QString::fromUtf8("dont")) )) {
                continue;
            }
            bool match = false;
            for (int k = 0; k < keys.size(); ++k) {
                const QString kk = keys[k].toLower();
                if ( text == kk || text.contains(kk) ) {
                    match = true;
                    break;
                }
            }
            if ( match && PostMessageW(target->buttons[i].hwnd, BM_CLICK, 0, 0) ) {
                QJsonObject out;
                out.insert(QString::fromUtf8("dismissed"), true);
                out.insert(QString::fromUtf8("method"), QString::fromUtf8("button_click"));
                out.insert(QString::fromUtf8("button"), target->buttons[i].text);
                out.insert(QString::fromUtf8("window"), target->title);
                return out;
            }
        }
    }
    if ( PostMessageW(target->hwnd, WM_CLOSE, 0, 0) ) {
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), true);
        out.insert(QString::fromUtf8("method"), QString::fromUtf8("wm_close"));
        out.insert(QString::fromUtf8("window"), target->title);
        out.insert(QString::fromUtf8("note"), QString::fromUtf8("WM_CLOSE acts as cancel/reject on most dialogs"));
        return out;
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("dismissed"), false);
    out.insert(QString::fromUtf8("error"), QString::fromUtf8("PostMessage failed"));
    return out;
}

#elif defined(Q_OS_MACOS)

struct MacCand
{
    AXUIElementRef win; // retained when non-null
    QString title;
    QString cls;
    int w;
    int h;

    MacCand()
        : win(0)
        , w(0)
        , h(0)
    {}
};

QString
macCFString(CFTypeRef ref)
{
    if ( !ref || CFGetTypeID(ref) != CFStringGetTypeID() ) {
        return QString();
    }
    return QString::fromCFString( reinterpret_cast<CFStringRef>(ref) );
}

QString
macAXString(AXUIElementRef el, CFStringRef attr)
{
    if (!el) {
        return QString();
    }
    CFTypeRef ref = 0;
    QString out;
    if ( AXUIElementCopyAttributeValue(el, attr, &ref) == kAXErrorSuccess && ref ) {
        out = macCFString(ref);
        CFRelease(ref);
    }
    return out;
}

QSizeF
macAXSize(AXUIElementRef el)
{
    QSizeF sz(0., 0.);
    if (!el) {
        return sz;
    }
    CFTypeRef ref = 0;
    if ( AXUIElementCopyAttributeValue(el, kAXSizeAttribute, &ref) == kAXErrorSuccess && ref ) {
        CGSize cg;
        if ( AXValueGetValue( reinterpret_cast<AXValueRef>(ref), static_cast<AXValueType>(kAXValueCGSizeType), &cg ) ) {
            sz = QSizeF(cg.width, cg.height);
        }
        CFRelease(ref);
    }
    return sz;
}

void
macCollectButtons(AXUIElementRef el,
                  int depth,
                  QStringList* texts,
                  QVector<AXUIElementRef>* refs,
                  QVector<QString>* refTexts)
{
    if (!el || depth > 8 || (texts && texts->size() > 200)) {
        return;
    }
    CFTypeRef roleRef = 0;
    if ( AXUIElementCopyAttributeValue(el, kAXRoleAttribute, &roleRef) == kAXErrorSuccess && roleRef ) {
        const QString role = macCFString(roleRef);
        CFRelease(roleRef);
        if ( role == QLatin1String("AXButton") ) {
            QString title = macAXString(el, kAXTitleAttribute);
            if ( title.isEmpty() ) {
                title = macAXString(el, kAXDescriptionAttribute);
            }
            if ( !title.isEmpty() ) {
                if (texts) {
                    texts->append(title);
                }
                if (refs) {
                    CFRetain(el);
                    refs->append(el);
                    if (refTexts) {
                        refTexts->append(title);
                    }
                }
            }
        }
    }
    CFTypeRef childrenRef = 0;
    if ( AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &childrenRef) == kAXErrorSuccess && childrenRef ) {
        if ( CFGetTypeID(childrenRef) == CFArrayGetTypeID() ) {
            CFArrayRef arr = reinterpret_cast<CFArrayRef>(childrenRef);
            const CFIndex n = CFArrayGetCount(arr);
            for (CFIndex i = 0; i < n; ++i) {
                AXUIElementRef child = reinterpret_cast<AXUIElementRef>( CFArrayGetValueAtIndex(arr, i) );
                macCollectButtons(child, depth + 1, texts, refs, refTexts);
                if (texts && texts->size() > 200) {
                    break;
                }
            }
        }
        CFRelease(childrenRef);
    }
}

void
macReleaseCandidates(QVector<MacCand>& cands)
{
    for (int i = 0; i < cands.size(); ++i) {
        if (cands[i].win) {
            CFRelease(cands[i].win);
            cands[i].win = 0;
        }
    }
    cands.clear();
}

/// CGWindowList fallback (no Accessibility permission): owner/bounds/name.
/// On recent macOS the window *name* may be omitted without Screen Recording
/// permission; candidates without titles are therefore not listed.
QVector<MacCand>
macCGWindowCandidates(qint64 pid)
{
    QVector<MacCand> all;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (!list) {
        return QVector<MacCand>();
    }
    const CFIndex n = CFArrayGetCount(list);
    for (CFIndex i = 0; i < n; ++i) {
        CFDictionaryRef dict = reinterpret_cast<CFDictionaryRef>( CFArrayGetValueAtIndex(list, i) );
        if ( !dict || CFGetTypeID(dict) != CFDictionaryGetTypeID() ) {
            continue;
        }
        int owner = 0;
        CFNumberRef pidNum = reinterpret_cast<CFNumberRef>( CFDictionaryGetValue(dict, kCGWindowOwnerPID) );
        if ( !pidNum || !CFNumberGetValue(pidNum, kCFNumberIntType, &owner) || owner != (int)pid ) {
            continue;
        }
        int layer = 0;
        CFNumberRef layerNum = reinterpret_cast<CFNumberRef>( CFDictionaryGetValue(dict, kCGWindowLayer) );
        if (layerNum) {
            CFNumberGetValue(layerNum, kCFNumberIntType, &layer);
        }
        if (layer != 0) {
            continue;
        }
        CGRect rect = CGRectZero;
        CFDictionaryRef bounds = reinterpret_cast<CFDictionaryRef>( CFDictionaryGetValue(dict, kCGWindowBounds) );
        if ( !bounds || !CGRectMakeWithDictionaryRepresentation(bounds, &rect) ) {
            continue;
        }
        MacCand c;
        c.w = (int)rect.size.width;
        c.h = (int)rect.size.height;
        if (c.w <= 0 || c.h <= 0) {
            continue;
        }
        c.title = macCFString( CFDictionaryGetValue(dict, kCGWindowName) );
        c.cls = macCFString( CFDictionaryGetValue(dict, kCGWindowOwnerName) );
        all.append(c);
    }
    CFRelease(list);

    // Exclude the largest window (the Natron main window — note that on macOS
    // a fresh Natron window can be smaller than 800x600); keep reasonably
    // narrow windows as dialog candidates.
    int mainIdx = -1;
    qint64 mainArea = 0;
    for (int i = 0; i < all.size(); ++i) {
        const qint64 area = (qint64)all[i].w * (qint64)all[i].h;
        if (area > mainArea) {
            mainArea = area;
            mainIdx = i;
        }
    }
    QVector<MacCand> cands;
    for (int i = 0; i < all.size(); ++i) {
        if (i == mainIdx) {
            continue;
        }
        if (all[i].w <= 0 || all[i].h <= 0 || all[i].w >= 1200) {
            continue;
        }
        // Without Screen Recording permission macOS may redact kCGWindowName;
        // keep untitled dialog-sized windows so detection still works.
        if ( all[i].title.isEmpty() && ( all[i].w < 120 || all[i].h < 60 ) ) {
            continue;
        }
        cands.append(all[i]);
    }
    return cands;
}

/// Accessibility-based enumeration: window titles, sizes and button refs.
/// Returns retained AXUIElementRefs in each candidate's `win`.
QVector<MacCand>
macAXWindowCandidates(qint64 pid)
{
    QVector<MacCand> cands;
    AXUIElementRef app = AXUIElementCreateApplication( (pid_t)pid );
    if (!app) {
        return cands;
    }
    CFTypeRef winsRef = 0;
    if ( AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &winsRef) != kAXErrorSuccess
         || !winsRef || CFGetTypeID(winsRef) != CFArrayGetTypeID() ) {
        if (winsRef) {
            CFRelease(winsRef);
        }
        CFRelease(app);
        return cands;
    }
    CFArrayRef arr = reinterpret_cast<CFArrayRef>(winsRef);
    const CFIndex n = CFArrayGetCount(arr);
    QVector<MacCand> all;
    for (CFIndex i = 0; i < n; ++i) {
        AXUIElementRef w = reinterpret_cast<AXUIElementRef>( CFArrayGetValueAtIndex(arr, i) );
        if (!w) {
            continue;
        }
        MacCand c;
        c.win = w; // borrowed for now
        c.title = macAXString(w, kAXTitleAttribute);
        c.cls = macAXString(w, kAXSubroleAttribute);
        if ( c.cls.isEmpty() ) {
            c.cls = QString::fromUtf8("AXWindow");
        }
        const QSizeF sz = macAXSize(w);
        c.w = (int)sz.width();
        c.h = (int)sz.height();
        all.append(c);
    }

    int mainIdx = -1;
    qint64 mainArea = 0;
    for (int i = 0; i < all.size(); ++i) {
        const qint64 area = (qint64)all[i].w * (qint64)all[i].h;
        if (area > mainArea) {
            mainArea = area;
            mainIdx = i;
        }
    }
    for (int i = 0; i < all.size(); ++i) {
        if ( i == mainIdx ) {
            continue;
        }
        if ( all[i].title.isEmpty() || all[i].w <= 0 || all[i].w >= 1200 ) {
            continue;
        }
        if (all[i].win) {
            CFRetain(all[i].win);
        }
        cands.append(all[i]);
    }
    CFRelease(winsRef);
    CFRelease(app);
    return cands;
}

QStringList
macActionKeys(const QString& action)
{
    QStringList keys;
    if (action == QLatin1String("discard")) {
        keys << QString::fromUtf8("discard") << QString::fromUtf8("don't save")
             << QString::fromUtf8("dont save") << QString::fromUtf8("no");
    } else if (action == QLatin1String("save")) {
        keys << QString::fromUtf8("save") << QString::fromUtf8("yes");
    } else if (action == QLatin1String("cancel")) {
        keys << QString::fromUtf8("cancel");
    } else if (action == QLatin1String("close")) {
        keys << QString::fromUtf8("close") << QString::fromUtf8("ok") << QString::fromUtf8("dismiss");
    }
    return keys;
}

QJsonObject
osModalStatus(qint64 pid)
{
    QJsonObject out;
    out.insert(QString::fromUtf8("supported"), true);
    out.insert(QString::fromUtf8("pid"), (double)pid);

    const bool trusted = AXIsProcessTrusted();
    QVector<MacCand> cands;
    if (trusted) {
        cands = macAXWindowCandidates(pid);
    } else {
        cands = macCGWindowCandidates(pid);
    }

    out.insert(QString::fromUtf8("modal_active"), !cands.isEmpty());
    QJsonArray wins;
    for (int i = 0; i < cands.size(); ++i) {
        const MacCand& c = cands[i];
        QJsonObject o;
        o.insert(QString::fromUtf8("title"), c.title);
        o.insert(QString::fromUtf8("class"), c.cls);
        QJsonObject size;
        size.insert(QString::fromUtf8("w"), c.w);
        size.insert(QString::fromUtf8("h"), c.h);
        o.insert(QString::fromUtf8("size"), size);
        QJsonArray buttons;
        if (trusted && c.win) {
            QStringList texts;
            macCollectButtons(c.win, 0, &texts, 0, 0);
            for (int b = 0; b < texts.size(); ++b) {
                buttons.append(texts[b]);
            }
        }
        o.insert(QString::fromUtf8("buttons"), buttons);
        wins.append(o);
    }
    out.insert(QString::fromUtf8("windows"), wins);
    if (!trusted) {
        out.insert(QString::fromUtf8("note"),
                   QString::fromUtf8("accessibility permission not granted; window list from CGWindowList, "
                                     "OS-level dismissal unavailable (grant Accessibility to the terminal/MCP client)"));
    }
    macReleaseCandidates(cands);
    return out;
}

QJsonObject
osModalDismiss(qint64 pid, const QString& action, const QString& titleSub)
{
    const bool trusted = AXIsProcessTrusted();
    if (!trusted) {
        QVector<MacCand> cgc = macCGWindowCandidates(pid);
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("supported"), true);
        out.insert(QString::fromUtf8("modal_active"), !cgc.isEmpty());
        out.insert(QString::fromUtf8("error"),
                   QString::fromUtf8("accessibility permission required to dismiss dialogs "
                                     "(System Settings > Privacy & Security > Accessibility: enable the app hosting natron-mcp)"));
        return out;
    }

    QVector<MacCand> cands = macAXWindowCandidates(pid);
    if ( cands.isEmpty() ) {
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), false);
        return out;
    }
    MacCand* target = 0;
    if ( !titleSub.isEmpty() ) {
        const QString sub = titleSub.toLower();
        for (int i = 0; i < cands.size(); ++i) {
            if ( cands[i].title.toLower().contains(sub) ) {
                target = &cands[i];
                break;
            }
        }
        if (!target) {
            QJsonObject out;
            out.insert(QString::fromUtf8("dismissed"), false);
            out.insert(QString::fromUtf8("modal_active"), true);
            QJsonArray titles;
            for (int i = 0; i < cands.size(); ++i) {
                titles.append(cands[i].title);
            }
            out.insert(QString::fromUtf8("windows"), titles);
            out.insert(QString::fromUtf8("note"), QString::fromUtf8("no dialog title matches title_sub"));
            macReleaseCandidates(cands);
            return out;
        }
    } else if (cands.size() == 1) {
        target = &cands[0];
    } else {
        QJsonObject out;
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), true);
        QJsonArray titles;
        for (int i = 0; i < cands.size(); ++i) {
            titles.append(cands[i].title);
        }
        out.insert(QString::fromUtf8("windows"), titles);
        out.insert(QString::fromUtf8("note"), QString::fromUtf8("multiple dialog windows; pass title_sub to pick one"));
        macReleaseCandidates(cands);
        return out;
    }

    const QStringList keys = macActionKeys(action);
    QVector<AXUIElementRef> btnRefs;
    QVector<QString> btnTexts;
    if ( target->win ) {
        QStringList texts;
        macCollectButtons(target->win, 0, &texts, &btnRefs, &btnTexts);
        for (int i = 0; i < btnRefs.size(); ++i) {
            QString text = btnTexts[i];
            text.remove(QLatin1Char('&'));
            text = text.trimmed().toLower();
            if ( text.isEmpty() ) {
                continue;
            }
            if ( action == QLatin1String("save")
                 && ( text.contains(QString::fromUtf8("discard"))
                      || text.contains(QString::fromUtf8("don't"))
                      || text.contains(QString::fromUtf8("dont")) ) ) {
                continue;
            }
            bool match = false;
            for (int k = 0; k < keys.size(); ++k) {
                const QString kk = keys[k].toLower();
                if ( text == kk || text.contains(kk) ) {
                    match = true;
                    break;
                }
            }
            if ( match
                 && AXUIElementPerformAction(btnRefs[i], kAXPressAction) == kAXErrorSuccess ) {
                QJsonObject out;
                out.insert(QString::fromUtf8("dismissed"), true);
                out.insert(QString::fromUtf8("method"), QString::fromUtf8("ax_press"));
                out.insert(QString::fromUtf8("button"), btnTexts[i]);
                out.insert(QString::fromUtf8("window"), target->title);
                for (int r = 0; r < btnRefs.size(); ++r) {
                    CFRelease(btnRefs[r]);
                }
                macReleaseCandidates(cands);
                return out;
            }
        }
        for (int r = 0; r < btnRefs.size(); ++r) {
            CFRelease(btnRefs[r]);
        }
    }

    // Fallback: press the window's close button (acts as cancel/reject).
    if ( target->win ) {
        CFTypeRef closeRef = 0;
        if ( AXUIElementCopyAttributeValue(target->win, kAXCloseButtonAttribute, &closeRef) == kAXErrorSuccess
             && closeRef ) {
            const bool ok = AXUIElementPerformAction( reinterpret_cast<AXUIElementRef>(closeRef), kAXPressAction ) == kAXErrorSuccess;
            CFRelease(closeRef);
            if (ok) {
                QJsonObject out;
                out.insert(QString::fromUtf8("dismissed"), true);
                out.insert(QString::fromUtf8("method"), QString::fromUtf8("ax_close_button"));
                out.insert(QString::fromUtf8("window"), target->title);
                out.insert(QString::fromUtf8("note"), QString::fromUtf8("pressed the window close button (cancel/reject)"));
                macReleaseCandidates(cands);
                return out;
            }
        }
    }

    QJsonObject out;
    out.insert(QString::fromUtf8("dismissed"), false);
    out.insert(QString::fromUtf8("modal_active"), true);
    out.insert(QString::fromUtf8("error"), QString::fromUtf8("no matching button and no close button available"));
    macReleaseCandidates(cands);
    return out;
}

#elif defined(Q_OS_LINUX) && defined(NATRON_MCP_HAVE_X11)

struct X11Win
{
    Window win;
    QString title;
    QString cls;
    int w;
    int h;

    X11Win()
        : win(0)
        , w(0)
        , h(0)
    {}
};

QString
x11WindowTitle(Display* dpy, Window win)
{
    const Atom netWmName = XInternAtom(dpy, "_NET_WM_NAME", True);
    const Atom utf8 = XInternAtom(dpy, "UTF8_STRING", True);
    if (netWmName != None && utf8 != None) {
        Atom actualType = None;
        int actualFormat = 0;
        unsigned long nItems = 0, bytesAfter = 0;
        unsigned char* data = 0;
        if ( XGetWindowProperty(dpy, win, netWmName, 0, 1024, False, utf8,
                                &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success
             && data ) {
            const QString s = QString::fromUtf8( reinterpret_cast<const char*>(data), (int)nItems );
            XFree(data);
            return s;
        }
    }
    char* name = 0;
    if ( XFetchName(dpy, win, &name) && name ) {
        const QString s = QString::fromLocal8Bit(name);
        XFree(name);
        return s;
    }
    return QString();
}

QString
x11WindowClass(Display* dpy, Window win)
{
    XClassHint hint;
    memset(&hint, 0, sizeof(hint));
    QString out;
    if ( XGetClassHint(dpy, win, &hint) ) {
        if (hint.res_class) {
            out = QString::fromLocal8Bit(hint.res_class);
        } else if (hint.res_name) {
            out = QString::fromLocal8Bit(hint.res_name);
        }
        if (hint.res_class) {
            XFree(hint.res_class);
        }
        if (hint.res_name) {
            XFree(hint.res_name);
        }
    }
    return out;
}

unsigned long
x11WindowPid(Display* dpy, Window win)
{
    const Atom pidAtom = XInternAtom(dpy, "_NET_WM_PID", True);
    if (pidAtom == None) {
        return 0;
    }
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nItems = 0, bytesAfter = 0;
    unsigned char* data = 0;
    unsigned long pid = 0;
    if ( XGetWindowProperty(dpy, win, pidAtom, 0, 1, False, XA_CARDINAL,
                            &actualType, &actualFormat, &nItems, &bytesAfter, &data) == Success
         && data && nItems >= 1 && actualFormat == 32 ) {
        pid = (unsigned long)(*reinterpret_cast<unsigned long*>(data));
    }
    if (data) {
        XFree(data);
    }
    return pid;
}

void
x11CollectPidWindows(Display* dpy, Window win, unsigned long pid, int depth, QVector<X11Win>* out)
{
    if (depth > 24 || win == 0) {
        return;
    }
    XWindowAttributes attrs;
    if ( !XGetWindowAttributes(dpy, win, &attrs) ) {
        return;
    }
    if (attrs.map_state == IsViewable && x11WindowPid(dpy, win) == pid) {
        X11Win info;
        info.win = win;
        info.title = x11WindowTitle(dpy, win);
        info.cls = x11WindowClass(dpy, win);
        info.w = attrs.width;
        info.h = attrs.height;
        out->append(info);
        return; // client window found: its children are widgets, not top-level candidates
    }
    Window root = 0, parent = 0;
    Window* children = 0;
    unsigned int n = 0;
    if ( XQueryTree(dpy, win, &root, &parent, &children, &n) ) {
        for (unsigned int i = 0; i < n; ++i) {
            x11CollectPidWindows(dpy, children[i], pid, depth + 1, out);
        }
        if (children) {
            XFree(children);
        }
    }
}

QVector<X11Win>
x11DialogCandidates(Display* dpy, unsigned long pid)
{
    QVector<X11Win> all;
    x11CollectPidWindows(dpy, DefaultRootWindow(dpy), pid, 0, &all);
    int mainIdx = -1;
    for (int i = 0; i < all.size(); ++i) {
        if ( (qint64)all[i].w * (qint64)all[i].h > (qint64)800 * 600 ) {
            mainIdx = i;
            break;
        }
    }
    QVector<X11Win> cands;
    for (int i = 0; i < all.size(); ++i) {
        if (i == mainIdx) {
            continue;
        }
        if ( all[i].title.isEmpty() || all[i].w == 0 || all[i].w >= 1200 ) {
            continue;
        }
        cands.append(all[i]);
    }
    return cands;
}

QJsonObject
osModalStatus(qint64 pid)
{
    QJsonObject out;
    Display* dpy = XOpenDisplay(0);
    if (!dpy) {
        out.insert(QString::fromUtf8("supported"), false);
        out.insert(QString::fromUtf8("modal_active"), QJsonValue(QJsonValue::Null));
        out.insert(QString::fromUtf8("note"),
                   QString::fromUtf8("os-level modal tools require an X11 display (DISPLAY is unset or unreachable; Wayland is not supported)"));
        return out;
    }
    const QVector<X11Win> cands = x11DialogCandidates(dpy, (unsigned long)pid);
    XCloseDisplay(dpy);

    out.insert(QString::fromUtf8("supported"), true);
    out.insert(QString::fromUtf8("pid"), (double)pid);
    out.insert(QString::fromUtf8("modal_active"), !cands.isEmpty());
    QJsonArray wins;
    for (int i = 0; i < cands.size(); ++i) {
        const X11Win& w = cands[i];
        QJsonObject o;
        o.insert(QString::fromUtf8("title"), w.title);
        o.insert(QString::fromUtf8("class"), w.cls);
        QJsonObject size;
        size.insert(QString::fromUtf8("w"), w.w);
        size.insert(QString::fromUtf8("h"), w.h);
        o.insert(QString::fromUtf8("size"), size);
        o.insert(QString::fromUtf8("buttons"), QJsonArray());
        wins.append(o);
    }
    out.insert(QString::fromUtf8("windows"), wins);
    return out;
}

QJsonObject
osModalDismiss(qint64 pid, const QString& action, const QString& titleSub)
{
    Q_UNUSED(action);
    QJsonObject out;
    Display* dpy = XOpenDisplay(0);
    if (!dpy) {
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("supported"), false);
        out.insert(QString::fromUtf8("note"),
                   QString::fromUtf8("os-level modal tools require an X11 display (DISPLAY is unset or unreachable; Wayland is not supported)"));
        return out;
    }
    QVector<X11Win> cands = x11DialogCandidates(dpy, (unsigned long)pid);
    if ( cands.isEmpty() ) {
        XCloseDisplay(dpy);
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), false);
        return out;
    }
    const X11Win* target = 0;
    if ( !titleSub.isEmpty() ) {
        const QString sub = titleSub.toLower();
        for (int i = 0; i < cands.size(); ++i) {
            if ( cands[i].title.toLower().contains(sub) ) {
                target = &cands[i];
                break;
            }
        }
        if (!target) {
            XCloseDisplay(dpy);
            out.insert(QString::fromUtf8("dismissed"), false);
            out.insert(QString::fromUtf8("modal_active"), true);
            QJsonArray titles;
            for (int i = 0; i < cands.size(); ++i) {
                titles.append(cands[i].title);
            }
            out.insert(QString::fromUtf8("windows"), titles);
            out.insert(QString::fromUtf8("note"), QString::fromUtf8("no dialog title matches title_sub"));
            return out;
        }
    } else if (cands.size() == 1) {
        target = &cands[0];
    } else {
        XCloseDisplay(dpy);
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), true);
        QJsonArray titles;
        for (int i = 0; i < cands.size(); ++i) {
            titles.append(cands[i].title);
        }
        out.insert(QString::fromUtf8("windows"), titles);
        out.insert(QString::fromUtf8("note"), QString::fromUtf8("multiple dialog windows; pass title_sub to pick one"));
        return out;
    }

    const Atom wmProtocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    const Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = ClientMessage;
    ev.xclient.window = target->win;
    ev.xclient.message_type = wmProtocols;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)wmDelete;
    ev.xclient.data.l[1] = CurrentTime;
    const bool sent = XSendEvent(dpy, target->win, False, NoEventMask, &ev) != 0;
    XFlush(dpy);
    const QString title = target->title;
    XCloseDisplay(dpy);

    if (sent) {
        out.insert(QString::fromUtf8("dismissed"), true);
        out.insert(QString::fromUtf8("method"), QString::fromUtf8("wm_delete"));
        out.insert(QString::fromUtf8("window"), title);
        out.insert(QString::fromUtf8("note"),
                   QString::fromUtf8("sent WM_DELETE_WINDOW (acts as cancel/reject on most dialogs); "
                                     "X11 cannot press specific dialog buttons"));
    } else {
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), true);
        out.insert(QString::fromUtf8("error"), QString::fromUtf8("XSendEvent failed"));
    }
    return out;
}

#else

QJsonObject
osModalStatus(qint64 pid)
{
    Q_UNUSED(pid);
    QJsonObject out;
    out.insert(QString::fromUtf8("supported"), false);
    out.insert(QString::fromUtf8("modal_active"), QJsonValue(QJsonValue::Null));
    out.insert(QString::fromUtf8("note"),
               QString::fromUtf8("os-level modal tools are not available on this platform/build (Windows, macOS, or X11 Linux)"));
    return out;
}

QJsonObject
osModalDismiss(qint64 pid, const QString& action, const QString& titleSub)
{
    Q_UNUSED(pid);
    Q_UNUSED(action);
    Q_UNUSED(titleSub);
    QJsonObject out;
    out.insert(QString::fromUtf8("dismissed"), false);
    out.insert(QString::fromUtf8("supported"), false);
    out.insert(QString::fromUtf8("note"),
               QString::fromUtf8("os-level modal tools are not available on this platform/build (Windows, macOS, or X11 Linux)"));
    return out;
}

#endif // platform modal implementations

// ---------------------------------------------------------------------------
// Shim
// ---------------------------------------------------------------------------

struct Options
{
    int port;
    QString session;
    bool spawn;
    QString token;
    int timeoutMs;
    bool debug;

    Options()
        : port(0)
        , spawn(false)
        , timeoutMs(120000)
        , debug(false)
    {}
};

struct TargetInfo
{
    bool valid;
    QString url;
    QString sessionId;
    qint64 pid;
    int port;

    TargetInfo()
        : valid(false)
        , pid(0)
        , port(0)
    {}
};

struct PostResult
{
    int status;
    QByteArray body;
    QString error;
    bool timedOut;
    QString sessionHeader;

    PostResult()
        : status(0)
        , timedOut(false)
    {}
};

class Shim
{
public:

    Shim()
        : _debug(false)
        , _spawnAttempted(false)
    {}

    int run();
    bool parseArguments(const QStringList& args, bool* exitNow, int* exitCode);

private:

    bool resolveTarget(bool allowSpawn);
    bool rediscoverTarget();
    bool spawnNatron();
    QString findNatronExecutable() const;
    QString currentToken(bool refresh);
    bool canRefreshToken() const;
    QString tokenFromEnvOrOverride() const;

    PostResult postJson(const QByteArray& body, int timeoutMs);
    QByteArray handleLine(const QByteArray& line);
    QByteArray buildModalFallback(const QJsonDocument& doc,
                                  const QString& toolName,
                                  const QString& action,
                                  const QString& titleSub,
                                  const QString& sessionArg);
    qint64 pidForSession(const QString& sessionId) const;

    void debugLog(const QString& msg) const;
    void stderrLog(const QString& msg) const;

    Options _opts;
    QNetworkAccessManager _nam;
    TargetInfo _target;
    QString _mcpSessionId;
    QString _protocolVersion;
    QString _cachedToken;
    bool _debug;
    bool _spawnAttempted;
};

void
Shim::debugLog(const QString& msg) const
{
    if (_debug) {
        stderrLog(msg);
    }
}

void
Shim::stderrLog(const QString& msg) const
{
    std::cerr << "[natron-mcp] " << msg.toUtf8().constData() << std::endl;
}

QString
Shim::tokenFromEnvOrOverride() const
{
    if ( !_opts.token.isEmpty() ) {
        return _opts.token;
    }
    return envValue("NATRON_MCP_TOKEN");
}

QString
Shim::currentToken(bool refresh)
{
    const QString fixed = tokenFromEnvOrOverride();
    if ( !fixed.isEmpty() ) {
        return fixed;
    }
    if ( refresh || _cachedToken.isEmpty() ) {
        _cachedToken = readSettingsToken();
    }
    return _cachedToken;
}

bool
Shim::canRefreshToken() const
{
    return _opts.token.isEmpty() && envValue("NATRON_MCP_TOKEN").isEmpty();
}

qint64
Shim::pidForSession(const QString& sessionId) const
{
    if ( sessionId.isEmpty() ) {
        return 0;
    }
    const QJsonArray sessions = readRegistrySessions();
    for (int i = 0; i < sessions.size(); ++i) {
        const QJsonObject o = sessions.at(i).toObject();
        if ( o.value(QString::fromUtf8("session_id")).toString() == sessionId ) {
            return (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
        }
    }
    return 0;
}

QString
Shim::findNatronExecutable() const
{
    const QString envBin = envValue("NATRON_GUI_BIN");
    if ( !envBin.isEmpty() && QFileInfo::exists(envBin) ) {
        return QFileInfo(envBin).absoluteFilePath();
    }
    const QString dir = QCoreApplication::applicationDirPath();
    QStringList candidates;
#ifdef Q_OS_WIN
    candidates << dir + QString::fromUtf8("/Natron.exe")
               << dir + QString::fromUtf8("/../Natron.exe")
               << dir + QString::fromUtf8("/../App/Natron.exe");
#elif defined(Q_OS_MACOS)
    candidates << dir + QString::fromUtf8("/Natron")
               << dir + QString::fromUtf8("/Natron.app/Contents/MacOS/Natron")
               << dir + QString::fromUtf8("/../Natron")
               << dir + QString::fromUtf8("/../Resources/Natron")
               << dir + QString::fromUtf8("/../../MacOS/Natron");
#else
    candidates << dir + QString::fromUtf8("/Natron")
               << dir + QString::fromUtf8("/../bin/Natron")
               << dir + QString::fromUtf8("/../Natron");
#endif
    for (int i = 0; i < candidates.size(); ++i) {
        const QFileInfo fi(candidates[i]);
        if ( fi.exists() && fi.isFile() ) {
            return fi.absoluteFilePath();
        }
    }
    return QString();
}

bool
Shim::spawnNatron()
{
    if (_spawnAttempted) {
        return false;
    }
    _spawnAttempted = true;
    const QString exe = findNatronExecutable();
    if ( exe.isEmpty() ) {
        stderrLog(QString::fromUtf8("--spawn: could not locate the Natron executable next to natron-mcp (set NATRON_GUI_BIN)"));
        return false;
    }
    QSet<QString> existing;
    const QJsonArray before = readRegistrySessions();
    for (int i = 0; i < before.size(); ++i) {
        existing.insert( before.at(i).toObject().value(QString::fromUtf8("session_id")).toString() );
    }
    const qint64 pid = spawnDetachedNoInherit(exe, QFileInfo(exe).absolutePath());
    if (pid <= 0) {
        stderrLog(QString::fromUtf8("--spawn: failed to start ") + exe);
        return false;
    }
    stderrLog(QString::fromUtf8("--spawn: started %1 (pid %2), waiting for MCP registration...").arg(exe).arg(pid));

    QElapsedTimer timer;
    timer.start();
    const qint64 deadline = 60000;
    while (timer.elapsed() < deadline) {
        const QJsonArray sessions = readRegistrySessions();
        for (int i = sessions.size() - 1; i >= 0; --i) {
            const QJsonObject o = sessions.at(i).toObject();
            const QString sid = o.value(QString::fromUtf8("session_id")).toString();
            if ( sid.isEmpty() || existing.contains(sid) ) {
                continue;
            }
            const qint64 epid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
            if ( epid > 0 && !processAlive(epid) ) {
                continue;
            }
            if ( pid > 0 && epid > 0 && epid != pid ) {
                continue;
            }
            QString url = o.value(QString::fromUtf8("url")).toString();
            if ( url.isEmpty() ) {
                const int port = o.value(QString::fromUtf8("port")).toInt();
                if (port <= 0) {
                    continue;
                }
                url = QString::fromUtf8("http://127.0.0.1:%1/mcp").arg(port);
            }
            _target.valid = true;
            _target.url = url;
            _target.sessionId = sid;
            _target.pid = epid;
            _target.port = o.value(QString::fromUtf8("port")).toInt();
            return true;
        }
        if ( pid > 0 && !processAlive(pid) && timer.elapsed() > 2000 ) {
            stderrLog(QString::fromUtf8("--spawn: spawned Natron process exited before registering its MCP server"));
            return false;
        }
        QEventLoop loop;
        QTimer::singleShot(250, &loop, &QEventLoop::quit);
        loop.exec();
    }
    stderrLog(QString::fromUtf8("--spawn: timed out waiting for the spawned Natron instance to register"));
    return false;
}

bool
Shim::resolveTarget(bool allowSpawn)
{
    _target = TargetInfo();

    if (_opts.port != 0) {
        _target.url = QString::fromUtf8("http://127.0.0.1:%1/mcp").arg(_opts.port);
        _target.port = _opts.port;
        _target.valid = true;
        const QJsonArray sessions = readRegistrySessions();
        for (int i = sessions.size() - 1; i >= 0; --i) {
            const QJsonObject o = sessions.at(i).toObject();
            if ( o.value(QString::fromUtf8("port")).toInt() == _opts.port ) {
                const qint64 pid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
                if ( pid > 0 && processAlive(pid) ) {
                    _target.pid = pid;
                    _target.sessionId = o.value(QString::fromUtf8("session_id")).toString();
                    break;
                }
            }
        }
        return true;
    }

    const QJsonArray sessions = readRegistrySessions();
    for (int i = sessions.size() - 1; i >= 0; --i) {
        const QJsonObject o = sessions.at(i).toObject();
        const QString sid = o.value(QString::fromUtf8("session_id")).toString();
        if ( sid.isEmpty() ) {
            continue;
        }
        if ( !_opts.session.isEmpty() && sid != _opts.session ) {
            continue;
        }
        const qint64 pid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
        if ( pid > 0 && !processAlive(pid) ) {
            continue;
        }
        QString url = o.value(QString::fromUtf8("url")).toString();
        const int port = o.value(QString::fromUtf8("port")).toInt();
        if ( url.isEmpty() ) {
            if (port <= 0) {
                continue;
            }
            url = QString::fromUtf8("http://127.0.0.1:%1/mcp").arg(port);
        }
        _target.valid = true;
        _target.url = url;
        _target.sessionId = sid;
        _target.pid = pid;
        _target.port = port;
        return true;
    }

    if ( allowSpawn && _opts.spawn && _opts.session.isEmpty() ) {
        if ( spawnNatron() ) {
            return true;
        }
    }
    return false;
}

bool
Shim::rediscoverTarget()
{
    _target = TargetInfo();
    return resolveTarget(false);
}

PostResult
Shim::postJson(const QByteArray& body, int timeoutMs)
{
    PostResult pr;
    if ( !_target.valid || _target.url.isEmpty() ) {
        pr.error = QString::fromUtf8("no target");
        return pr;
    }
    QNetworkRequest req{ QUrl(_target.url) };
    req.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromUtf8("application/json"));
    req.setRawHeader("Accept", "application/json, text/event-stream");
    const QString token = currentToken(false);
    if ( !token.isEmpty() ) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + token.toUtf8());
    }
    if ( !_mcpSessionId.isEmpty() ) {
        req.setRawHeader("Mcp-Session-Id", _mcpSessionId.toUtf8());
    }
    if ( !_protocolVersion.isEmpty() ) {
        req.setRawHeader("MCP-Protocol-Version", _protocolVersion.toUtf8());
    }

    debugLog(QString::fromUtf8("POST %1 (%2 bytes)").arg(_target.url).arg(body.size()));
    QNetworkReply* reply = _nam.post(req, body);
    if (!reply) {
        pr.error = QString::fromUtf8("failed to create network request");
        return pr;
    }

    QTimer timer;
    timer.setSingleShot(true);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start( qMax(100, timeoutMs) );
    loop.exec();

    const bool stillRunning = reply->isRunning();
    if (stillRunning) {
        pr.timedOut = true;
        reply->abort();
        pr.error = QString::fromUtf8("timed out after %1 ms").arg(timeoutMs);
    }
    pr.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if ( pr.status <= 0 ) {
        if ( !pr.timedOut ) {
            pr.error = reply->errorString();
        }
    } else {
        pr.body = reply->readAll();
        pr.sessionHeader = QString::fromUtf8( reply->rawHeader("Mcp-Session-Id") );
    }
    reply->deleteLater();
    return pr;
}

QByteArray
Shim::buildModalFallback(const QJsonDocument& doc,
                         const QString& toolName,
                         const QString& action,
                         const QString& titleSub,
                         const QString& sessionArg)
{
    if ( !doc.isObject() ) {
        return QByteArray();
    }
    const QJsonObject req = doc.object();
    if ( !req.contains(QString::fromUtf8("id")) ) {
        return QByteArray();
    }
    qint64 pid = 0;
    if ( !sessionArg.isEmpty() ) {
        pid = pidForSession(sessionArg);
    }
    if (pid <= 0) {
        pid = _target.pid;
    }

    QJsonObject data;
    if (toolName == QLatin1String("session_modal_status")) {
        if (pid > 0) {
            data = osModalStatus(pid);
            data.insert(QString::fromUtf8("source"), QString::fromUtf8("os_scan"));
            data.insert(QString::fromUtf8("note"), QString::fromUtf8("bridge unresponsive; answered from a window scan of the host process"));
        } else {
            data.insert(QString::fromUtf8("modal_active"), QJsonValue(QJsonValue::Null));
            data.insert(QString::fromUtf8("error"), QString::fromUtf8("no session/pid available"));
        }
    } else {
        if (pid > 0) {
            data = osModalDismiss(pid, action.isEmpty() ? QString::fromUtf8("discard") : action, titleSub);
            data.insert(QString::fromUtf8("source"), QString::fromUtf8("os_scan"));
        } else {
            data.insert(QString::fromUtf8("dismissed"), false);
            data.insert(QString::fromUtf8("error"), QString::fromUtf8("no session/pid available for OS-level dismiss"));
        }
    }

    QJsonObject resp;
    resp.insert(QString::fromUtf8("jsonrpc"), QString::fromUtf8("2.0"));
    resp.insert(QString::fromUtf8("id"), req.value(QString::fromUtf8("id")));
    resp.insert(QString::fromUtf8("result"), toolResultObject(data, false));
    debugLog(QString::fromUtf8("modal fallback (%1) pid=%2").arg(toolName).arg(pid));
    return compact(resp);
}

QByteArray
Shim::handleLine(const QByteArray& line)
{
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &perr);
    if (perr.error != QJsonParseError::NoError || ( !doc.isObject() && !doc.isArray() )) {
        return compact( jsonRpcError(QJsonValue(QJsonValue::Null), -32700, QString::fromUtf8("Parse error")) );
    }

    bool modalToolCall = false;
    QString toolName;
    QString modalAction;
    QString modalTitleSub;
    QString modalSessionArg;
    bool isInitialize = false;

    if ( doc.isObject() ) {
        const QJsonObject o = doc.object();
        const QString method = o.value(QString::fromUtf8("method")).toString();
        if (method == QLatin1String("initialize")) {
            isInitialize = true;
            const QJsonObject params = o.value(QString::fromUtf8("params")).toObject();
            const QString proto = params.value(QString::fromUtf8("protocolVersion")).toString();
            if ( !proto.isEmpty() ) {
                _protocolVersion = proto;
            }
        } else if (method == QLatin1String("tools/call")) {
            const QJsonObject params = o.value(QString::fromUtf8("params")).toObject();
            toolName = params.value(QString::fromUtf8("name")).toString();
            if ( toolName == QLatin1String("session_modal_status")
                 || toolName == QLatin1String("session_modal_dismiss") ) {
                modalToolCall = true;
                const QJsonObject args = params.value(QString::fromUtf8("arguments")).toObject();
                modalAction = args.value(QString::fromUtf8("action")).toString();
                modalTitleSub = args.value(QString::fromUtf8("title_sub")).toString();
                modalSessionArg = args.value(QString::fromUtf8("session")).toString();
            }
        }
    }
    Q_UNUSED(isInitialize);

    if ( !_target.valid ) {
        if ( !resolveTarget(true) ) {
            const QString msg = QString::fromUtf8(
                "No running Natron instance with the built-in MCP server was found. "
                "Start Natron (Preferences > MCP Server) or pass --port / --spawn.");
            return errorForDoc(doc, -32000, msg);
        }
    }

    const bool hasIds = docHasRequestIds(doc);
    const int timeoutMs = modalToolCall ? qMin(_opts.timeoutMs, 4000) : _opts.timeoutMs;
    const QByteArray body = compact(doc);

    PostResult pr = postJson(body, timeoutMs);
    bool transportFailed = (pr.status <= 0);

    if (transportFailed && _opts.port == 0) {
        // Maybe Natron was restarted on another port: re-discover and retry.
        if ( rediscoverTarget() ) {
            pr = postJson(body, timeoutMs);
            transportFailed = (pr.status <= 0);
        }
    }

    if (transportFailed && modalToolCall) {
        const QByteArray fb = buildModalFallback(doc, toolName, modalAction, modalTitleSub, modalSessionArg);
        if ( !fb.isEmpty() ) {
            return fb;
        }
    }

    if (transportFailed) {
        if ( !hasIds ) {
            stderrLog(QString::fromUtf8("request failed: %1").arg(pr.error));
            return QByteArray();
        }
        const QString msg = QString::fromUtf8("Natron MCP server is not reachable at %1 (%2)")
                            .arg(_target.url, pr.error);
        return errorForDoc(doc, -32000, msg);
    }

    if (pr.status == 401 && canRefreshToken()) {
        const QString old = _cachedToken;
        const QString refreshed = currentToken(true);
        if ( refreshed != old ) {
            pr = postJson(body, timeoutMs);
            transportFailed = (pr.status <= 0);
            if (transportFailed) {
                return errorForDoc(doc, -32000,
                                   QString::fromUtf8("Natron MCP server is not reachable at %1 (%2)").arg(_target.url, pr.error));
            }
        }
    }

    if (pr.status == 200) {
        if ( !pr.sessionHeader.isEmpty() ) {
            _mcpSessionId = pr.sessionHeader;
        }
        if ( pr.body.trimmed().isEmpty() ) {
            if (!hasIds) {
                return QByteArray();
            }
            return errorForDoc(doc, -32603, QString::fromUtf8("Natron MCP server returned an empty response"));
        }
        QJsonParseError rerr;
        const QJsonDocument rdoc = QJsonDocument::fromJson(pr.body, &rerr);
        if (rerr.error != QJsonParseError::NoError || ( !rdoc.isObject() && !rdoc.isArray() )) {
            return errorForDoc(doc, -32603, QString::fromUtf8("Natron MCP server returned invalid JSON"));
        }
        return compact(rdoc);
    }

    if (pr.status == 202 || pr.status == 204) {
        return QByteArray(); // notification accepted
    }

    if (pr.status == 401) {
        return errorForDoc(doc, -32001,
                           QString::fromUtf8("Unauthorized: Natron rejected the MCP request (HTTP 401). "
                                             "The per-user auth token must match Preferences > MCP Server."));
    }

    if (pr.status >= 500 && modalToolCall) {
        const QByteArray fb = buildModalFallback(doc, toolName, modalAction, modalTitleSub, modalSessionArg);
        if ( !fb.isEmpty() ) {
            return fb;
        }
    }

    // Forward JSON-RPC error bodies (e.g. HTTP 400 parse errors).
    if ( !pr.body.isEmpty() ) {
        QJsonParseError berr;
        const QJsonDocument bdoc = QJsonDocument::fromJson(pr.body, &berr);
        if ( berr.error == QJsonParseError::NoError && ( bdoc.isObject() || bdoc.isArray() ) ) {
            if ( bdoc.isObject() ) {
                const QJsonObject bo = bdoc.object();
                if ( bo.contains(QString::fromUtf8("error")) || bo.contains(QString::fromUtf8("result")) ) {
                    return compact(bdoc);
                }
            } else {
                return compact(bdoc);
            }
            Q_UNUSED(berr);
        }
    }

    QString snippet = QString::fromUtf8(pr.body.left(300)).simplified();
    if (snippet.size() > 200) {
        snippet = snippet.left(200) + QString::fromUtf8("...");
    }
    const QString msg = snippet.isEmpty()
                        ? QString::fromUtf8("Natron MCP server returned HTTP %1").arg(pr.status)
                        : QString::fromUtf8("Natron MCP server returned HTTP %1: %2").arg(pr.status).arg(snippet);
    if (!hasIds) {
        stderrLog(msg);
        return QByteArray();
    }
    return errorForDoc(doc, -32000, msg);
}

int
Shim::run()
{
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::ios::sync_with_stdio(false);
    std::string line;
    while ( std::getline(std::cin, line) ) {
        if ( !line.empty() && line.back() == '\r' ) {
            line.pop_back();
        }
        bool blank = true;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] != ' ' && line[i] != '\t') {
                blank = false;
                break;
            }
        }
        if (blank) {
            continue;
        }
        const QByteArray out = handleLine( QByteArray::fromStdString(line) );
        if ( !out.isEmpty() ) {
            std::cout << out.constData() << '\n';
            std::cout.flush();
        }
    }
    return 0;
}

bool
Shim::parseArguments(const QStringList& args, bool* exitNow, int* exitCode)
{
    *exitNow = false;
    *exitCode = 0;
    for (int i = 1; i < args.size(); ++i) {
        const QString a = args.at(i);
        if ( a == QLatin1String("--help") || a == QLatin1String("-h") ) {
            std::cout
                << "natron-mcp - stdio <-> HTTP shim for Natron's built-in MCP server\n\n"
                << "Usage: natron-mcp [options]\n\n"
                << "Reads MCP JSON-RPC messages from stdin and forwards them to a running\n"
                << "Natron GUI instance's built-in MCP server (Streamable HTTP).\n\n"
                << "Options:\n"
                << "  --port <n>        Target a specific 127.0.0.1 port (default: discover)\n"
                << "  --session <id>    Target the instance with this session id\n"
                << "  --spawn           Start Natron if no instance is registered\n"
                << "  --token <token>   Override the per-user auth token (default: QSettings)\n"
                << "  --timeout <sec>   Per-request timeout in seconds (default: 120)\n"
                << "  --debug           Log transport activity to stderr\n"
                << "  --version         Print the shim version\n"
                << "  --help            Show this help\n";
            *exitNow = true;
            *exitCode = 0;
            return true;
        }
        if ( a == QLatin1String("--version") ) {
            std::cout << "natron-mcp (Natron built-in MCP stdio shim)\n";
            *exitNow = true;
            *exitCode = 0;
            return true;
        }
        if ( a == QLatin1String("--spawn") ) {
            _opts.spawn = true;
            continue;
        }
        if ( a == QLatin1String("--debug") ) {
            _opts.debug = true;
            _debug = true;
            continue;
        }
        auto takeValue = [&](QString* out) -> bool {
            if ( i + 1 >= args.size() ) {
                stderrLog(QString::fromUtf8("missing value for ") + a);
                return false;
            }
            *out = args.at(++i);
            return true;
        };
        if ( a == QLatin1String("--port") || a.startsWith(QString::fromUtf8("--port=")) ) {
            QString v;
            if ( a.contains(QLatin1Char('=')) ) {
                v = a.mid(a.indexOf(QLatin1Char('=')) + 1);
            } else if ( !takeValue(&v) ) {
                *exitNow = true; *exitCode = 2; return false;
            }
            bool ok = false;
            const int p = v.toInt(&ok);
            if ( !ok || p < 1 || p > 65535 ) {
                stderrLog(QString::fromUtf8("invalid --port value: ") + v);
                *exitNow = true; *exitCode = 2; return false;
            }
            _opts.port = p;
            continue;
        }
        if ( a == QLatin1String("--session") || a.startsWith(QString::fromUtf8("--session=")) ) {
            QString v;
            if ( a.contains(QLatin1Char('=')) ) {
                v = a.mid(a.indexOf(QLatin1Char('=')) + 1);
            } else if ( !takeValue(&v) ) {
                *exitNow = true; *exitCode = 2; return false;
            }
            _opts.session = v;
            continue;
        }
        if ( a == QLatin1String("--token") || a.startsWith(QString::fromUtf8("--token=")) ) {
            QString v;
            if ( a.contains(QLatin1Char('=')) ) {
                v = a.mid(a.indexOf(QLatin1Char('=')) + 1);
            } else if ( !takeValue(&v) ) {
                *exitNow = true; *exitCode = 2; return false;
            }
            _opts.token = v;
            continue;
        }
        if ( a == QLatin1String("--timeout") || a.startsWith(QString::fromUtf8("--timeout=")) ) {
            QString v;
            if ( a.contains(QLatin1Char('=')) ) {
                v = a.mid(a.indexOf(QLatin1Char('=')) + 1);
            } else if ( !takeValue(&v) ) {
                *exitNow = true; *exitCode = 2; return false;
            }
            bool ok = false;
            const double sec = v.toDouble(&ok);
            if ( !ok || sec <= 0. ) {
                stderrLog(QString::fromUtf8("invalid --timeout value: ") + v);
                *exitNow = true; *exitCode = 2; return false;
            }
            _opts.timeoutMs = (int)qBound(100.0, sec * 1000.0, 3600000.0);
            continue;
        }
        stderrLog(QString::fromUtf8("unknown option: ") + a);
        *exitNow = true;
        *exitCode = 2;
        return false;
    }
    return true;
}

} // anonymous namespace

#ifdef Q_OS_WIN
int wmain(int argc, wchar_t** wargv);
#endif

static int
runMcpShim(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName( QString::fromLatin1(kOrgName) );
    QCoreApplication::setApplicationName( QString::fromLatin1(kAppName) );

    Shim shim;
    bool exitNow = false;
    int exitCode = 0;
    shim.parseArguments( QCoreApplication::arguments(), &exitNow, &exitCode );
    if (exitNow) {
        return exitCode;
    }
    return shim.run();
}

#ifdef Q_OS_WIN
// The MSYS2/MinGW build links with -municode: the console entry point is wmain.
int
wmain(int argc, wchar_t** wargv)
{
    QVector<QByteArray> storage;
    storage.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        storage.append( QString::fromWCharArray(wargv[i]).toLocal8Bit() );
    }
    QVector<char*> av;
    av.reserve(argc + 1);
    for (int i = 0; i < argc; ++i) {
        av.append( storage[i].data() );
    }
    av.append(0);
    return runMcpShim(argc, av.data());
}
#else
int
main(int argc, char** argv)
{
    return runMcpShim(argc, argv);
}
#endif
