/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPTRANSPORT_H
#define NATRON_GUI_MCP_MCPTRANSPORT_H

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Minimal HTTP/1.1 transport for the built-in MCP server.
 *
 * Lives in a dedicated worker thread: it only parses HTTP requests and
 * writes HTTP responses. Every complete request is handed to the service on
 * the main thread via requestReceived(); the service answers asynchronously
 * with respond(). One request per connection (Connection: close).
 **/
class McpHttpTransport
    : public QObject
{
    Q_OBJECT

public:

    explicit McpHttpTransport(QObject* parent = 0);
    virtual ~McpHttpTransport();

public Q_SLOTS:

    /// Binds 127.0.0.1 on the first free port in [preferred, preferred+maxAttempts).
    void start(quint16 preferredPort, int maxAttempts);

    void stop();

    void respond(quint64 connId,
                 int status,
                 const QByteArray& contentType,
                 const QByteArray& body,
                 const QByteArray& extraHeaders);

Q_SIGNALS:

    void listening(quint16 port);
    void listenFailed(const QString& error);

    void requestReceived(quint64 connId,
                         const QByteArray& method,
                         const QByteArray& target,
                         const QByteArray& headersBlock,
                         const QByteArray& body);

private Q_SLOTS:

    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:

    struct Conn
    {
        quint64 id;
        QTcpSocket* sock;
        QByteArray buffer;
        bool requestEmitted;
        bool responded;

        Conn()
            : id(0)
            , sock(0)
            , requestEmitted(false)
            , responded(false)
        {}
    };

    void processBuffer(Conn* c);
    void sendSimpleError(Conn* c, int status, const QByteArray& message);
    void cleanupConn(Conn* c);

    QTcpServer* _server;
    quint64 _nextConnId;
    QHash<QTcpSocket*, Conn*> _conns;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPTRANSPORT_H
