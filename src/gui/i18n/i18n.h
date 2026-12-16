#pragma once

#include "model/types.h"

#include <QObject>
#include <QString>
#include <QTranslator>

namespace wv {

enum class UiLanguage {
    ZhCN,
    EnUS
};

class I18n : public QObject {
    Q_OBJECT

public:
    static I18n &instance();

    UiLanguage language() const { return m_lang; }
    bool isChinese() const { return m_lang == UiLanguage::ZhCN; }
    QString languageCode() const;

    void setLanguage(UiLanguage lang);
    void setLanguageByCode(const QString &code);

    // Zero-dependency bilingual helper (works seamlessly with or without external .qm files)
    QString bi(const char *zhUtf8, const char *enUtf8) const;
    QString bi(const QString &zh, const QString &en) const;

    // Localized domain enums
    QString categoryName(CategoryId c) const;
    QString severityName(Severity s) const;
    QString statusName(CaseStatus s) const;
    QString verdictName(Verdict v) const;
    QString sourceName(CaseSource s) const;

signals:
    void languageChanged(wv::UiLanguage newLang);

private:
    I18n();
    void installQtTranslator(UiLanguage lang);

    UiLanguage m_lang = UiLanguage::ZhCN;
    QTranslator m_translator;
};

inline QString trBi(const char *zhUtf8, const char *enUtf8) {
    return I18n::instance().bi(zhUtf8, enUtf8);
}

} // namespace wv

Q_DECLARE_METATYPE(wv::UiLanguage)
