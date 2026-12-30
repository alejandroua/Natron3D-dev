/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPSERVICE_H
#define NATRON_GUI_MCP_MCPSERVICE_H

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include "Global/Macros.h"
#include "Engine/EngineFwd.h"
#include "McpToolCatalog.h"

class QWidget;
class QThread;
class QTimer;

NATRON_NAMESPACE_ENTER

class McpHttpTransport;

/**
 * @brief Built-in MCP (Model Context Protocol) server for Natron.
 *
 * Owned by the GUI application, configured by the "MCP Server" preferences
 * page. The service listens on 127.0.0.1 only, speaks MCP Streamable HTTP at
 * /mcp, serves every tool natively (no Python provider process) and enforces
 * instrument toggles, read-only mode and authentication.
 *
 * Threading: the HTTP transport runs on a dedicated QThread; all JSON-RPC
 * handling and tool execution happens on the Qt main thread.
 **/
class McpService
    : public QObject
{
    Q_OBJECT

public:

    static McpService* instance();

    /// Called once at GUI startup (after settings are loaded).
    void initializeFromSettings();

    /// Stops the listener and unregisters this instance. Safe to call twice.
    void shutdown();

    /// Re-applies the current preferences (start/stop/restart as needed).
    void restart();

    bool isListening() const { return _listening; }
    quint16 port() const { return _port; }
    QString sessionId() const { return _instanceId; }
    QString url() const;
    QString statusText() const;
    QString authToken() const { return _token; }

Q_SIGNALS:

    void statusChanged();

    // queued to the transport thread:
    void httpResponseReady(quint64 connId,
                           int status,
                           QByteArray contentType,
                           QByteArray body,
                           QByteArray extraHeaders);

private Q_SLOTS:

    void onSettingChanged(KnobI* knob);
    void onTransportListening(quint16 port);
    void onTransportListenFailed(const QString& error);
    void onHttpRequest(quint64 connId,
                       const QByteArray& method,
                       const QByteArray& target,
                       const QByteArray& headersBlock,
                       const QByteArray& body);
    void onModalWatchdogTick();

private:

    struct PendingRequest
    {
        quint64 connId;
        QJsonDocument doc;
        QMap<QString, QString> headers;
    };

    explicit McpService(QObject* parent = 0);
    virtual ~McpService();

    void reconcile();
    void startTransport(int preferredPort);
    void stopTransport();
    void updateWatchdogTimer();

    void processPendingRequest(const PendingRequest& p);
    void executeJsonRpc(const PendingRequest& p);
    bool processSingle(const QJsonObject& msg,
                       const QMap<QString, QString>& headers,
                       QJsonObject* responseOut,
                       bool* hasResponse,
                       QByteArray* extraHeadersOut);
    QJsonObject executeTool(const QString& tool,
                            const QJsonObject& arguments,
                            bool* isError,
                            QString* errorText);
    QJsonObject jsonRpcError(const QJsonValue& id, int code, const QString& message) const;
    static QJsonObject toolResult(bool isError, const QJsonValue& valueOrText);
    QStringList enabledToolNames() const;
    void auditTool(const QString& tool, const QJsonObject& args, bool ok, qint64 durationMs, const QString& detail);
    void addEvent(const QString& name, const QJsonObject& data);

    // session lifecycle tools (native)
    QJsonValue toolSessionsList();
    QJsonValue toolSessionsSpawn(const QJsonObject& args);
    QJsonValue toolSessionKill(const QJsonObject& args);
    QJsonValue toolSessionRestart(const QJsonObject& args);
    QJsonValue toolEventsPoll(const QJsonObject& args);

    // registry
    static QString registryDir();
    static QString registryFile();
    static QString auditDir();
    QJsonArray readRegistry();
    void writeRegistry(const QJsonArray& sessions);
    void registerSelf();
    void unregisterSelf();
    void pruneSession(const QString& sessionId);
    QJsonObject findRegistryEntry(const QString& sessionId);

    // cross-instance proxying
    bool proxyToolCall(const QJsonObject& entry,
                       const QString& tool,
                       const QJsonObject& arguments,
                       QJsonValue* resultOut,
                       QString* errorOut);

    QString _instanceId;
    QString _token;
    bool _readOnly;
    bool _initialized;
    bool _reconciling;
    bool _prefEnabled;
    int _prefPort;
    McpInstrumentState _instruments;

    // transport
    QThread* _thread;
    McpHttpTransport* _transport;
    bool _listening;
    bool _starting;
    int _startingPort;
    quint16 _port;
    QString _lastError;
    bool _registered;

    // request serialization / main-thread execution
    bool _inFlight;
    QList<PendingRequest> _pending;
    bool _draining;

    // watchdog
    QTimer* _watchdogTimer;
    QWidget* _modalSeen;
    qint64 _modalSeenSince;

    // misc
    QJsonArray _events;
    int _mcpSessionCounter;
    QHash<QString, QJsonObject> _mcpSessions;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPSERVICE_H
