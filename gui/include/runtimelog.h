#ifndef RUNTIME_LOG_H
#define RUNTIME_LOG_H

#include <chiaki/log.h>
#include <QJsonObject>
#include <QString>

// Process-wide, opt-in diagnostic ring. Callers must sanitize free-form messages.
class RuntimeLog
{
public:
	static void SetEnabled(bool enabled);
	static void Append(ChiakiLogLevel level, const QString &sanitized_message);
	static void Event(const QString &event, const QJsonObject &fields, const QString &topic = QStringLiteral("haptics"));
	static QJsonObject Read(const QJsonObject &request);
	static QJsonObject Mark(const QString &label);
	static void SetDetailSeconds(int seconds);
	static bool DetailsEnabled();
};

#endif
