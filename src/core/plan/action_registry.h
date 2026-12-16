#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

namespace wv {

struct ValidationError;

struct ActionParamSchema {
    QString name;
    QString type; // "string", "int", "double", "bool", "int_array", "string_array", "key_array", "combo_array"
    bool required = false;
    bool nonEmpty = false;
    bool hasMin = false;
    qint64 minValue = 0;
    double minDouble = 0.0;
    bool hasMax = false;
    qint64 maxValue = 0;
    double maxDouble = 0.0;
    QStringList enumValues;
};

struct ActionSpec {
    QString name;
    bool isAssertion = false;
    bool implemented = false;
    QStringList requiredCapabilities;
    QHash<QString, ActionParamSchema> params;
};

class ActionRegistry {
public:
    ActionRegistry() = default;

    bool loadFromFile(const QString &jsonPath, QString *errorOut = nullptr);
    bool loadFromJson(const QJsonObject &obj, QString *errorOut = nullptr);

    bool isLoaded() const { return !m_actions.isEmpty(); }
    bool contains(const QString &actionName) const { return m_actions.contains(actionName); }
    const ActionSpec *find(const QString &actionName) const;
    bool isAssertion(const QString &actionName) const;
    bool isImplemented(const QString &actionName) const;
    bool isValidKeyName(const QString &keyName) const;
    QStringList actionNames() const { return m_actions.keys(); }

    // Validates a raw step JSON object against the registered action schema.
    // Returns true if valid; otherwise appends precise case_id / step_id / field_path errors.
    bool validateStep(const QString &caseId,
                      const QString &stepId,
                      const QJsonObject &stepObj,
                      QList<ValidationError> *errorsOut) const;

    // Loads from profilesDir/action_registry.json if present, else falls back to defaultRegistry().
    static ActionRegistry loadForProfilesDir(const QString &profilesDir, QString *errorOut = nullptr);

    // Default shared registry loaded from WV_DEFAULT_PROFILES_DIR/action_registry.json (cached).
    static const ActionRegistry &defaultRegistry();

private:
    QSet<QString> m_validKeys;
    QHash<QString, ActionSpec> m_actions;
};

} // namespace wv
