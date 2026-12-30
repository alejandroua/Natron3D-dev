/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpTransport.h"

#include <QHostAddress>
#include <QTimer>

NATRON_NAMESPACE_ENTER

namespace {

const int kMaxHeaderBytes = 64 * 1024;
const int kMaxBodyBytes = 32 * 1024 * 1024;

QByteArray
httpReason(int status)
{
    switch (status) {
    case 200: return QByteArray("OK");
    case 202: return QByteArray("Accepted");
    case 204: return QByteArray("No Content");
    case 400: return QByteArray("Bad Request");
    case 401: return QByteArray("Unauthorized");
    case 403: return QByteArray("Forbidden");
    case 404: return QByteArray("Not Found");
    case 405: return QByteArray("Method Not Allowed");
    case 409: return QByteArray("Conflict");
    case 411: return QByteArray("Length Required");
    case 413: return QByteArray("Payload Too Large");
    case 415: return QByteArray("Unsupported Media Type");
    case 500: return QByteArray("Internal Server Error");
    default: return QByteArray("Error");
    }
}

} // anonymous namespace

McpHttpTransport::McpHttpTransport(QObject* parent)
    : QObject(parent)
    , _server(0)
    , _nextConnId(1)
{
}

McpHttpTransport::~McpHttpTransport()
{
    stop();
}

void
McpHttpTransport::start(quint16 preferredPort, int maxAttempts)
{
    if (_server) {
        stop();
    }
    _server = new QTcpServer(this);
    QObject::connect(_server, SIGNAL(newConnection()), this, SLOT(onNewConnection()));

    const int first = qMax<int>(1024, (int)preferredPort);
    const int attempts = qMax(1, maxAttempts);
    QString lastError;
    for (int i = 0; i < attempts; ++i) {
        const int port = first + i;
        if (port > 65535) {
            break;
        }
        if ( _server->listen(QHostAddress(QHostAddress::LocalHost), (quint16)port) ) {
            Q_EMIT listening( _server->serverPort() );
            return;
        }
        lastError = _server->errorString();
    }
    _server->deleteLater();
    _server = 0;
    if ( lastError.isEmpty() ) {
        lastError = QString::fromUtf8("no free port available");
    }
    Q_EMIT listenFailed(lastError);
}

void
McpHttpTransport::stop()
{
    if (_server) {
        _server->close();
        _server->deleteLater();
        _server = 0;
    }
    const QList<Conn*> conns = _conns.values();
    _conns.clear();
    for (int i = 0; i < conns.size(); ++i) {
        Conn* c = conns[i];
        if (c->sock) {
            c->sock->disconnect(this);
            c->sock->abort();
            c->sock->deleteLater();
        }
        delete c;
    }
}

void
McpHttpTransport::onNewConnection()
{
    if (!_server) {
        return;
    }
    while ( _server->hasPendingConnections() ) {
        QTcpSocket* sock = _server->nextPendingConnection();
        if (!sock) {
            continue;
        }
        Conn* c = new Conn;
        c->id = _nextConnId++;
        c->sock = sock;
        _conns.insert(sock, c);

        QObject::connect(sock, SIGNAL(readyRead()), this, SLOT(onReadyRead()));
        QObject::connect(sock, SIGNAL(disconnected()), this, SLOT(onDisconnected()));
        if ( sock->bytesAvailable() > 0 ) {
            processBuffer(c);
        }
    }
}

void
McpHttpTransport::onReadyRead()
{
    QTcpSocket* sock = qobject_cast<QTcpSocket*>( sender() );
    if (!sock) {
        return;
    }
    QHash<QTcpSocket*, Conn*>::iterator it = _conns.find(sock);
    if ( it == _conns.end() ) {
        return;
    }
    processBuffer(it.value());
}

void
McpHttpTransport::onDisconnected()
{
    QTcpSocket* sock = qobject_cast<QTcpSocket*>( sender() );
    if (!sock) {
        return;
    }
    QHash<QTcpSocket*, Conn*>::iterator it = _conns.find(sock);
    if ( it == _conns.end() ) {
        sock->deleteLater();
        return;
    }
    Conn* c = it.value();
    _conns.erase(it);
    c->sock = 0;
    sock->deleteLater();
    delete c;
}

