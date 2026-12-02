#ifndef RUNTIME_CONTROL_SERVER_H
#define RUNTIME_CONTROL_SERVER_H

#include <QObject>
#include <QJsonObject>
#include <QLocalServer>
#include <QSet>
#include <functional>

class QLocalSocket;

// One newline-delimited JSON request per connection. Construct on the GUI thread.
class RuntimeControlServer : public QObject
{
public:
	RuntimeControlServer(QObject *parent, std::function<QJsonObject(const QJsonObject &)> handler);
	~RuntimeControlServer() override;
	bool start(const QString &path);
	QString errorString() const { return error_string; }

private:
	void acceptConnections();
	void reply(QLocalSocket *socket, const QJsonObject &response);
	QLocalServer server;
	QSet<QLocalSocket *> clients;
	std::function<QJsonObject(const QJsonObject &)> handler;
	QString error_string;
};

#endif
