#include "i18n/i18n.h"

#include <QCoreApplication>
#include <QDir>
#include <QLocale>

namespace wv {

I18n &I18n::instance() {
    static I18n s_inst;
    return s_inst;
}

I18n::I18n() {
    qRegisterMetaType<wv::UiLanguage>("wv::UiLanguage");
    const QString sys = QLocale::system().name().toLower();
    m_lang = sys.startsWith(QLatin1String("zh")) ? UiLanguage::ZhCN : UiLanguage::EnUS;
}

QString I18n::languageCode() const {
    return (m_lang == UiLanguage::ZhCN) ? QStringLiteral("zh_CN") : QStringLiteral("en_US");
}

void I18n::installQtTranslator(UiLanguage lang) {
    if (!QCoreApplication::instance()) return;
    QCoreApplication::removeTranslator(&m_translator);

    const QString qmName = (lang == UiLanguage::ZhCN)
        ? QStringLiteral("wineverity_zh_CN.qm")
        : QStringLiteral("wineverity_en_US.qm");
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList searchDirs = {
        exeDir + QStringLiteral("/translations"),
        exeDir + QStringLiteral("/../share/wineverity/translations"),
        QDir::currentPath() + QStringLiteral("/translations"),
    };
    for (const QString &dir : searchDirs) {
        if (m_translator.load(qmName, dir)) {
            QCoreApplication::installTranslator(&m_translator);
            break;
        }
    }
}

void I18n::setLanguage(UiLanguage lang) {
    if (m_lang == lang) {
        return;
    }
    m_lang = lang;
    installQtTranslator(lang);
    emit languageChanged(m_lang);
}

void I18n::setLanguageByCode(const QString &code) {
    const QString low = code.trimmed().toLower();
    setLanguage(low.startsWith(QLatin1String("zh")) ? UiLanguage::ZhCN : UiLanguage::EnUS);
}

QString I18n::bi(const char *zhUtf8, const char *enUtf8) const {
    return isChinese() ? QString::fromUtf8(zhUtf8) : QString::fromUtf8(enUtf8);
}

QString I18n::bi(const QString &zh, const QString &en) const {
    return isChinese() ? zh : en;
}

QString I18n::categoryName(CategoryId c) const {
    switch (c) {
    case CategoryId::Lifecycle:   return bi("生命周期与稳定性", "Lifecycle & Stability");
    case CategoryId::Interaction: return bi("操作交互", "UI Interaction");
    case CategoryId::Network:     return bi("网络连接", "Network & Connectivity");
    case CategoryId::Render:      return bi("页面渲染", "Page Rendering");
    case CategoryId::Service:     return bi("服务与进程", "Service & Process");
    case CategoryId::Stress:      return bi("高频压力与异常恢复", "Stress & Recovery");
    }
    return toString(c);
}

QString I18n::severityName(Severity s) const {
    switch (s) {
    case Severity::P0: return bi("P0 严重阻塞", "P0 Blocker");
    case Severity::P1: return bi("P1 影响使用", "P1 Major");
    case Severity::P2: return bi("P2 非常用功能", "P2 Minor Feature");
    case Severity::P3: return bi("P3 显示细节", "P3 Visual/Chart");
    }
    return toString(s);
}

QString I18n::statusName(CaseStatus s) const {
    switch (s) {
    case CaseStatus::Pass:                 return bi("通过 (PASS)", "PASS");
    case CaseStatus::Fail:                 return bi("失败 (FAIL)", "FAIL");
    case CaseStatus::DispatchedUnverified: return bi("已派发未验证 (DISPATCHED_UNVERIFIED)", "DISPATCHED_UNVERIFIED");
    case CaseStatus::Blocked:              return bi("受阻 (BLOCKED)", "BLOCKED");
    case CaseStatus::NotSupported:         return bi("不支持 (NOT_SUPPORTED)", "NOT_SUPPORTED");
    case CaseStatus::EnvBlocked:           return bi("环境受阻 (ENV_BLOCKED)", "ENV_BLOCKED");
    case CaseStatus::Skip:                 return bi("跳过 (SKIP)", "SKIP");
    case CaseStatus::NotApplicable:        return bi("不适用 (N/A)", "N/A");
    }
    return toString(s);
}

QString I18n::verdictName(Verdict v) const {
    switch (v) {
    case Verdict::Pass:                  return bi("通过 (PASS)", "PASS");
    case Verdict::ConditionalPass:       return bi("有条件通过 (CONDITIONAL_PASS)", "CONDITIONAL_PASS");
    case Verdict::Incomplete:            return bi("未完成 (INCOMPLETE)", "INCOMPLETE");
    case Verdict::IncompleteLowCoverage: return bi("低覆盖未完成 (INCOMPLETE_LOW_COVERAGE)", "INCOMPLETE_LOW_COVERAGE");
    case Verdict::EnvBlocked:            return bi("环境受阻 (ENV_BLOCKED)", "ENV_BLOCKED");
    case Verdict::PreflightBlocked:      return bi("预检阻断 (PREFLIGHT_BLOCKED)", "PREFLIGHT_BLOCKED");
    case Verdict::Fail:                  return bi("失败 (FAIL)", "FAIL");
    }
    return toString(v);
}

QString I18n::sourceName(CaseSource s) const {
    switch (s) {
    case CaseSource::Fixed:             return bi("固定框架", "Fixed");
    case CaseSource::Manual:            return bi("人工补充", "Manual");
    case CaseSource::AiPlanned:         return bi("AI 静态规划", "AI Planned");
    case CaseSource::AiRuntimeExpanded: return bi("AI 动态扩展", "AI Runtime");
    }
    return toString(s);
}

} // namespace wv
