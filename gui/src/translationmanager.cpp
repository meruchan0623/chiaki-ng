#include "translationmanager.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QDebug>

SourceTranslator::SourceTranslator(QObject *parent) : QTranslator(parent)
{
    for (const char *name : {"settings", "views", "backend"}) {
        QFile file(QStringLiteral(":/translations/zh_CN_%1.json").arg(QString::fromLatin1(name)));
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "Cannot load translation catalog" << file.fileName();
            continue;
        }
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            qWarning() << "Invalid translation catalog" << file.fileName() << error.errorString();
            continue;
        }
        const auto entries = document.object();
        for (auto it = entries.begin(); it != entries.end(); ++it)
            messages.insert(it.key(), it.value());
    }
}

QString SourceTranslator::translate(const char *, const char *sourceText, const char *, int) const
{
    return sourceText ? messages.value(QString::fromUtf8(sourceText)).toString() : QString();
}

TranslationManager::TranslationManager(QObject *parent) : QObject(parent)
{
    selectedLanguage = QSettings().value(QStringLiteral("ui/language"), QStringLiteral("zh_CN")).toString();
    if (selectedLanguage != "zh_CN" && selectedLanguage != "en" && selectedLanguage != "system")
        selectedLanguage = QStringLiteral("zh_CN");
    if (!qtChinese.load(QStringLiteral("qtbase_zh_CN"), QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        qDebug() << "Qt Chinese catalog unavailable; using bundled UI translations";
    applyLanguage();
}

TranslationManager *TranslationManager::instance()
{
    return QCoreApplication::instance()->findChild<TranslationManager *>();
}

void TranslationManager::setLanguage(const QString &language)
{
    if ((language != "zh_CN" && language != "en" && language != "system") || language == selectedLanguage)
        return;
    selectedLanguage = language;
    QSettings().setValue(QStringLiteral("ui/language"), language);
    applyLanguage();
    emit languageChanged();
}

void TranslationManager::applyLanguage()
{
    QCoreApplication::removeTranslator(&chinese);
    QCoreApplication::removeTranslator(&qtChinese);
    if (selectedLanguage == "zh_CN" ||
        (selectedLanguage == "system" && QLocale::system().language() == QLocale::Chinese)) {
        QCoreApplication::installTranslator(&qtChinese);
        QCoreApplication::installTranslator(&chinese);
    }
}
