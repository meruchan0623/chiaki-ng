#include "runtimelog.h"
#include "sessionlog.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>
#include <thread>
#include <vector>

class RuntimeLogTest : public QObject
{
	Q_OBJECT
	qint64 cursor() { return RuntimeLog::Read({}).value("next_cursor").toInteger(); }
private slots:
	void init() { RuntimeLog::SetEnabled(false); RuntimeLog::SetEnabled(true); }
	void disabledAndDetails()
	{
		QVERIFY(!RuntimeLog::DetailsEnabled());
		RuntimeLog::SetDetailSeconds(1);
		QVERIFY(RuntimeLog::DetailsEnabled());
		QTest::qWait(1100);
		QVERIFY(!RuntimeLog::DetailsEnabled());
		RuntimeLog::SetDetailSeconds(999);
		QVERIFY(RuntimeLog::DetailsEnabled());
		RuntimeLog::SetDetailSeconds(-1);
		QVERIFY(!RuntimeLog::DetailsEnabled());
		RuntimeLog::SetEnabled(false);
		const auto before = cursor();
		RuntimeLog::Append(CHIAKI_LOG_INFO, "ignored");
		RuntimeLog::Event("ignored", {});
		RuntimeLog::SetDetailSeconds(120);
		QVERIFY(!RuntimeLog::DetailsEnabled());
		QCOMPARE(cursor(), before);
		QVERIFY(!RuntimeLog::Mark("both-click/start-shop").value("ok").toBool());
	}
	void validationAndFiltering()
	{
		const auto before = cursor();
		RuntimeLog::Append(CHIAKI_LOG_DEBUG, "Haptics debug");
		RuntimeLog::Append(CHIAKI_LOG_WARNING, "Takion network warning");
		RuntimeLog::Append(CHIAKI_LOG_INFO, "session started");
		auto filtered = RuntimeLog::Read({{"cursor", before}, {"topic", "haptics"}, {"min_level", "error"}});
		QVERIFY(filtered.value("entries").toArray().isEmpty());
		QCOMPARE(filtered.value("next_cursor").toInteger(), before + 3);
		filtered = RuntimeLog::Read({{"cursor", before}, {"topic", "network"}, {"min_level", "warning"}});
		QCOMPARE(filtered.value("entries").toArray().size(), 1);
		const auto entry = filtered.value("entries").toArray().first().toObject();
		QCOMPARE(entry.value("level").toString(), QString("warning"));
		QVERIFY(entry.contains("timestamp"));
		QVERIFY(entry.value("monotonic_us").toInteger() > 0);
		for(const auto &request : {QJsonObject{{"cursor", -1}}, QJsonObject{{"cursor", true}},
			QJsonObject{{"cursor", 1.5}}, QJsonObject{{"limit", 201}}, QJsonObject{{"limit", 0}},
			QJsonObject{{"limit", "1"}}, QJsonObject{{"topic", "unknown"}}, QJsonObject{{"topic", 1}},
			QJsonObject{{"min_level", "verbose"}}, QJsonObject{{"min_level", false}}, QJsonObject{{"unknown", 1}}})
			QVERIFY(!RuntimeLog::Read(request).value("ok").toBool());
	}
	void paginationAndTail()
	{
		const auto before = cursor();
		for(int i = 0; i < 5; ++i) RuntimeLog::Event("haptic_submission", {{"count", i}});
		auto page = RuntimeLog::Read({{"cursor", before}, {"limit", 2}});
		QCOMPARE(page.value("entries").toArray().size(), 2);
		QCOMPARE(page.value("next_cursor").toInteger(), before + 2);
		QVERIFY(page.value("truncated").toBool());
		auto next = RuntimeLog::Read({{"cursor", page.value("next_cursor")}, {"limit", 10}});
		QCOMPARE(next.value("entries").toArray().size(), 3);
		QCOMPARE(next.value("next_cursor").toInteger(), before + 5);
		page = RuntimeLog::Read({{"limit", 2}});
		QCOMPARE(page.value("entries").toArray().first().toObject().value("seq").toInteger(), before + 4);
		QCOMPARE(page.value("next_cursor").toInteger(), before + 5);
		page = RuntimeLog::Read({{"cursor", before + 100}, {"limit", 1}});
		QVERIFY(page.value("reset").toBool());
		QCOMPARE(page.value("next_cursor").toInteger(), before + 5);
		QVERIFY(page.value("pid").toInteger() > 0);
	}
	void videoProbeTopic()
	{
		const auto before = cursor();
		RuntimeLog::Event("content_frame_probe", {{"y_mad8", 0.125}}, "video");
		RuntimeLog::Event("trigger_received", {{"count", 1}});
		RuntimeLog::Event("rejected", {{"count", 1}}, "arbitrary");
		const auto result = RuntimeLog::Read({{"cursor", before}, {"topic", "video"}});
		QCOMPARE(result.value("entries").toArray().size(), 1);
		const auto entry = result.value("entries").toArray().first().toObject();
		QCOMPARE(entry.value("event").toString(), QString("content_frame_probe"));
		QCOMPARE(entry.value("fields").toObject().value("y_mad8").toDouble(), 0.125);
		QCOMPARE(result.value("next_cursor").toInteger(), before + 2);
	}
	void boundsAndOverflow()
	{
		const auto before = cursor();
		for(int i = 0; i < 2200; ++i) RuntimeLog::Append(CHIAKI_LOG_INFO, "short");
		auto result = RuntimeLog::Read({{"cursor", before}, {"limit", 200}});
		QCOMPARE(result.value("buffer_entries").toInt(), 2048);
		QVERIFY(result.value("gap").toBool());
		QVERIFY(result.value("truncated").toBool());
		for(int i = 0; i < 2200; ++i) RuntimeLog::Append(CHIAKI_LOG_INFO, QString(10000, QChar(1)));
		result = RuntimeLog::Read({{"limit", 200}});
		QVERIFY(result.value("buffer_bytes").toInt() <= 2 * 1024 * 1024);
		QVERIFY(result.value("buffer_entries").toInt() < 2048);
		for(const auto &entry : result.value("entries").toArray()) {
			QVERIFY(entry.toObject().value("record_truncated").toBool());
			QVERIFY(QJsonDocument(entry.toObject()).toJson(QJsonDocument::Compact).size() <= 4096);
		}
	}
	void markerSafety()
	{
		QVERIFY(RuntimeLog::Mark("both-click/start-shop").value("ok").toBool());
		for(const auto &label : {QString("token=sample"), QString("192.0.2.1"), QString("abcdef0123456789"),
			QString("line\nbreak"), QString("non-ascii-\u00e9"), QString(161, 'a')}) {
			const auto result = RuntimeLog::Mark(label);
			QVERIFY(!result.value("ok").toBool());
			QVERIFY(!QJsonDocument(result).toJson().contains(label.toUtf8()));
		}
	}
	void structuredBytes()
	{
		QJsonArray bytes;
		for(int i = 0; i < 10; ++i) bytes.append(i * 25);
		RuntimeLog::Event("trigger_received", {{"left_data", bytes}, {"right_data", QJsonArray{255, 0}},
			{"negative", QJsonArray{-1}}, {"too_big", QJsonArray{256}}, {"fraction", QJsonArray{1.5}},
			{"nested", QJsonArray{QJsonArray{1}}}, {"object", QJsonObject{{"private", 1}}},
			{"enum", "active"}, {"free_text", "token=sample"}});
		auto fields = RuntimeLog::Read({}).value("entries").toArray().last().toObject().value("fields").toObject();
		QCOMPARE(fields.value("left_data").toArray(), bytes);
		QCOMPARE(fields.value("right_data").toArray(), QJsonArray({255, 0}));
		for(const auto *name : {"negative", "too_big", "fraction", "nested", "object", "free_text"})
			QVERIFY(!fields.contains(name));
		QJsonArray oversized;
		for(int i = 0; i < 17; ++i) oversized.append(1);
		RuntimeLog::Event("trigger_received", {{"bytes", oversized}});
		fields = RuntimeLog::Read({}).value("entries").toArray().last().toObject().value("fields").toObject();
		QVERIFY(!fields.contains("bytes"));
	}
	void forcedSanitization()
	{
		SessionLog log(nullptr, CHIAKI_LOG_ALL, QString(), false);
		chiaki_log(log.GetChiakiLog(), CHIAKI_LOG_INFO,
			"Host IP: 192.0.2.1 account_id=synthetic-id duid: synthetic-duid 0123456789abcdef");
		const auto entries = RuntimeLog::Read({}).value("entries").toArray();
		const auto message = entries.last().toObject().value("message").toString();
		QVERIFY(!message.contains("192.0.2.1"));
		QVERIFY(!message.contains("synthetic-id"));
		QVERIFY(!message.contains("synthetic-duid"));
		QVERIFY(!message.contains("0123456789abcdef"));
		QVERIFY(message.contains("<redacted"));
	}
	void protocolDumpAndSecretSuppression()
	{
		const auto before = cursor();
		for(const auto &message : {
			QString("offset 0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f  0123456789abcdef"),
			QString("     0 52 50 2d 41 75 74 68 3a 20 73 79 6e 74 68 65 74 RP-Auth:.synthet"),
			QString("    10 69 63 2d 73 65 63 72 65 74 00 00 00 00 00 00 00 ic-secret......."),
			QString("     0 61                                              a               "),
			QString("61626364"), QString("RP-Auth: synthetic-auth"), QString("RP-Did: synthetic-device"),
			QString("invalid skey: synthetic-key"), QString("Authorization: Bearer synthetic-token"),
			QString("refresh_token=synthetic-refresh"), QString("regist key: synthetic-registration"),
			QString("payload {\"skey\":\"synthetic-json\"}"), QString("payload [1,2,3]"),
			QString("nested log:\n[V]      0 61 62 63 64 abcdef"),
			QString("nested log:\n[V] offset 0  1  2  3"),
			QString("nested log:\n[V] 61626364")})
			RuntimeLog::Append(CHIAKI_LOG_ERROR, message);
		const auto result = RuntimeLog::Read({{"cursor", before}, {"limit", 200}});
		QCOMPARE(result.value("entries").toArray().size(), 16);
		for(const auto &value : result.value("entries").toArray()) {
			const auto entry = value.toObject();
			QVERIFY(entry.value("redacted").toBool());
			QCOMPARE(entry.value("message").toString(), QString("[redacted diagnostic message]"));
		}
		// Verify the actual log.c formatting path, including its short final row.
		SessionLog log(nullptr, CHIAKI_LOG_ALL, QString(), true);
		const QByteArray payload("RP-Auth: synthetic-auth\r\nRP-Did: synthetic-device\r\n");
		const auto dump_start = cursor();
		chiaki_log_hexdump(log.GetChiakiLog(), CHIAKI_LOG_VERBOSE,
			reinterpret_cast<const uint8_t *>(payload.constData()), payload.size());
		const auto dumped = RuntimeLog::Read({{"cursor", dump_start}});
		QVERIFY(!dumped.value("entries").toArray().isEmpty());
		for(const auto &value : dumped.value("entries").toArray())
			QVERIFY(value.toObject().value("redacted").toBool());
	}
	void concurrentWriters()
	{
		const auto before = cursor();
		std::vector<std::thread> writers;
		for(int i = 0; i < 4; ++i) writers.emplace_back([]() {
			for(int j = 0; j < 400; ++j) RuntimeLog::Append(CHIAKI_LOG_INFO, "concurrent");
		});
		for(auto &writer : writers) writer.join();
		qint64 current = before;
		int count = 0;
		while(current < before + 1600) {
			const auto page = RuntimeLog::Read({{"cursor", current}, {"limit", 200}});
			for(const auto &entry : page.value("entries").toArray()) {
				QCOMPARE(entry.toObject().value("seq").toInteger(), ++current);
				++count;
			}
			QCOMPARE(page.value("next_cursor").toInteger(), current);
		}
		QCOMPARE(count, 1600);
	}
};

QTEST_GUILESS_MAIN(RuntimeLogTest)
#include "runtimelog_test.moc"
