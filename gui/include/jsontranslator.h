#ifndef JSONTRANSLATOR_H
#define JSONTRANSLATOR_H

#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QTranslator>

// Interface translations without Qt Linguist: a JSON object that maps the
// English source text (as written in qsTr/tr) to the translation. Text with no
// entry stays English. Languages: :/i18n/<code>.json, e.g. tr.json.
class JsonTranslator : public QTranslator
{
public:
    bool loadLanguage(const QString &code)
    {
        QFile f(QStringLiteral(":/i18n/%1.json").arg(code));
        if (!f.open(QIODevice::ReadOnly))
            return false;
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        for (auto it = obj.begin(); it != obj.end(); ++it)
            map.insert(it.key(), it.value().toString());
        return !map.isEmpty();
    }

    bool isEmpty() const override { return map.isEmpty(); }

    QString translate(const char *, const char *source, const char * = nullptr, int = -1) const override
    {
        return map.value(QString::fromUtf8(source));
    }

    // Setting value ("" = follow the system, "en", "tr") to the language to load, or "" for English.
    static QString pick(const QString &setting)
    {
        if (setting == QStringLiteral("tr"))
            return setting;
        if (setting.isEmpty() && QLocale::system().language() == QLocale::Turkish)
            return QStringLiteral("tr");
        return QString();
    }

private:
    QHash<QString, QString> map;
};

#endif // JSONTRANSLATOR_H
