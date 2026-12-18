#include "plan/action_registry.h"
#include "plan/plan_compiler.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <cmath>

namespace wv {

namespace {

bool isStrictIntValue(const QJsonValue &v, qint64 *out) {
    if (out) *out = 0;
    if (!v.isDouble()) return false;
    const double d = v.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d) return false;
    if (d < -9007199254740991.0 || d > 9007199254740991.0) return false;
    if (out) *out = static_cast<qint64>(d);
    return true;
}

QString resolveDefaultRegistryPath() {
    QStringList candidates;
    if (QCoreApplication::instance()) {
        const QString exeDir = QCoreApplication::applicationDirPath();
        candidates << (exeDir + QStringLiteral("/../share/wineverity/profiles/action_registry.json"));
    }
    candidates << (QDir::currentPath() + QStringLiteral("/profiles/action_registry.json"));
#ifdef WV_DEFAULT_PROFILES_DIR
    candidates << (QStringLiteral(WV_DEFAULT_PROFILES_DIR) + QStringLiteral("/action_registry.json"));
#endif
    for (const QString &p : candidates) {
        if (QFileInfo(p).isFile()) return p;
    }
    return {};
}

} // namespace

bool ActionRegistry::loadFromFile(const QString &jsonPath, QString *errorOut) {
    if (errorOut) errorOut->clear();
    m_validKeys.clear();
    m_actions.clear();

    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open action registry: %1").arg(jsonPath);
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid JSON in action registry %1: %2").arg(jsonPath, pe.errorString());
        return false;
    }
    return loadFromJson(doc.object(), errorOut);
}

bool ActionRegistry::loadFromJson(const QJsonObject &obj, QString *errorOut) {
    if (errorOut) errorOut->clear();
    m_validKeys.clear();
    m_actions.clear();

    const QJsonArray keysArr = obj.value(QLatin1String("valid_keys")).toArray();
    for (const QJsonValue &kv : keysArr) {
        if (kv.isString()) {
            const QString k = kv.toString().trimmed();
            if (!k.isEmpty()) m_validKeys.insert(k);
        }
    }

    const QJsonObject actionsObj = obj.value(QLatin1String("actions")).toObject();
    if (actionsObj.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Action registry contains no actions");
        return false;
    }

    for (auto it = actionsObj.constBegin(); it != actionsObj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject ao = it.value().toObject();
        ActionSpec spec;
        spec.name = it.key().trimmed();
        if (spec.name.isEmpty()) continue;
        spec.isAssertion = ao.value(QLatin1String("is_assertion")).toBool(false);
        spec.implemented = ao.value(QLatin1String("implemented")).toBool(false);

        const QJsonArray caps = ao.value(QLatin1String("required_capabilities")).toArray();
        for (const QJsonValue &cv : caps) {
            if (cv.isString()) spec.requiredCapabilities.append(cv.toString());
        }

        const QJsonObject paramsObj = ao.value(QLatin1String("params")).toObject();
        for (auto pit = paramsObj.constBegin(); pit != paramsObj.constEnd(); ++pit) {
            if (!pit.value().isObject()) continue;
            const QJsonObject po = pit.value().toObject();
            ActionParamSchema ps;
            ps.name = pit.key();
            ps.type = po.value(QLatin1String("type")).toString();
            ps.required = po.value(QLatin1String("required")).toBool(false);
            ps.nonEmpty = po.value(QLatin1String("non_empty")).toBool(false);
            if (po.contains(QLatin1String("min"))) {
                const QJsonValue mvVal = po.value(QLatin1String("min"));
                if (mvVal.isDouble() && std::isfinite(mvVal.toDouble())) {
                    ps.hasMin = true;
                    ps.minDouble = mvVal.toDouble();
                    qint64 mv = 0;
                    if (isStrictIntValue(mvVal, &mv)) ps.minValue = mv;
                    else ps.minValue = static_cast<qint64>(ps.minDouble);
                }
            }
            if (po.contains(QLatin1String("max"))) {
                const QJsonValue mvVal = po.value(QLatin1String("max"));
                if (mvVal.isDouble() && std::isfinite(mvVal.toDouble())) {
                    ps.hasMax = true;
                    ps.maxDouble = mvVal.toDouble();
                    qint64 mv = 0;
                    if (isStrictIntValue(mvVal, &mv)) ps.maxValue = mv;
                    else ps.maxValue = static_cast<qint64>(ps.maxDouble);
                }
            }
            if (po.value(QLatin1String("enum")).isArray()) {
                for (const QJsonValue &ev : po.value(QLatin1String("enum")).toArray()) {
                    if (ev.isString()) ps.enumValues.append(ev.toString());
                }
            }
            spec.params.insert(ps.name, ps);
        }

        m_actions.insert(spec.name, spec);
    }

    if (m_actions.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Action registry loaded zero valid actions");
        return false;
    }
    return true;
}