void
McpHttpTransport::cleanupConn(Conn* c)
{
    if (!c) {
        return;
    }
    if (c->sock) {
        QTcpSocket* sock = c->sock;
        _conns.remove(sock);
        QObject::disconnect(sock, 0, this, 0);
        sock->flush();
        sock->disconnectFromHost();
        if ( sock->state() == QAbstractSocket::UnconnectedState ) {
            sock->deleteLater();
        }
        c->sock = 0;
    }
    delete c;
}

void
McpHttpTransport::processBuffer(Conn* c)
{
    if (!c || !c->sock || c->requestEmitted || c->responded) {
        return;
    }
    c->buffer += c->sock->readAll();

    const int headerEnd = c->buffer.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        if (c->buffer.size() > kMaxHeaderBytes) {
            sendSimpleError(c, 413, QByteArray("Request headers too large"));
        }
        return;
    }
    if (headerEnd > kMaxHeaderBytes) {
        sendSimpleError(c, 413, QByteArray("Request headers too large"));
        return;
    }

    const QByteArray headerBlock = c->buffer.left(headerEnd);
    const QList<QByteArray> lines = headerBlock.split('\n');
    if ( lines.isEmpty() ) {
        sendSimpleError(c, 400, QByteArray("Malformed HTTP request"));
        return;
    }
    QByteArray requestLine = lines.at(0).trimmed();
    if ( requestLine.endsWith('\r') ) {
        requestLine.chop(1);
    }
    const QList<QByteArray> parts = requestLine.split(' ');
    if (parts.size() < 2) {
        sendSimpleError(c, 400, QByteArray("Malformed HTTP request line"));
        return;
    }
    const QByteArray method = parts.at(0).toUpper();
    const QByteArray target = parts.at(1);

    qint64 contentLength = 0;
    bool chunked = false;
    for (int i = 1; i < lines.size(); ++i) {
        QByteArray line = lines.at(i);
        if ( line.endsWith('\r') ) {
            line.chop(1);
        }
        const int colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        const QByteArray key = line.left(colon).trimmed().toLower();
        const QByteArray val = line.mid(colon + 1).trimmed();
        if (key == "content-length") {
            bool ok = false;
            contentLength = val.toLongLong(&ok);
            if (!ok || contentLength < 0) {
                sendSimpleError(c, 400, QByteArray("Invalid Content-Length"));
                return;
            }
        } else if (key == "transfer-encoding") {
            if ( val.toLower().contains("chunked") ) {
                chunked = true;
            }
        }
    }
    if (chunked) {
        sendSimpleError(c, 411, QByteArray("Chunked request bodies are not supported"));
        return;
    }
    if (contentLength > kMaxBodyBytes) {
        sendSimpleError(c, 413, QByteArray("Request body too large"));
        return;
    }
    const int bodyStart = headerEnd + 4;
    if ( c->buffer.size() < bodyStart + contentLength ) {
        // Wait for the rest of the body; the socket is not read again until
        // further data arrives via readyRead().
        return;
    }

    const QByteArray body = c->buffer.mid(bodyStart, (int)contentLength);
    c->buffer.clear();
    c->requestEmitted = true;

    // Keep a copy of the full header block (without the terminating blank
    // line) for the service to parse headers.
    Q_EMIT requestReceived(c->id, method, target, headerBlock, body);
}

void
McpHttpTransport::sendSimpleError(Conn* c, int status, const QByteArray& message)
{
    if (!c || c->responded) {
        return;
    }
    respond(c->id, status, QByteArray("text/plain; charset=utf-8"), message, QByteArray());
}

void
McpHttpTransport::respond(quint64 connId,
                          int status,
                          const QByteArray& contentType,
                          const QByteArray& body,
                          const QByteArray& extraHeaders)
{
    Conn* c = 0;
    for (QHash<QTcpSocket*, Conn*>::iterator it = _conns.begin(); it != _conns.end(); ++it) {
        if (it.value()->id == connId) {
            c = it.value();
            break;
        }
    }
    if (!c || !c->sock || c->responded) {
        return;
    }
    c->responded = true;

    QByteArray response;
    response += "HTTP/1.1 " + QByteArray::number(status) + " " + httpReason(status) + "\r\n";
    if ( !contentType.isEmpty() ) {
        response += "Content-Type: " + contentType + "\r\n";
    }
    response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    response += "Connection: close\r\n";
    response += "Cache-Control: no-store\r\n";
    if ( !extraHeaders.isEmpty() ) {
        response += extraHeaders;
    }
    response += "\r\n";
    response += body;

    c->sock->write(response);
    c->sock->flush();
    cleanupConn(c);
}

NATRON_NAMESPACE_EXIT
