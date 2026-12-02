#include "runtimecontrolserver.h"
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <sys/stat.h>

class RuntimeControlTest : public QObject
{
	Q_OBJECT
private slots:
	void requests()
	{
		QTemporaryDir directory;
		const QString path = directory.filePath("control.sock");
		int calls = 0;
		RuntimeControlServer server(this, [&](const QJsonObject &request) {
			++calls;
			Q_ASSERT(QThread::currentThread() == thread());
			return QJsonObject{{"ok", true}, {"command", request.value("command")}};
		});
		QVERIFY(server.start(path));
		struct stat info;
		QCOMPARE(::stat(path.toLocal8Bit().constData(), &info), 0);
		QCOMPARE(info.st_mode & 0777, mode_t(0700));
		const QList<QByteArray> requests = {"{\"command\":\"status\"}\n", "bad\n", "[]\n", QByteArray(16385, 'x')};
		for(int i = 0; i < requests.size(); ++i)
		{
			QLocalSocket client;
			client.connectToServer(path);
			QVERIFY(client.waitForConnected(1000));
			client.write(requests[i]);
			client.flush();
			QTRY_VERIFY_WITH_TIMEOUT(client.canReadLine(), 1500);
			const auto response = QJsonDocument::fromJson(client.readLine()).object();
			QCOMPARE(response.value("ok").toBool(), i == 0);
		}
		QCOMPARE(calls, 1);
		QLocalSocket fragmented;
		fragmented.connectToServer(path);
		QVERIFY(fragmented.waitForConnected(1000));
		fragmented.write("{}");
		fragmented.flush();
		QTest::qWait(20);
		QCOMPARE(calls, 1);
		fragmented.write(QByteArray(16381, ' ') + '\n'); // Exactly 16 KiB, including LF.
		fragmented.flush();
		QTRY_VERIFY_WITH_TIMEOUT(fragmented.canReadLine(), 1500);
		QVERIFY(QJsonDocument::fromJson(fragmented.readLine()).object().value("ok").toBool());
		QCOMPARE(calls, 2);
	}
	void conflictsAndCleanup()
	{
		QTemporaryDir directory;
		const QString path = directory.filePath("control.sock");
		{
			RuntimeControlServer first(this, [](const QJsonObject &) { return QJsonObject(); });
			QVERIFY(!first.start("relative.sock"));
			QVERIFY(first.start(path));
			RuntimeControlServer second(this, [](const QJsonObject &) { return QJsonObject(); });
			QVERIFY(!second.start(path));
			QVERIFY(QFile::exists(path));
		}
		QVERIFY(!QFile::exists(path));
		QFile file(path);
		QVERIFY(file.open(QIODevice::WriteOnly));
		file.write("preserve");
		file.close();
		RuntimeControlServer server(this, [](const QJsonObject &) { return QJsonObject(); });
		QVERIFY(!server.start(path));
		QVERIFY(file.open(QIODevice::ReadOnly));
		QCOMPARE(file.readAll(), QByteArray("preserve"));
	}
	void limits()
	{
		QTemporaryDir directory;
		RuntimeControlServer server(this, [](const QJsonObject &) { return QJsonObject{{"ok", true}}; });
		QVERIFY(server.start(directory.filePath("control.sock")));
		QList<QLocalSocket *> clients;
		for(int i = 0; i < 9; ++i)
		{
			auto *client = new QLocalSocket(this);
			clients.append(client);
			client->connectToServer(directory.filePath("control.sock"));
			QVERIFY(client->waitForConnected(1000));
			QTest::qWait(20);
		}
		QTRY_COMPARE_WITH_TIMEOUT(clients.last()->state(), QLocalSocket::UnconnectedState, 1000);
		QTRY_COMPARE_WITH_TIMEOUT(clients.first()->state(), QLocalSocket::UnconnectedState, 4000);
		qDeleteAll(clients);
	}
};
QTEST_GUILESS_MAIN(RuntimeControlTest)
#include "runtimecontrol_test.moc"
