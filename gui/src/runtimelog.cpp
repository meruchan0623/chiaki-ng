#include "runtimelog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>

namespace {
constexpr int MaxEntries = 2048;
constexpr int MaxBytes = 2 * 1024 * 1024;
constexpr int MaxRecordBytes = 4096;
struct Entry { qint64 seq; QJsonObject object; int bytes; int rank; QString topic; };
struct State {
	QMutex mutex;
	std::atomic<bool> enabled{false};
	std::atomic<qint64> detail_until{0};
	std::deque<Entry> entries;
	qint64 latest = 0;
	int bytes = 0;
};
State &state()
{
	// Logging can outlive static destruction on decoder and network threads.
	static auto *value = new State;
	return *value;
}
qint64 monotonicUs()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}
QJsonObject failure(const QString &message)
{
	return QJsonObject{{"ok", false}, {"error", message}};
}
bool integer(const QJsonValue &value, double lo, double hi)
{
	return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() >= lo &&
		value.toDouble() <= hi && std::floor(value.toDouble()) == value.toDouble();
}
int levelRank(ChiakiLogLevel level)
{
	switch(level) {
	case CHIAKI_LOG_ERROR: return 3;
	case CHIAKI_LOG_WARNING: return 2;
	case CHIAKI_LOG_INFO: return 1;
	default: return 0;
	}
}
QString topicFor(const QString &message)
{
	const auto lower = message.toLower();
	for(const auto *word : {"haptic", "dualsense", "rumble", "trigger effect"})
		if(lower.contains(QLatin1String(word))) return QStringLiteral("haptics");
	for(const auto *word : {"fec", "takion", "socket", "packet", "network", "rtt"})
		if(lower.contains(QLatin1String(word))) return QStringLiteral("network");
	return QStringLiteral("session");
}
bool suspiciousMessage(const QString &message)
{
	// Protocol dumps can split a secret across hex columns or log callbacks.
	// Suppress their complete rows instead of trying to redact individual bytes.
	// Also cover raw JSON and labeled keys at every severity, including errors.
	static const auto *dump = new QRegularExpression(QStringLiteral(
		R"((?:^|\n)(?:\[[A-Z]\]\s*)?(?:offset\s+0\s+1\s+2|\s*[0-9a-fA-F]{1,16} (?:[0-9a-fA-F]{2} )|(?:[0-9a-fA-F]{2})+\s*(?:$|\n)))"));
	static const auto *secrets = new QRegularExpression(QStringLiteral(
		R"(\b(?:skey|rp[-_ ]?(?:auth|did|key|regist[-_ ]?key|session[-_ ]?id)|authorization|proxy-authorization|(?:access|refresh|id)[-_ ]?token|token|auth|(?:client[-_ ]?)?secret|password|cookie|set-cookie|regist(?:ration)?[-_ ]?key|session[-_ ]?key|morning)\b\s*[:=])"),
		QRegularExpression::CaseInsensitiveOption);
	static const auto *json = new QRegularExpression(QStringLiteral(
		R"([{}]|\[\s*(?:["\[{0-9-]|true\b|false\b|null\b))"));
	return dump->match(message).hasMatch() || secrets->match(message).hasMatch() || json->match(message).hasMatch();
}
qint64 append(QJsonObject object, int rank, const QString &topic)
{
	auto &s = state();
	QMutexLocker lock(&s.mutex);
	if(!s.enabled.load(std::memory_order_relaxed)) return 0;
	const qint64 seq = ++s.latest;
	object["seq"] = seq;
	object["timestamp"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
	object["monotonic_us"] = monotonicUs();
	object["level"] = QLatin1String(rank == 3 ? "error" : rank == 2 ? "warning" : rank == 1 ? "info" : "debug");
	object["topic"] = topic;
	auto encoded = QJsonDocument(object).toJson(QJsonDocument::Compact);
	if(encoded.size() > MaxRecordBytes) {
		object["message"] = object.value("message").toString().left(512);
		object["record_truncated"] = true;
		encoded = QJsonDocument(object).toJson(QJsonDocument::Compact);
	}
	// Event fields are also bounded before this point. Retain a minimal event if
	// a future caller adds enough metadata to exceed the per-record budget.
	if(encoded.size() > MaxRecordBytes) {
		object.remove("fields");
		object["record_truncated"] = true;
		encoded = QJsonDocument(object).toJson(QJsonDocument::Compact);
	}
	s.bytes += encoded.size();
	s.entries.push_back({seq, object, int(encoded.size()), rank, topic});
	while(s.entries.size() > MaxEntries || s.bytes > MaxBytes) {
		s.bytes -= s.entries.front().bytes;
		s.entries.pop_front();
	}
	return seq;
}
}

void RuntimeLog::SetEnabled(bool enabled)
{
	auto &s = state();
	QMutexLocker lock(&s.mutex);
	s.enabled.store(enabled, std::memory_order_relaxed);
	if(!enabled) {
		s.entries.clear();
		s.bytes = 0;
		s.detail_until.store(0, std::memory_order_relaxed);
	}
}

void RuntimeLog::Append(ChiakiLogLevel level, const QString &sanitized_message)
{
	if(!state().enabled.load(std::memory_order_relaxed)) return;
	const auto bounded = sanitized_message.left(2048);
	const bool redacted = suspiciousMessage(bounded);
	QJsonObject object{{"message", redacted ? QStringLiteral("[redacted diagnostic message]") : bounded.left(1024)}};
	if(redacted) object["redacted"] = true;
	if(sanitized_message.size() > 1024) object["record_truncated"] = true;
	append(object, levelRank(level), topicFor(sanitized_message.left(1024)));
}

void RuntimeLog::Event(const QString &event, const QJsonObject &fields, const QString &topic)
{
	if(!state().enabled.load(std::memory_order_relaxed)) return;
	if(topic != "haptics" && topic != "video") return;
	static const QRegularExpression name(QStringLiteral("\\A[A-Za-z0-9_.-]{1,96}\\z"));
	static const QRegularExpression key(QStringLiteral("\\A[A-Za-z_][A-Za-z0-9_]{0,47}\\z"));
	static const QRegularExpression enumeration(QStringLiteral("\\A[A-Za-z_][A-Za-z0-9_-]{0,63}\\z"));
	if(!name.match(event).hasMatch()) return;
	QJsonObject safe;
	for(auto it = fields.begin(); it != fields.end() && safe.size() < 16; ++it) {
		if(!key.match(it.key()).hasMatch()) continue;
		const auto value = it.value();
		if(value.isArray()) {
			const auto bytes = value.toArray();
			bool valid = bytes.size() <= 16;
			for(const auto &byte : bytes) valid = valid && integer(byte, 0, 255);
			if(valid) safe[it.key()] = bytes;
			continue;
		}
		if(value.isBool() || (value.isDouble() && std::isfinite(value.toDouble())) ||
			(value.isString() && enumeration.match(value.toString()).hasMatch()))
			safe[it.key()] = value;
	}
	append(QJsonObject{{"event", event}, {"fields", safe}}, 1, topic);
}

QJsonObject RuntimeLog::Mark(const QString &label)
{
	// Deliberately accept action labels only, not arbitrary pasted log text,
	// tokens, IPs, account IDs, control characters or credential assignments.
	static const QRegularExpression action(QStringLiteral("\\A[a-z][a-z-]{0,31}(?:/[a-z][a-z-]{0,31}){0,4}\\z"));
	static const QRegularExpression hex(QStringLiteral("[a-f]{16,}"));
	if(label.size() > 160 || !action.match(label).hasMatch() || hex.match(label).hasMatch())
		return failure(QStringLiteral("Use a lowercase ASCII action label, e.g. both-click/start-shop (max 160 characters)"));
	const auto seq = append(QJsonObject{{"event", "marker"}, {"message", label}}, 1, QStringLiteral("session"));
	return seq ? QJsonObject{{"ok", true}, {"seq", seq}} : failure(QStringLiteral("Runtime logging is disabled"));
}

void RuntimeLog::SetDetailSeconds(int seconds)
{
	const int bounded = std::max(0, std::min(120, seconds));
	auto &s = state();
	QMutexLocker lock(&s.mutex);
	s.detail_until.store(bounded && s.enabled.load(std::memory_order_relaxed)
		? monotonicUs() + qint64(bounded) * 1000000 : 0, std::memory_order_relaxed);
}

bool RuntimeLog::DetailsEnabled()
{
	return state().enabled.load(std::memory_order_relaxed) &&
		monotonicUs() < state().detail_until.load(std::memory_order_relaxed);
}

QJsonObject RuntimeLog::Read(const QJsonObject &request)
{
	for(auto it = request.begin(); it != request.end(); ++it)
		if(it.key() != "command" && it.key() != "cursor" && it.key() != "limit" && it.key() != "topic" && it.key() != "min_level")
			return failure(QStringLiteral("Unknown logs request field"));
	const bool has_cursor = request.contains("cursor");
	if(has_cursor && !integer(request.value("cursor"), 0, 9007199254740991.0))
		return failure(QStringLiteral("cursor must be a nonnegative safe integer"));
	if(request.contains("limit") && !integer(request.value("limit"), 1, 200))
		return failure(QStringLiteral("limit must be an integer in 1..200"));
	const int limit = request.value("limit").toInt(100);
	const auto topic_value = request.value("topic");
	const QString topic = topic_value.isUndefined() ? QStringLiteral("all") : topic_value.toString();
	if(!topic_value.isUndefined() && !topic_value.isString()) return failure(QStringLiteral("Invalid topic"));
	if(topic != "all" && topic != "haptics" && topic != "network" && topic != "session" && topic != "video")
		return failure(QStringLiteral("Invalid topic"));
	const auto level_value = request.value("min_level");
	const QString level = level_value.isUndefined() ? QStringLiteral("debug") : level_value.toString();
	int min_rank = 0;
	if(level == "info") min_rank = 1;
	else if(level == "warning") min_rank = 2;
	else if(level == "error") min_rank = 3;
	else if(level != "debug") return failure(QStringLiteral("Invalid min_level"));
	if(!level_value.isUndefined() && !level_value.isString()) return failure(QStringLiteral("Invalid min_level"));
	auto &s = state();
	QMutexLocker lock(&s.mutex);
	const qint64 oldest = s.entries.empty() ? s.latest + 1 : s.entries.front().seq;
	qint64 cursor = has_cursor ? qint64(request.value("cursor").toDouble()) : s.latest;
	const bool reset = has_cursor && cursor > s.latest;
	const bool gap = has_cursor && cursor < oldest - 1;
	bool truncated = false;
	QJsonArray results;
	auto matches = [&](const Entry &entry) { return entry.rank >= min_rank && (topic == "all" || entry.topic == topic); };
	if(!has_cursor || reset) {
		for(auto it = s.entries.rbegin(); it != s.entries.rend(); ++it) {
			if(!matches(*it)) continue;
			if(results.size() == limit) { truncated = true; break; }
			results.prepend(it->object);
		}
		cursor = s.latest;
	} else {
		cursor = std::max(cursor, oldest - 1);
		for(const auto &entry : s.entries) {
			if(entry.seq <= cursor) continue;
			if(matches(entry) && results.size() == limit) { truncated = true; break; }
			cursor = entry.seq; // Filtered-out records still advance the scan cursor.
			if(matches(entry)) results.append(entry.object);
		}
	}
	return QJsonObject{{"ok", true}, {"pid", QCoreApplication::applicationPid()},
		{"enabled", s.enabled.load(std::memory_order_relaxed)}, {"entries", results},
		{"next_cursor", cursor}, {"oldest_seq", oldest}, {"latest_seq", s.latest},
		{"gap", gap}, {"truncated", truncated}, {"reset", reset},
		{"buffer_entries", int(s.entries.size())}, {"buffer_bytes", s.bytes}};
}
