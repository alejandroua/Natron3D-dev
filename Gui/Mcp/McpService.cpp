/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpService.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QScopedValueRollback>
#include <QSaveFile>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QWidget>

#include "Global/Macros.h"

#include "Engine/AppManager.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Mcp/McpPreferences.h"
#include "Engine/Settings.h"

#include "McpPlatform.h"
#include "McpTools.h"
#include "McpTransport.h"

NATRON_NAMESPACE_ENTER

namespace {

McpService* g_mcpService = 0;

QString
compactJson(const QJsonValue& value)
{
    if ( value.isObject() ) {
        return QString::fromUtf8( QJsonDocument( value.toObject() ).toJson(QJsonDocument::Compact) );
    }
    if ( value.isArray() ) {
        return QString::fromUtf8( QJsonDocument( value.toArray() ).toJson(QJsonDocument::Compact) );
    }
    if ( value.isString() ) {
        return value.toString();
    }
    if ( value.isBool() ) {
        return value.toBool() ? QString::fromUtf8("true") : QString::fromUtf8("false");
    }
    if ( value.isDouble() ) {
        return QString::number( value.toDouble() );
    }
    return QString::fromUtf8("null");
}

QMap<QString, QString>
parseHeaderBlock(const QByteArray& block)
{
    QMap<QString, QString> headers;
    const QList<QByteArray> lines = block.split('\n');
    for (int i = 1; i < lines.size(); ++i) { // line 0 is the request line
        QByteArray line = lines.at(i);
        if ( line.endsWith('\r') ) {
            line.chop(1);
        }
        const int colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        const QString key = QString::fromLatin1( line.left(colon).trimmed() ).toLower();
        const QString val = QString::fromUtf8( line.mid(colon + 1).trimmed() );
        headers.insert(key, val);
    }
    return headers;
}

QString
hostOnly(QString host)
{
    host = host.trimmed();
    if ( host.startsWith(QLatin1Char('[')) ) {
        const int close = host.indexOf(QLatin1Char(']'));
        if (close > 1) {
            return host.mid(1, close - 1).toLower();
        }
    }
    const int colon = host.lastIndexOf(QLatin1Char(':'));
    if (colon > 0) {
        // Avoid truncating an unbracketed IPv6 address (multiple colons).
        if ( host.indexOf(QLatin1Char(':')) == colon ) {
            host.truncate(colon);
        }
    }
    return host.toLower();
}

bool
isLoopbackHost(const QString& host)
{
    return host == QLatin1String("127.0.0.1")
           || host == QLatin1String("localhost")
           || host == QLatin1String("::1");
}

bool
isHighPriorityDoc(const QJsonDocument& doc)
{
    const auto isHighPriorityObject = [](const QJsonObject& o) -> bool {
        const QString method = o.value(QString::fromUtf8("method")).toString();
        if (method == QLatin1String("ping")) {
            return true;
        }
        if ( method.startsWith(QString::fromUtf8("notifications/")) ) {
            return true;
        }
        if (method == QLatin1String("tools/call")) {
            const QString name = o.value(QString::fromUtf8("params")).toObject().value(QString::fromUtf8("name")).toString();
            return name == QLatin1String("session_modal_status") || name == QLatin1String("session_modal_dismiss");
        }
        return false;
    };
    if ( doc.isObject() ) {
        return isHighPriorityObject( doc.object() );
    }
    if ( doc.isArray() ) {
        const QJsonArray arr = doc.array();
        if ( arr.isEmpty() ) {
            return false;
        }
        for (int i = 0; i < arr.size(); ++i) {
            if ( !arr.at(i).isObject() || !isHighPriorityObject( arr.at(i).toObject() ) ) {
                return false;
            }
        }
        return true;
    }
    return false;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// registry helpers (file + lock)

namespace {

QString
mcpRegistryDirPath()
{
    const QByteArray env = qgetenv("NATRON_MCP_HOME");
    QString base;
    if ( env.isEmpty() ) {
        base = QDir::homePath() + QString::fromUtf8("/.Natron/natron-mcp");
    } else {
        base = QString::fromLocal8Bit(env);
    }
    QDir().mkpath(base);
    return base;
}

QString
mcpRegistryFilePath()
{
    return mcpRegistryDirPath() + QString::fromUtf8("/running.json");
}

QJsonArray
readRegistryFileUnlocked()
{
    QFile f( mcpRegistryFilePath() );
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

void
writeRegistryFileUnlocked(const QJsonArray& sessions)
{
    QJsonObject root;
    root.insert(QString::fromUtf8("sessions"), sessions);
    const QString path = mcpRegistryFilePath();
    QSaveFile f(path);
    if ( !f.open(QIODevice::WriteOnly) ) {
        return;
    }
    f.write( QJsonDocument(root).toJson(QJsonDocument::Indented) );
    f.commit();
#ifndef Q_OS_WIN
    QFile::setPermissions( path, QFileDevice::ReadOwner | QFileDevice::WriteOwner );
#endif
}

template <typename Fn>
void
modifyRegistry(Fn fn)
{
    QLockFile lock( mcpRegistryDirPath() + QString::fromUtf8("/running.lock") );
    lock.setStaleLockTime(5000);
    const bool locked = lock.tryLock(2000);
    QJsonArray sessions = readRegistryFileUnlocked();
    fn(sessions);
    writeRegistryFileUnlocked(sessions);
    if (locked) {
        lock.unlock();
    }
}

} // anonymous namespace

QString
McpService::registryDir()
{
    return mcpRegistryDirPath();
}

QString
McpService::registryFile()
{
    return mcpRegistryFilePath();
}

QString
McpService::auditDir()
{
    return mcpRegistryDirPath();
}

QJsonArray
McpService::readRegistry()
{
    const QJsonArray raw = readRegistryFileUnlocked();
    QJsonArray alive;
    for (int i = 0; i < raw.size(); ++i) {
        const QJsonObject o = raw.at(i).toObject();
        const qint64 pid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
        if ( pid > 0 && McpPlatform::isProcessAlive(pid) ) {
            alive.append(o);
        }
    }
    return alive;
}

void
McpService::writeRegistry(const QJsonArray& sessions)
{
    modifyRegistry([&sessions](QJsonArray& out) {
        out = sessions;
    });
}

void
McpService::registerSelf()
{
    if (!_listening || _port == 0) {
        return;
    }
    QJsonObject entry;
    entry.insert(QString::fromUtf8("session_id"), _instanceId);
    entry.insert(QString::fromUtf8("mode"), QString::fromUtf8("gui"));
    entry.insert(QString::fromUtf8("host"), QString::fromUtf8("127.0.0.1"));
    entry.insert(QString::fromUtf8("port"), (int)_port);
    entry.insert(QString::fromUtf8("url"), url());
    entry.insert(QString::fromUtf8("readonly"), _readOnly);
    entry.insert(QString::fromUtf8("pid"), (double)QCoreApplication::applicationPid());
    entry.insert(QString::fromUtf8("version"), QString::fromUtf8(NATRON_VERSION_STRING));
    entry.insert(QString::fromUtf8("started"), (double)QDateTime::currentMSecsSinceEpoch());
    QString projectPath;
    try {
        const QJsonObject info = McpTools::instanceInfo(_instanceId);
        projectPath = info.value(QString::fromUtf8("project_path")).toString();
    } catch (...) {
    }
    entry.insert(QString::fromUtf8("project_path"), projectPath);

    const qint64 selfPid = QCoreApplication::applicationPid();
    const QString selfId = _instanceId;
    modifyRegistry([&entry, selfPid, &selfId](QJsonArray& sessions) {
        QJsonArray out;
        for (int i = 0; i < sessions.size(); ++i) {
            const QJsonObject o = sessions.at(i).toObject();
            const qint64 pid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
            const QString sid = o.value(QString::fromUtf8("session_id")).toString();
            if ( sid == selfId || ( pid == selfPid && o.value(QString::fromUtf8("mode")).toString() == QLatin1String("gui") ) ) {
                continue;
            }
            if ( pid > 0 && !McpPlatform::isProcessAlive(pid) ) {
                continue;
            }
            out.append(o);
        }
        out.append(entry);
        sessions = out;
    });
    _registered = true;
}

void
McpService::unregisterSelf()
{
    if (!_registered) {
        return;
    }
    const qint64 selfPid = QCoreApplication::applicationPid();
    const QString selfId = _instanceId;
    modifyRegistry([selfPid, &selfId](QJsonArray& sessions) {
        QJsonArray out;
        for (int i = 0; i < sessions.size(); ++i) {
            const QJsonObject o = sessions.at(i).toObject();
            const qint64 pid = (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1);
            const QString sid = o.value(QString::fromUtf8("session_id")).toString();
            if ( sid == selfId && pid == selfPid ) {
                continue;
            }
            out.append(o);
        }
        sessions = out;
    });
    _registered = false;
}

void
McpService::pruneSession(const QString& sessionId)
{
    modifyRegistry([&sessionId](QJsonArray& sessions) {
        QJsonArray out;
        for (int i = 0; i < sessions.size(); ++i) {
            const QJsonObject o = sessions.at(i).toObject();
            if ( o.value(QString::fromUtf8("session_id")).toString() == sessionId ) {
                continue;
            }
            out.append(o);
        }
        sessions = out;
    });
}

QJsonObject
McpService::findRegistryEntry(const QString& sessionId)
{
    const QJsonArray sessions = readRegistry();
    for (int i = 0; i < sessions.size(); ++i) {
        const QJsonObject o = sessions.at(i).toObject();
        if ( o.value(QString::fromUtf8("session_id")).toString() == sessionId ) {
            return o;
        }
    }
    return QJsonObject();
}

// ---------------------------------------------------------------------------
// construction / lifecycle

McpService*
McpService::instance()
{
    if (!g_mcpService) {
        g_mcpService = new McpService();
    }
    return g_mcpService;
}

McpService::McpService(QObject* parent)
    : QObject(parent)
    , _instanceId( QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')) )
    , _readOnly(false)
    , _initialized(false)
    , _reconciling(false)
    , _prefEnabled(true)
    , _prefPort(MCP_PREF_DEFAULT_PORT)
    , _thread(0)
    , _transport(0)
    , _listening(false)
    , _starting(false)
    , _startingPort(0)
    , _port(0)
    , _registered(false)
    , _inFlight(false)
    , _draining(false)
    , _watchdogTimer(0)
    , _modalSeen(0)
    , _modalSeenSince(0)
    , _mcpSessionCounter(0)
{
    _watchdogTimer = new QTimer(this);
    _watchdogTimer->setInterval(300);
    QObject::connect(_watchdogTimer, SIGNAL(timeout()), this, SLOT(onModalWatchdogTick()));
    _watchdogTimer->start();
}

McpService::~McpService()
{
    stopTransport();
}

void
McpService::initializeFromSettings()
{
    if (_initialized) {
        reconcile();
        return;
    }
    _initialized = true;
    SettingsPtr settings = appPTR->getCurrentSettings();
    if (settings) {
        QObject::connect(settings.get(), SIGNAL(settingChanged(KnobI*)), this, SLOT(onSettingChanged(KnobI*)));
    }
    reconcile();
}

void
McpService::shutdown()
{
    _initialized = false;
    stopTransport();
    _pending.clear();
    _inFlight = false;
    _draining = false;
}

void
McpService::restart()
{
    if (!_initialized) {
        initializeFromSettings();
        return;
    }
    if (_transport) {
        stopTransport();
    }
    reconcile();
}

void
McpService::onSettingChanged(KnobI* knob)
{
    if (!knob) {
        return;
    }
    const std::string& name = knob->getName();
    const QString n = QString::fromStdString(name);
    if ( n == QLatin1String(MCP_PREF_KNOB_ENABLED)
         || n == QLatin1String(MCP_PREF_KNOB_PORT)
         || n == QLatin1String(MCP_PREF_KNOB_READONLY)
         || n == QLatin1String(MCP_PREF_KNOB_INSTRUMENTS)
         || n == QLatin1String(MCP_PREF_KNOB_TOKEN) ) {
        reconcile();
    }
}

void
McpService::reconcile()
{
    if (!_initialized || _reconciling) {
        return;
    }
    QScopedValueRollback<bool> guard(_reconciling, true);

    SettingsPtr settings = appPTR->getCurrentSettings();
    if (!settings) {
        return;
    }
    McpPrefs prefs = readMcpPrefs(settings);
    _readOnly = prefs.readOnly;
    _instruments = McpInstrumentState::fromJson(prefs.instrumentState);
    if (prefs.enabled) {
        _token = ensureMcpAuthToken(settings);
    } else if ( !prefs.authToken.isEmpty() ) {
        _token = prefs.authToken;
    } else {
        _token = ensureMcpAuthToken(settings);
    }
    _prefEnabled = prefs.enabled;
    _prefPort = qBound(1024, prefs.port, 65535);

    if (!_prefEnabled) {
        stopTransport();
        Q_EMIT statusChanged();
        return;
    }

    if (_starting || _listening) {
        if (_startingPort == _prefPort) {
            Q_EMIT statusChanged();
            return;
        }
        stopTransport();
    }
    startTransport(_prefPort);
}

void
McpService::startTransport(int preferredPort)
{
    if (_transport || _thread) {
        stopTransport();
    }
    _starting = true;
    _startingPort = preferredPort;
    _listening = false;
    _port = 0;
    _lastError.clear();

    _thread = new QThread();
    _transport = new McpHttpTransport();
    _transport->moveToThread(_thread);

    QObject::connect(_transport, &McpHttpTransport::listening, this, &McpService::onTransportListening, Qt::QueuedConnection);
    QObject::connect(_transport, &McpHttpTransport::listenFailed, this, &McpService::onTransportListenFailed, Qt::QueuedConnection);
    QObject::connect(_transport, &McpHttpTransport::requestReceived, this, &McpService::onHttpRequest, Qt::QueuedConnection);
    QObject::connect(this, &McpService::httpResponseReady, _transport, &McpHttpTransport::respond, Qt::QueuedConnection);
    QObject::connect(_thread, &QThread::finished, _transport, &QObject::deleteLater);

    _thread->start();
    McpHttpTransport* tr = _transport;
    const quint16 port = (quint16)preferredPort;
    QMetaObject::invokeMethod(tr, [tr, port]() {
        tr->start(port, 50);
    }, Qt::QueuedConnection);

    Q_EMIT statusChanged();
}

void
McpService::stopTransport()
{
    if (_transport && _thread && _thread->isRunning()) {
        QMetaObject::invokeMethod(_transport, "stop", Qt::BlockingQueuedConnection);
    }
    if (_thread) {
        _thread->quit();
        _thread->wait(5000);
    }
    _transport = 0; // deleted by the thread-finished -> deleteLater connection
    if (_thread) {
        delete _thread;
        _thread = 0;
    }
    unregisterSelf();
    _starting = false;
    _listening = false;
    _port = 0;
    _pending.clear();
    _inFlight = false;
    _draining = false;
    if (_watchdogTimer) {
        _modalSeen = 0;
    }
}

void
McpService::onTransportListening(quint16 port)
{
    _starting = false;
    _listening = true;
    _port = port;
    _lastError.clear();
    registerSelf();
    QJsonObject hello;
    hello.insert(QString::fromUtf8("session_id"), _instanceId);
    hello.insert(QString::fromUtf8("mode"), QString::fromUtf8("gui"));
    hello.insert(QString::fromUtf8("port"), (int)port);
    hello.insert(QString::fromUtf8("url"), url());
    addEvent(QString::fromUtf8("hello"), hello);
    Q_EMIT statusChanged();
}

void
McpService::onTransportListenFailed(const QString& error)
{
    _starting = false;
    _listening = false;
    _port = 0;
    _lastError = error;
    QJsonObject data;
    data.insert(QString::fromUtf8("error"), error);
    addEvent(QString::fromUtf8("error"), data);
    Q_EMIT statusChanged();
}

QString
McpService::url() const
{
    if (_listening && _port != 0) {
        return QString::fromUtf8("http://127.0.0.1:%1/mcp").arg((int)_port);
    }
    return QString();
}

QString
McpService::statusText() const
{
    if (!_initialized) {
        return QString::fromUtf8("Not initialized");
    }
    if (!_prefEnabled) {
        return QString::fromUtf8("Disabled");
    }
    if (_listening) {
        return QString::fromUtf8("Running at %1").arg( url() );
    }
    if (_starting) {
        return QString::fromUtf8("Starting...");
    }
    if ( !_lastError.isEmpty() ) {
        return QString::fromUtf8("Error: %1").arg(_lastError);
    }
    return QString::fromUtf8("Stopped");
}

void
McpService::updateWatchdogTimer()
{
    if ( _watchdogTimer && !_watchdogTimer->isActive() ) {
        _watchdogTimer->start();
    }
}

// ---------------------------------------------------------------------------
// events / audit

void
McpService::addEvent(const QString& name, const QJsonObject& data)
{
    QJsonObject e;
    e.insert(QString::fromUtf8("event"), name);
    e.insert(QString::fromUtf8("ts"), (double)QDateTime::currentMSecsSinceEpoch() / 1000.0);
    e.insert(QString::fromUtf8("data"), data);
    _events.append(e);
    while ( _events.size() > 200 ) {
        _events.removeAt(0);
    }
}

void
McpService::auditTool(const QString& tool, const QJsonObject& args, bool ok, qint64 durationMs, const QString& detail)
{
    Q_UNUSED(args);
    QJsonObject record;
    record.insert(QString::fromUtf8("ts"), (double)QDateTime::currentMSecsSinceEpoch() / 1000.0);
    record.insert(QString::fromUtf8("op"), tool);
    record.insert(QString::fromUtf8("ok"), ok);
    record.insert(QString::fromUtf8("duration_ms"), (double)durationMs);
    if ( !detail.isEmpty() ) {
        record.insert(QString::fromUtf8("detail"), detail.left(2000));
    }
    const QString path = auditDir() + QString::fromUtf8("/audit-%1.jsonl").arg(_instanceId);
    QFile f(path);
    if ( f.open(QIODevice::WriteOnly | QIODevice::Append) ) {
        f.write( QJsonDocument(record).toJson(QJsonDocument::Compact) );
        f.write("\n");
        f.close();
    }
}

// ---------------------------------------------------------------------------
// HTTP entry

void
McpService::onHttpRequest(quint64 connId,
                          const QByteArray& method,
                          const QByteArray& target,
                          const QByteArray& headersBlock,
                          const QByteArray& body)
{
    const QMap<QString, QString> headers = parseHeaderBlock(headersBlock);

    const auto respond = [this, connId](int status, const QByteArray& contentType, const QByteArray& respBody, const QByteArray& extra = QByteArray()) {
        Q_EMIT httpResponseReady(connId, status, contentType, respBody, extra);
    };

    QByteArray path = target;
    const int queryPos = path.indexOf('?');
    if (queryPos >= 0) {
        path.truncate(queryPos);
    }

    // DNS rebinding / cross-origin protection: loopback host and origin only.
    if ( headers.contains(QString::fromUtf8("host")) ) {
        const QString host = hostOnly( headers.value(QString::fromUtf8("host")) );
        if ( !isLoopbackHost(host) ) {
            respond(403, QByteArray("text/plain; charset=utf-8"), QByteArray("Forbidden host"));
            return;
        }
    }
    if ( headers.contains(QString::fromUtf8("origin")) ) {
        const QString origin = headers.value(QString::fromUtf8("origin")).trimmed();
        if ( !origin.isEmpty() ) {
            const QUrl u(origin);
            if ( !u.isValid() || !isLoopbackHost( u.host().toLower() ) ) {
                respond(403, QByteArray("text/plain; charset=utf-8"), QByteArray("Forbidden origin"));
                return;
            }
        }
    }

    if ( path != QByteArray("/mcp") ) {
        respond(404, QByteArray("text/plain; charset=utf-8"), QByteArray("Not found"));
        return;
    }

    // Authentication (per-user stable bearer token).
    if ( !_token.isEmpty() ) {
        const QString auth = headers.value(QString::fromUtf8("authorization"));
        const QString prefix = QString::fromUtf8("Bearer ");
        if ( !auth.startsWith(prefix, Qt::CaseInsensitive) || auth.mid(prefix.size()) != _token ) {
            respond(401, QByteArray("application/json"),
                    QByteArray("{\"error\":\"unauthorized\"}"),
                    QByteArray("WWW-Authenticate: Bearer\r\n"));
            return;
        }
    }

    if (method == QByteArray("GET")) {
        respond(405, QByteArray("text/plain; charset=utf-8"), QByteArray("Method Not Allowed"),
                QByteArray("Allow: POST, DELETE\r\n"));
        return;
    }
    if (method == QByteArray("DELETE")) {
        const QString sid = headers.value(QString::fromUtf8("mcp-session-id"));
        if ( !sid.isEmpty() ) {
            _mcpSessions.remove(sid);
        }
        respond(204, QByteArray(), QByteArray());
        return;
    }
    if (method != QByteArray("POST")) {
        respond(405, QByteArray("text/plain; charset=utf-8"), QByteArray("Method Not Allowed"),
                QByteArray("Allow: POST, DELETE\r\n"));
        return;
    }

    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
    if ( perr.error != QJsonParseError::NoError || ( !doc.isObject() && !doc.isArray() ) ) {
        respond(400, QByteArray("application/json"),
                QByteArray("{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Parse error\"}}"));
        return;
    }

    PendingRequest p;
    p.connId = connId;
    p.doc = doc;
    p.headers = headers;

    if (_inFlight) {
        if ( isHighPriorityDoc(doc) ) {
            // Session/modal recovery must stay reachable while an op is in
            // flight (possibly inside a modal nested loop).
            processPendingRequest(p);
        } else {
            _pending.append(p);
        }
        return;
    }

    if (_draining) {
        processPendingRequest(p);
        return;
    }
    QScopedValueRollback<bool> drainGuard(_draining, true);
    processPendingRequest(p);
    while ( !_pending.isEmpty() && !_inFlight ) {
        PendingRequest q = _pending.takeFirst();
        processPendingRequest(q);
    }
}

void
McpService::processPendingRequest(const PendingRequest& p)
{
    executeJsonRpc(p);
}

// ---------------------------------------------------------------------------
// JSON-RPC

QJsonObject
McpService::jsonRpcError(const QJsonValue& id, int code, const QString& message) const
{
    QJsonObject err;
    err.insert(QString::fromUtf8("code"), code);
    err.insert(QString::fromUtf8("message"), message);
    QJsonObject resp;
    resp.insert(QString::fromUtf8("jsonrpc"), QString::fromUtf8("2.0"));
    resp.insert(QString::fromUtf8("id"), id.isUndefined() ? QJsonValue(QJsonValue::Null) : id);
    resp.insert(QString::fromUtf8("error"), err);
    return resp;
}

QJsonObject
McpService::toolResult(bool isError, const QJsonValue& valueOrText)
{
    QJsonObject r;
    QJsonArray content;
    QJsonObject item;
    item.insert(QString::fromUtf8("type"), QString::fromUtf8("text"));
    if (isError) {
        item.insert(QString::fromUtf8("text"), valueOrText.isString() ? valueOrText.toString() : compactJson(valueOrText));
        r.insert(QString::fromUtf8("isError"), true);
    } else {
        item.insert(QString::fromUtf8("text"), compactJson(valueOrText));
        r.insert(QString::fromUtf8("isError"), false);
        if ( valueOrText.isObject() ) {
            r.insert(QString::fromUtf8("structuredContent"), valueOrText.toObject());
        }
    }
    content.append(item);
    r.insert(QString::fromUtf8("content"), content);
    return r;
}

QStringList
McpService::enabledToolNames() const
{
    QStringList out;
    const QVector<McpToolInfo>& catalog = mcpToolCatalog();
    for (int i = 0; i < catalog.size(); ++i) {
        if ( _instruments.effectiveEnabled(catalog[i]) ) {
            out.append(catalog[i].name);
        }
    }
    return out;
}

void
McpService::executeJsonRpc(const PendingRequest& p)
{
    if ( p.doc.isObject() ) {
        QJsonObject resp;
        bool hasResp = false;
        QByteArray extra;
        processSingle(p.doc.object(), p.headers, &resp, &hasResp, &extra);
        if (!hasResp) {
            Q_EMIT httpResponseReady(p.connId, 202, QByteArray(), QByteArray(), extra);
            return;
        }
        Q_EMIT httpResponseReady(p.connId, 200, QByteArray("application/json"),
                                 QJsonDocument(resp).toJson(QJsonDocument::Compact), extra);
        return;
    }
    if ( p.doc.isArray() ) {
        const QJsonArray arr = p.doc.array();
        QJsonArray out;
        QByteArray extra;
        for (int i = 0; i < arr.size(); ++i) {
            if ( !arr.at(i).isObject() ) {
                out.append( jsonRpcError(QJsonValue(QJsonValue::Null), -32600, QString::fromUtf8("Invalid Request")) );
                continue;
            }
            QJsonObject resp;
            bool hasResp = false;
            processSingle(arr.at(i).toObject(), p.headers, &resp, &hasResp, &extra);
            if (hasResp) {
                out.append(resp);
            }
        }
        if ( out.isEmpty() ) {
            Q_EMIT httpResponseReady(p.connId, 202, QByteArray(), QByteArray(), extra);
            return;
        }
        Q_EMIT httpResponseReady(p.connId, 200, QByteArray("application/json"),
                                 QJsonDocument(out).toJson(QJsonDocument::Compact), extra);
        return;
    }
    Q_EMIT httpResponseReady(p.connId, 400, QByteArray("application/json"),
                             QByteArray("{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Parse error\"}}"),
                             QByteArray());
}

bool
McpService::processSingle(const QJsonObject& msg,
                          const QMap<QString, QString>& headers,
                          QJsonObject* responseOut,
                          bool* hasResponse,
                          QByteArray* extraHeadersOut)
{
    Q_UNUSED(headers);
    const bool hasId = msg.contains(QString::fromUtf8("id"));
    if (!hasId) {
        *hasResponse = false;
        return true;
    }
    *hasResponse = true;
    const QJsonValue idVal = msg.value(QString::fromUtf8("id"));
    const QString method = msg.value(QString::fromUtf8("method")).toString();
    if ( method.isEmpty() ) {
        *responseOut = jsonRpcError(idVal, -32600, QString::fromUtf8("Invalid Request"));
        return true;
    }

    QJsonValue result;
    bool hasResult = true;

    if (method == QLatin1String("initialize")) {
        const QJsonObject params = msg.value(QString::fromUtf8("params")).toObject();
        QString proto = params.value(QString::fromUtf8("protocolVersion")).toString();
        const QStringList supported = QStringList()
            << QString::fromUtf8("2024-11-05")
            << QString::fromUtf8("2025-03-26")
            << QString::fromUtf8("2025-06-18");
        if ( !supported.contains(proto) ) {
            proto = QString::fromUtf8("2025-03-26");
        }
        const QString sid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QJsonObject sessionInfo;
        sessionInfo.insert(QString::fromUtf8("protocol"), proto);
        sessionInfo.insert(QString::fromUtf8("created"), (double)QDateTime::currentMSecsSinceEpoch());
        sessionInfo.insert(QString::fromUtf8("client"), params.value(QString::fromUtf8("clientInfo")).toObject());
        _mcpSessions.insert(sid, sessionInfo);
        *extraHeadersOut += "Mcp-Session-Id: " + sid.toUtf8() + "\r\n";

        QJsonObject caps;
        caps.insert(QString::fromUtf8("tools"), QJsonObject());
        QJsonObject serverInfo;
        serverInfo.insert(QString::fromUtf8("name"), QString::fromUtf8("natron-mcp"));
        serverInfo.insert(QString::fromUtf8("title"), QString::fromUtf8("Natron"));
        serverInfo.insert(QString::fromUtf8("version"), QString::fromUtf8(NATRON_VERSION_STRING));
        QJsonObject res;
        res.insert(QString::fromUtf8("protocolVersion"), proto);
        res.insert(QString::fromUtf8("capabilities"), caps);
        res.insert(QString::fromUtf8("serverInfo"), serverInfo);
        res.insert(QString::fromUtf8("instructions"),
                   QString::fromUtf8("Built-in Natron MCP server. Tools operate on the running Natron GUI instance. "
                                     "Use sessions_list to discover other Natron windows."));
        result = res;
    } else if (method == QLatin1String("ping")) {
        result = QJsonObject();
    } else if (method == QLatin1String("tools/list")) {
        QJsonArray toolsArr;
        const QVector<McpToolInfo>& catalog = mcpToolCatalog();
        for (int i = 0; i < catalog.size(); ++i) {
            if ( !_instruments.effectiveEnabled(catalog[i]) ) {
                continue;
            }
            QJsonObject t;
            t.insert(QString::fromUtf8("name"), catalog[i].name);
            t.insert(QString::fromUtf8("description"), catalog[i].description);
            t.insert(QString::fromUtf8("inputSchema"), catalog[i].inputSchema);
            toolsArr.append(t);
        }
        QJsonObject res;
        res.insert(QString::fromUtf8("tools"), toolsArr);
        result = res;
    } else if (method == QLatin1String("tools/call")) {
        const QJsonValue paramsVal = msg.value(QString::fromUtf8("params"));
        const QJsonObject params = paramsVal.toObject();
        const QString name = params.value(QString::fromUtf8("name")).toString();
        const QJsonValue argsVal = params.value(QString::fromUtf8("arguments"));
        if ( name.isEmpty() || ( !argsVal.isUndefined() && !argsVal.isNull() && !argsVal.isObject() ) ) {
            *responseOut = jsonRpcError(idVal, -32602, QString::fromUtf8("Invalid params"));
            return true;
        }
        const QJsonObject args = argsVal.isObject() ? argsVal.toObject() : QJsonObject();
        bool isErr = false;
        QString errText;
        result = executeTool(name, args, &isErr, &errText);
    } else if (method == QLatin1String("resources/list")) {
        QJsonObject res;
        res.insert(QString::fromUtf8("resources"), QJsonArray());
        result = res;
    } else if (method == QLatin1String("resources/templates/list")) {
        QJsonObject res;
        res.insert(QString::fromUtf8("resourceTemplates"), QJsonArray());
        result = res;
    } else if (method == QLatin1String("prompts/list")) {
        QJsonObject res;
        res.insert(QString::fromUtf8("prompts"), QJsonArray());
        result = res;
    } else if (method == QLatin1String("logging/setLevel")) {
        result = QJsonObject();
    } else if ( method.startsWith(QString::fromUtf8("notifications/")) ) {
        result = QJsonObject();
    } else {
        *responseOut = jsonRpcError(idVal, -32601, QString::fromUtf8("Method not found: ") + method);
        return true;
    }

    QJsonObject resp;
    resp.insert(QString::fromUtf8("jsonrpc"), QString::fromUtf8("2.0"));
    resp.insert(QString::fromUtf8("id"), idVal);
    if (hasResult) {
        resp.insert(QString::fromUtf8("result"), result);
    }
    *responseOut = resp;
    return true;
}

// ---------------------------------------------------------------------------
// tool execution

QJsonObject
McpService::executeTool(const QString& tool,
                        const QJsonObject& arguments,
                        bool* isError,
                        QString* errorText)
{
    *isError = false;
    errorText->clear();

    const McpToolInfo* spec = findMcpTool(tool);
    if (!spec) {
        *isError = true;
        *errorText = QString::fromUtf8("Unknown tool: ") + tool;
        return toolResult(true, *errorText);
    }
    if ( !_instruments.effectiveEnabled(*spec) ) {
        *isError = true;
        *errorText = QString::fromUtf8("Tool '%1' is disabled in the Natron MCP instrument preferences.").arg(tool);
        return toolResult(true, *errorText);
    }
    // Read-only protects the project; host/session recovery and modal
    // management stay available so a stuck dialog or instance can be handled.
    const bool readOnlyExempt = tool.startsWith(QString::fromUtf8("sessions_"))
                                || tool == QLatin1String("session_kill")
                                || tool == QLatin1String("session_restart")
                                || tool == QLatin1String("session_modal_status")
                                || tool == QLatin1String("session_modal_dismiss");
    if (_readOnly && !spec->readOnly && !readOnlyExempt) {
        *isError = true;
        *errorText = QString::fromUtf8("session is readonly; denied tool: ") + tool;
        return toolResult(true, *errorText);
    }

    // Lifecycle tools without a "session" target argument always run locally.
    // Everything else (including session_info / session_modal_* / events_poll)
    // is proxied to the target instance when the caller passes another session.
    const bool isLocalLifecycleTool = (tool == QLatin1String("sessions_list"))
                                      || (tool == QLatin1String("sessions_spawn"))
                                      || (tool == QLatin1String("session_kill"))
                                      || (tool == QLatin1String("session_restart"));
    const QString targetSession = arguments.value(QString::fromUtf8("session")).toString();
    if ( !targetSession.isEmpty() && targetSession != _instanceId && !isLocalLifecycleTool ) {
        const QJsonObject entry = findRegistryEntry(targetSession);
        if ( entry.isEmpty() ) {
            *isError = true;
            *errorText = QString::fromUtf8("session not found or not reachable: ") + targetSession;
            return toolResult(true, *errorText);
        }
        QJsonObject proxiedArgs = arguments;
        proxiedArgs.remove(QString::fromUtf8("session"));
        QElapsedTimer timer;
        timer.start();
        QJsonValue res;
        QString err;
        const bool ok = proxyToolCall(entry, tool, proxiedArgs, &res, &err);
        auditTool(tool, arguments, ok, timer.elapsed(), err);
        if (!ok) {
            *isError = true;
            *errorText = err;
            return toolResult(true, err);
        }
        return toolResult(false, res);
    }

    QScopedValueRollback<bool> inFlightGuard(_inFlight, true);
    QElapsedTimer timer;
    timer.start();
    bool ok = true;
    QString detail;
    QJsonValue result;
    try {
        if (tool == QLatin1String("sessions_list")) {
            result = toolSessionsList();
        } else if (tool == QLatin1String("sessions_spawn")) {
            result = toolSessionsSpawn(arguments);
        } else if (tool == QLatin1String("session_kill")) {
            result = toolSessionKill(arguments);
        } else if (tool == QLatin1String("session_restart")) {
            result = toolSessionRestart(arguments);
        } else if (tool == QLatin1String("events_poll")) {
            result = toolEventsPoll(arguments);
        } else {
            result = McpTools::call(tool, arguments, _instanceId);
        }
    } catch (const McpToolError& e) {
        ok = false;
        detail = e.message();
    } catch (const std::exception& e) {
        ok = false;
        detail = QString::fromUtf8(e.what());
    } catch (...) {
        ok = false;
        detail = QString::fromUtf8("unknown error");
    }
    auditTool(tool, arguments, ok, timer.elapsed(), detail);
    if (!ok) {
        *isError = true;
        *errorText = detail;
        return toolResult(true, detail);
    }
    return toolResult(false, result);
}

// ---------------------------------------------------------------------------
// native session lifecycle tools

QJsonValue
McpService::toolSessionsList()
{
    const QJsonArray sessions = readRegistry();
    QJsonArray out;
    for (int i = 0; i < sessions.size(); ++i) {
        const QJsonObject o = sessions.at(i).toObject();
        QJsonObject s;
        s.insert(QString::fromUtf8("session_id"), o.value(QString::fromUtf8("session_id")));
        s.insert(QString::fromUtf8("mode"), o.value(QString::fromUtf8("mode")));
        s.insert(QString::fromUtf8("host"), o.value(QString::fromUtf8("host")));
        s.insert(QString::fromUtf8("port"), o.value(QString::fromUtf8("port")));
        s.insert(QString::fromUtf8("readonly"), o.value(QString::fromUtf8("readonly")));
        s.insert(QString::fromUtf8("pid"), o.value(QString::fromUtf8("pid")));
        if ( o.contains(QString::fromUtf8("url")) ) {
            s.insert(QString::fromUtf8("url"), o.value(QString::fromUtf8("url")));
        }
        if ( o.contains(QString::fromUtf8("project_path")) ) {
            s.insert(QString::fromUtf8("project_path"), o.value(QString::fromUtf8("project_path")));
        }
        out.append(s);
    }
    QJsonObject res;
    res.insert(QString::fromUtf8("sessions"), out);
    return res;
}

QJsonValue
McpService::toolSessionsSpawn(const QJsonObject& args)
{
    const QString mode = args.value(QString::fromUtf8("mode")).toString(QString::fromUtf8("gui")).trimmed().toLower();
    if (mode != QLatin1String("gui") && !mode.isEmpty()) {
        QJsonObject res;
        res.insert(QString::fromUtf8("spawned"), false);
        res.insert(QString::fromUtf8("error"),
                   QString::fromUtf8("mode '%1' is not supported by the built-in MCP server; only \"gui\" sessions are available "
                                     "(use the NatronRenderer CLI for headless rendering)").arg(mode));
        return res;
    }
    double timeoutS = args.value(QString::fromUtf8("timeout")).toDouble(120.0);
    if (timeoutS <= 0.) {
        timeoutS = 120.0;
    }
    const QString exe = QCoreApplication::applicationFilePath();
    const qint64 pid = McpPlatform::spawnDetached(exe, QStringList(), QCoreApplication::applicationDirPath());
    if (pid <= 0) {
        QJsonObject res;
        res.insert(QString::fromUtf8("spawned"), false);
        res.insert(QString::fromUtf8("error"), QString::fromUtf8("failed to launch ") + exe);
        return res;
    }

    QElapsedTimer timer;
    timer.start();
    const qint64 deadlineMs = (qint64)(timeoutS * 1000.0);
    for (;;) {
        const QJsonArray sessions = readRegistry();
        for (int i = 0; i < sessions.size(); ++i) {
            const QJsonObject o = sessions.at(i).toObject();
            if ( (qint64)o.value(QString::fromUtf8("pid")).toDouble(-1) == pid ) {
                QJsonObject res;
                res.insert(QString::fromUtf8("spawned"), true);
                res.insert(QString::fromUtf8("mode"), QString::fromUtf8("gui"));
                res.insert(QString::fromUtf8("pid"), (double)pid);
                res.insert(QString::fromUtf8("session_id"), o.value(QString::fromUtf8("session_id")));
                res.insert(QString::fromUtf8("host"), QString::fromUtf8("127.0.0.1"));
                res.insert(QString::fromUtf8("port"), o.value(QString::fromUtf8("port")));
                res.insert(QString::fromUtf8("url"), o.value(QString::fromUtf8("url")));
                return res;
            }
        }
        if ( !McpPlatform::isProcessAlive(pid) ) {
            QJsonObject res;
            res.insert(QString::fromUtf8("spawned"), false);
            res.insert(QString::fromUtf8("pid"), (double)pid);
            res.insert(QString::fromUtf8("error"), QString::fromUtf8("spawned Natron process exited before registering its MCP server"));
            return res;
        }
        if (timer.elapsed() >= deadlineMs) {
            QJsonObject res;
            res.insert(QString::fromUtf8("spawned"), false);
            res.insert(QString::fromUtf8("pid"), (double)pid);
            res.insert(QString::fromUtf8("error"), QString::fromUtf8("timed out waiting for the spawned Natron instance to register"));
            return res;
        }
        QEventLoop loop;
        QTimer::singleShot(250, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return QJsonValue();
}

QJsonValue
McpService::toolSessionKill(const QJsonObject& args)
{
    const QString sid = args.value(QString::fromUtf8("session_id")).toString();
    double timeoutS = args.value(QString::fromUtf8("timeout")).toDouble(10.0);
    if (timeoutS <= 0.) {
        timeoutS = 10.0;
    }
    const QJsonObject entry = findRegistryEntry(sid);
    if ( entry.isEmpty() ) {
        QJsonObject res;
        res.insert(QString::fromUtf8("killed"), false);
        res.insert(QString::fromUtf8("session_id"), sid);
        res.insert(QString::fromUtf8("note"), QString::fromUtf8("session not registered"));
        return res;
    }
    const qint64 pid = (qint64)entry.value(QString::fromUtf8("pid")).toDouble(-1);
    if ( !McpPlatform::isProcessAlive(pid) ) {
        pruneSession(sid);
        QJsonObject res;
        res.insert(QString::fromUtf8("killed"), true);
        res.insert(QString::fromUtf8("session_id"), sid);
        res.insert(QString::fromUtf8("pid"), (double)pid);
        res.insert(QString::fromUtf8("note"), QString::fromUtf8("process already dead; registry entry pruned"));
        return res;
    }
    if ( sid == _instanceId || pid == QCoreApplication::applicationPid() ) {
        QTimer::singleShot(150, []() {
            QCoreApplication::quit();
        });
        QJsonObject res;
        res.insert(QString::fromUtf8("killed"), true);
        res.insert(QString::fromUtf8("session_id"), sid);
        res.insert(QString::fromUtf8("pid"), (double)pid);
        res.insert(QString::fromUtf8("note"), QString::fromUtf8("shutting down this instance"));
        return res;
    }
    const bool dead = McpPlatform::terminateProcess(pid, (int)(timeoutS * 1000.0));
    if (dead) {
        pruneSession(sid);
        QJsonObject res;
        res.insert(QString::fromUtf8("killed"), true);
        res.insert(QString::fromUtf8("session_id"), sid);
        res.insert(QString::fromUtf8("pid"), (double)pid);
        return res;
    }
    QJsonObject res;
    res.insert(QString::fromUtf8("killed"), false);
    res.insert(QString::fromUtf8("session_id"), sid);
    res.insert(QString::fromUtf8("pid"), (double)pid);
    res.insert(QString::fromUtf8("error"), QString::fromUtf8("failed to terminate process"));
    return res;
}

QJsonValue
McpService::toolSessionRestart(const QJsonObject& args)
{
    const QString sid = args.value(QString::fromUtf8("session_id")).toString();
    QString mode = args.value(QString::fromUtf8("mode")).toString().trimmed().toLower();
    const double timeoutS = args.value(QString::fromUtf8("timeout")).toDouble(120.0);

    QJsonObject previous;
    previous.insert(QString::fromUtf8("killed"), false);
    bool restartingSelf = false;
    if ( !sid.isEmpty() ) {
        const QJsonObject entry = findRegistryEntry(sid);
        if ( !entry.isEmpty() ) {
            if ( mode.isEmpty() ) {
                mode = entry.value(QString::fromUtf8("mode")).toString().toLower();
            }
            if ( sid == _instanceId || (qint64)entry.value(QString::fromUtf8("pid")).toDouble(-1) == QCoreApplication::applicationPid() ) {
                restartingSelf = true;
                previous.insert(QString::fromUtf8("killed"), true);
                previous.insert(QString::fromUtf8("session_id"), sid);
                previous.insert(QString::fromUtf8("pid"), (double)QCoreApplication::applicationPid());
            } else {
                QJsonObject killArgs;
                killArgs.insert(QString::fromUtf8("session_id"), sid);
                killArgs.insert(QString::fromUtf8("timeout"), 10.0);
                previous = toolSessionKill(killArgs).toObject();
                if ( !previous.value(QString::fromUtf8("killed")).toBool() ) {
                    QJsonObject res;
                    res.insert(QString::fromUtf8("restarted"), false);
                    res.insert(QString::fromUtf8("previous"), previous);
                    res.insert(QString::fromUtf8("error"), QString::fromUtf8("failed to kill the previous session"));
                    return res;
                }
            }
        }
    }
    if ( mode.isEmpty() ) {
        mode = QString::fromUtf8("gui");
    }
    if (mode != QLatin1String("gui")) {
        QJsonObject res;
        res.insert(QString::fromUtf8("restarted"), false);
        res.insert(QString::fromUtf8("previous"), previous);
        res.insert(QString::fromUtf8("error"), QString::fromUtf8("only \"gui\" sessions can be restarted by the built-in MCP server"));
        return res;
    }
    QJsonObject spawnArgs;
    spawnArgs.insert(QString::fromUtf8("mode"), QString::fromUtf8("gui"));
    spawnArgs.insert(QString::fromUtf8("timeout"), timeoutS);
    const QJsonObject spawned = toolSessionsSpawn(spawnArgs).toObject();
    if (restartingSelf) {
        // The old instance exits after the response has been queued.
        QTimer::singleShot(300, []() {
            QCoreApplication::quit();
        });
    }
    if ( !spawned.value(QString::fromUtf8("spawned")).toBool() ) {
        QJsonObject res;
        res.insert(QString::fromUtf8("restarted"), false);
        res.insert(QString::fromUtf8("previous"), previous);
        res.insert(QString::fromUtf8("error"), spawned.value(QString::fromUtf8("error")));
        res.insert(QString::fromUtf8("session"), spawned);
        return res;
    }
    QJsonObject res;
    res.insert(QString::fromUtf8("restarted"), true);
    res.insert(QString::fromUtf8("previous"), previous);
    res.insert(QString::fromUtf8("session"), spawned);
    return res;
}

QJsonValue
McpService::toolEventsPoll(const QJsonObject& args)
{
    int limit = args.value(QString::fromUtf8("limit")).toInt(20);
    if (limit < 0) {
        limit = 20;
    }
    const int n = _events.size();
    const int start = qMax(0, n - limit);
    QJsonArray out;
    for (int i = start; i < n; ++i) {
        out.append(_events.at(i));
    }
    QJsonObject res;
    res.insert(QString::fromUtf8("events"), out);
    return res;
}

// ---------------------------------------------------------------------------
// cross-instance proxy

bool
McpService::proxyToolCall(const QJsonObject& entry,
                          const QString& tool,
                          const QJsonObject& arguments,
                          QJsonValue* resultOut,
                          QString* errorOut)
{
    QString urlStr = entry.value(QString::fromUtf8("url")).toString();
    if ( urlStr.isEmpty() ) {
        const int port = entry.value(QString::fromUtf8("port")).toInt();
        const QString host = entry.value(QString::fromUtf8("host")).toString(QString::fromUtf8("127.0.0.1"));
        if (port <= 0) {
            *errorOut = QString::fromUtf8("target session has no reachable HTTP endpoint");
            return false;
        }
        urlStr = QString::fromUtf8("http://%1:%2/mcp").arg(host).arg(port);
    }

    QJsonObject params;
    params.insert(QString::fromUtf8("name"), tool);
    params.insert(QString::fromUtf8("arguments"), arguments);
    QJsonObject reqObj;
    reqObj.insert(QString::fromUtf8("jsonrpc"), QString::fromUtf8("2.0"));
    reqObj.insert(QString::fromUtf8("id"), 1);
    reqObj.insert(QString::fromUtf8("method"), QString::fromUtf8("tools/call"));
    reqObj.insert(QString::fromUtf8("params"), params);

    QNetworkAccessManager nam;
    QNetworkRequest req{ QUrl(urlStr) };
    req.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromUtf8("application/json"));
    if ( !_token.isEmpty() ) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + _token.toUtf8());
    }
    QNetworkReply* reply = nam.post(req, QJsonDocument(reqObj).toJson(QJsonDocument::Compact));
    if (!reply) {
        *errorOut = QString::fromUtf8("failed to create HTTP request");
        return false;
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(30000);
    loop.exec();
    if ( reply->isRunning() ) {
        reply->abort();
        reply->deleteLater();
        *errorOut = QString::fromUtf8("timed out waiting for target session");
        return false;
    }
    const QByteArray data = reply->readAll();
    const QNetworkReply::NetworkError nerr = reply->error();
    const QString nerrStr = reply->errorString();
    reply->deleteLater();

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        *errorOut = QString::fromUtf8("target session returned an invalid response (%1)").arg(nerrStr);
        return false;
    }
    const QJsonObject root = doc.object();
    if ( root.contains(QString::fromUtf8("error")) ) {
        *errorOut = root.value(QString::fromUtf8("error")).toObject().value(QString::fromUtf8("message")).toString(
            QString::fromUtf8("target session returned an error"));
        return false;
    }
    Q_UNUSED(nerr);
    const QJsonObject result = root.value(QString::fromUtf8("result")).toObject();
    if ( result.value(QString::fromUtf8("isError")).toBool(false) ) {
        const QJsonArray content = result.value(QString::fromUtf8("content")).toArray();
        QString text = QString::fromUtf8("target session reported a tool error");
        if ( !content.isEmpty() ) {
            text = content.at(0).toObject().value(QString::fromUtf8("text")).toString(text);
        }
        *errorOut = text;
        return false;
    }
    if ( result.value(QString::fromUtf8("structuredContent")).isObject() ) {
        *resultOut = result.value(QString::fromUtf8("structuredContent"));
        return true;
    }
    const QJsonArray content = result.value(QString::fromUtf8("content")).toArray();
    if ( !content.isEmpty() ) {
        const QString text = content.at(0).toObject().value(QString::fromUtf8("text")).toString();
        QJsonParseError terr;
        const QJsonDocument tdoc = QJsonDocument::fromJson(text.toUtf8(), &terr);
        if (terr.error == QJsonParseError::NoError && (tdoc.isObject() || tdoc.isArray())) {
            *resultOut = tdoc.isObject() ? QJsonValue(tdoc.object()) : QJsonValue(tdoc.array());
            return true;
        }
        *resultOut = text;
        return true;
    }
    *resultOut = QJsonObject();
    return true;
}

// ---------------------------------------------------------------------------
// modal watchdog

void
McpService::onModalWatchdogTick()
{
    if (!_inFlight) {
        _modalSeen = 0;
        return;
    }
    const QString policy = QString::fromLocal8Bit( qgetenv("NATRON_MCP_MODAL_POLICY") ).trimmed().toLower();
    if ( policy.isEmpty() || policy == QLatin1String("off") || policy == QLatin1String("none") || policy == QLatin1String("manual") ) {
        _modalSeen = 0;
        return;
    }
    if ( !qobject_cast<QApplication*>(QCoreApplication::instance()) ) {
        return;
    }
    QWidget* w = QApplication::activeModalWidget();
    if (!w) {
        _modalSeen = 0;
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (_modalSeen == w) {
        if (now - _modalSeenSince >= 1500) {
            try {
                McpTools::modalDismiss(policy == QLatin1String("save") ? QString::fromUtf8("save") : QString::fromUtf8("discard"));
            } catch (...) {
            }
            _modalSeen = 0;
        }
    } else {
        _modalSeen = w;
        _modalSeenSince = now;
    }
}

NATRON_NAMESPACE_EXIT
