#pragma once

#include <QObject>
#include <QJsonObject>
#include <QTranslator>

// Source strings are shared by QML and C++; missing entries fall back to English.
class SourceTranslator : public QTranslator
{
public:
    explicit SourceTranslator(QObject *parent = nullptr);
    bool isEmpty() const override { return messages.isEmpty(); }
    QString translate(const char *context, const char *sourceText,
                      const char *disambiguation = nullptr, int n = -1) const override;
private:
    QJsonObject messages;
};

class TranslationManager : public QObject
{
    Q_OBJECT
public:
    explicit TranslationManager(QObject *parent = nullptr);
    static TranslationManager *instance();
    QString language() const { return selectedLanguage; }
    void setLanguage(const QString &language);
signals:
    void languageChanged();
private:
    void applyLanguage();
    QString selectedLanguage;
    SourceTranslator chinese;
    QTranslator qtChinese;
};