const ActionSpec *ActionRegistry::find(const QString &actionName) const {
    auto it = m_actions.constFind(actionName);
    if (it == m_actions.constEnd()) return nullptr;
    return &it.value();
}

bool ActionRegistry::isAssertion(const QString &actionName) const {
    const ActionSpec *sp = find(actionName);
    return sp != nullptr && sp->isAssertion;
}

bool ActionRegistry::isImplemented(const QString &actionName) const {
    const ActionSpec *sp = find(actionName);
    return sp != nullptr && sp->implemented;
}

bool ActionRegistry::isValidKeyName(const QString &keyName) const {
    return m_validKeys.contains(keyName);
}

bool ActionRegistry::validateStep(const QString &caseId,
                                  const QString &stepId,
                                  const QJsonObject &stepObj,
                                  QList<ValidationError> *errorsOut) const {
    QList<ValidationError> localErrs;
    auto addErr = [&](const QString &field, const QString &msg) {
        localErrs.append(ValidationError{caseId, stepId, field, msg});
    };

    const QString action = stepObj.value(QLatin1String("action")).toString().trimmed();
    if (action.isEmpty()) {
        addErr(QStringLiteral("steps.action"), QStringLiteral("step action is required"));
        if (errorsOut) errorsOut->append(localErrs);
        return false;
    }

    const ActionSpec *spec = find(action);
    if (!spec) {
        addErr(QStringLiteral("steps.action"),
               QStringLiteral("unregistered action '%1' is not in ActionRegistry").arg(action));
        if (errorsOut) errorsOut->append(localErrs);
        return false;
    }

    // 1. Reject unknown step parameters
    for (auto it = stepObj.constBegin(); it != stepObj.constEnd(); ++it) {
        const QString k = it.key();
        if (k == QLatin1String("id") || k == QLatin1String("action")) continue;
        if (!spec->params.contains(k)) {
            addErr(QStringLiteral("steps.%1").arg(k),
                   QStringLiteral("unknown parameter '%1' for action '%2'").arg(k, action));
        }
    }

    // 2. Validate required parameters and types/ranges
    for (auto pit = spec->params.constBegin(); pit != spec->params.constEnd(); ++pit) {
        const ActionParamSchema &ps = pit.value();
        const QString fieldPath = QStringLiteral("steps.%1").arg(ps.name);
        if (!stepObj.contains(ps.name)) {
            if (ps.required) {
                addErr(fieldPath, QStringLiteral("missing required parameter '%1' for action '%2'").arg(ps.name, action));
            }
            continue;
        }

        const QJsonValue val = stepObj.value(ps.name);
        if (ps.type == QLatin1String("string")) {
            if (!val.isString()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be a string").arg(ps.name));
                continue;
            }
            const QString s = val.toString();
            if (ps.nonEmpty && s.trimmed().isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be a non-empty string").arg(ps.name));
            }
            if (!ps.enumValues.isEmpty() && !ps.enumValues.contains(s)) {
                addErr(fieldPath,
                       QStringLiteral("parameter '%1' value '%2' must be one of [%3]")
                           .arg(ps.name, s, ps.enumValues.join(QStringLiteral(", "))));
            }
        } else if (ps.type == QLatin1String("int")) {
            qint64 iv = 0;
            if (!isStrictIntValue(val, &iv)) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an integer").arg(ps.name));
                continue;
            }
            if (ps.hasMin && iv < ps.minValue) {
                addErr(fieldPath, QStringLiteral("parameter '%1' (%2) is below minimum %3").arg(ps.name).arg(iv).arg(ps.minValue));
            }
            if (ps.hasMax && iv > ps.maxValue) {
                addErr(fieldPath, QStringLiteral("parameter '%1' (%2) exceeds maximum %3").arg(ps.name).arg(iv).arg(ps.maxValue));
            }
        } else if (ps.type == QLatin1String("double")) {
            if (!val.isDouble() || !std::isfinite(val.toDouble())) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be a finite number").arg(ps.name));
                continue;
            }
            const double dv = val.toDouble();
            if (ps.hasMin && dv < ps.minDouble) {
                addErr(fieldPath, QStringLiteral("parameter '%1' (%2) is below minimum %3").arg(ps.name).arg(dv).arg(ps.minDouble));
            }
            if (ps.hasMax && dv > ps.maxDouble) {
                addErr(fieldPath, QStringLiteral("parameter '%1' (%2) exceeds maximum %3").arg(ps.name).arg(dv).arg(ps.maxDouble));
            }
        } else if (ps.type == QLatin1String("int_array")) {
            if (!val.isArray()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an array of integers").arg(ps.name));
                continue;
            }
            const QJsonArray arr = val.toArray();
            if (ps.nonEmpty && arr.isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must not be empty").arg(ps.name));
                continue;
            }
            for (int i = 0; i < arr.size(); ++i) {
                qint64 iv = 0;
                if (!isStrictIntValue(arr[i], &iv)) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(i),
                           QStringLiteral("int array entry must be an integer"));
                }
            }
        } else if (ps.type == QLatin1String("bool")) {
            if (!val.isBool()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be a boolean").arg(ps.name));
            }
        } else if (ps.type == QLatin1String("string_array")) {
            if (!val.isArray()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an array of strings").arg(ps.name));
                continue;
            }
            const QJsonArray arr = val.toArray();
            if (ps.nonEmpty && arr.isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must not be empty").arg(ps.name));
                continue;
            }
            for (int i = 0; i < arr.size(); ++i) {
                if (!arr[i].isString() || arr[i].toString().trimmed().isEmpty()) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(i),
                           QStringLiteral("string array entry must be a non-empty string"));
                }
            }
        } else if (ps.type == QLatin1String("key_array")) {
            if (!val.isArray()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an array of key names").arg(ps.name));
                continue;
            }
            const QJsonArray arr = val.toArray();
            if (ps.nonEmpty && arr.isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must not be empty").arg(ps.name));
                continue;
            }
            for (int i = 0; i < arr.size(); ++i) {
                if (!arr[i].isString() || arr[i].toString().trimmed().isEmpty()) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(i),
                           QStringLiteral("key entry must be a non-empty string"));
                } else if (!m_validKeys.isEmpty() && !m_validKeys.contains(arr[i].toString())) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(i),
                           QStringLiteral("unknown key name '%1'").arg(arr[i].toString()));
                }
            }
        } else if (ps.type == QLatin1String("object_array")) {
            if (!val.isArray()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an array of objects").arg(ps.name));
                continue;
            }
            const QJsonArray arr = val.toArray();
            if (ps.nonEmpty && arr.isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must not be empty").arg(ps.name));
                continue;
            }
            for (int i = 0; i < arr.size(); ++i) {
                if (!arr[i].isObject() || arr[i].toObject().isEmpty()) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(i),
                           QStringLiteral("object array entry must be a non-empty JSON object"));
                }
            }
        } else if (ps.type == QLatin1String("combo_array")) {
            if (!val.isArray()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must be an array of key combos").arg(ps.name));
                continue;
            }
            const QJsonArray combos = val.toArray();
            if (ps.nonEmpty && combos.isEmpty()) {
                addErr(fieldPath, QStringLiteral("parameter '%1' must not be empty").arg(ps.name));
                continue;
            }
            for (int c = 0; c < combos.size(); ++c) {
                if (!combos[c].isArray() || combos[c].toArray().isEmpty()) {
                    addErr(QStringLiteral("%1[%2]").arg(fieldPath).arg(c),
                           QStringLiteral("combo entry must be a non-empty key array"));
                    continue;
                }
                const QJsonArray kArr = combos[c].toArray();
                for (int k = 0; k < kArr.size(); ++k) {
                    if (!kArr[k].isString() || kArr[k].toString().trimmed().isEmpty()) {
                        addErr(QStringLiteral("%1[%2][%3]").arg(fieldPath).arg(c).arg(k),
                               QStringLiteral("key entry must be a non-empty string"));
                    } else if (!m_validKeys.isEmpty() && !m_validKeys.contains(kArr[k].toString())) {
                        addErr(QStringLiteral("%1[%2][%3]").arg(fieldPath).arg(c).arg(k),
                               QStringLiteral("unknown key name '%1'").arg(kArr[k].toString()));
                    }
                }
            }
        }
    }

    if (errorsOut) errorsOut->append(localErrs);
    return localErrs.isEmpty();
}

ActionRegistry ActionRegistry::loadForProfilesDir(const QString &profilesDir, QString *errorOut) {
    if (errorOut) errorOut->clear();
    const QString path = QDir(profilesDir).filePath(QStringLiteral("action_registry.json"));
    if (QFileInfo(path).isFile()) {
        ActionRegistry reg;
        if (reg.loadFromFile(path, errorOut)) {
            return reg;
        }
        return ActionRegistry{};
    }
    return defaultRegistry();
}

const ActionRegistry &ActionRegistry::defaultRegistry() {
    static ActionRegistry cached = []() {
        ActionRegistry reg;
        const QString path = resolveDefaultRegistryPath();
        if (!path.isEmpty()) {
            QString ignored;
            (void)reg.loadFromFile(path, &ignored);
        }
        return reg;
    }();
    return cached;
}

} // namespace wv
