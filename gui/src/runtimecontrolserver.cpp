#include "runtimecontrolserver.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QThread>
#include <QTimer>
#include <exception>

namespace {
constexpr qint64 MaxRequestBytes = 16 * 1024;
constexpr int MaxClients = 8;
constexpr int TimeoutMs = 3000;
QJsonObject failure(const QString &message)
{
	return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), message}};
}
}

RuntimeControlServer::RuntimeControlServer(QObject *parent,
		std::function<QJsonObject(const QJsonObject &)> handler)
	: QObject(parent), handler(std::move(handler))
{
	server.setSocketOptions(QLocalServer::UserAccessOption);
	server.setMaxPendingConnections(MaxClients);
	connect(&server, &QLocalServer::newConnection, this, &RuntimeControlServer::acceptConnections);
}

RuntimeControlServer::~RuntimeControlServer()
{
	server.close(); // QLocalServer removes only the socket it successfully opened.
	for(auto *socket : clients.values())
		socket->abort();
}

bool RuntimeControlServer::start(const QString &path)
{
	if(QThread::currentThread() != thread() || server.isListening() || !QFileInfo(path).isAbsolute())
	{
		error_string = QStringLiteral("Invalid socket path, thread, or already started");
		return false;
	}
	// Never call removeServer: even stale sockets belong to their existing owner.
	const QFileInfo entry(path);
	if(entry.exists() || entry.isSymLink())
	{
		error_string = QStringLiteral("Socket path already exists");
		return false;
	}
	if(!server.listen(path))
	{
		error_string = server.errorString();
		return false;
	}
	error_string.clear();
	return true;
}

void RuntimeControlServer::reply(QLocalSocket *socket, const QJsonObject &response)
{
	socket->setProperty("answered", true);
	socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
	socket->disconnectFromServer();
}

void RuntimeControlServer::acceptConnections()
{
	while(auto *socket = server.nextPendingConnection())
	{
		socket->setParent(this);
		if(clients.size() >= MaxClients)
		{
			socket->abort();
			socket->deleteLater();
			continue;
		}
		clients.insert(socket);
		socket->setReadBufferSize(MaxRequestBytes + 1);
		auto *timer = new QTimer(socket);
		timer->setSingleShot(true);
		connect(timer, &QTimer::timeout, socket, [socket]() { socket->abort(); });
		timer->start(TimeoutMs); // Also bounds clients that never read their response.
		connect(socket, &QLocalSocket::disconnected, this, [this, socket]() {
			clients.remove(socket);
			socket->deleteLater();
		});
		auto receive = [this, socket]() {
			if(socket->property("answered").toBool())
				return;
			if(socket->bytesAvailable() > MaxRequestBytes)
			{
				reply(socket, failure(QStringLiteral("Request exceeds 16 KiB")));
				return;
			}
			if(!socket->canReadLine())
				return;
			const QByteArray line = socket->readLine(MaxRequestBytes + 1);
			QJsonParseError error;
			const auto document = QJsonDocument::fromJson(line, &error);
			if(error.error != QJsonParseError::NoError || !document.isObject())
			{
				reply(socket, failure(QStringLiteral("Request must be a JSON object")));
				return;
			}
			try
			{
				reply(socket, handler(document.object()));
			}
			catch(const std::exception &)
			{
				reply(socket, failure(QStringLiteral("Request handler failed")));
			}
		};
		connect(socket, &QLocalSocket::readyRead, this, receive);
		receive();
	}
}
