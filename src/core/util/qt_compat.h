#pragma once

#include <QSet>
#include <QString>
#include <QtGlobal>

namespace wv {

#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
inline constexpr Qt::SplitBehaviorFlags kSkipEmptyParts = Qt::SkipEmptyParts;
#else
inline constexpr QString::SplitBehavior kSkipEmptyParts = QString::SkipEmptyParts;
#endif

template <typename Container>
inline QSet<typename Container::value_type> toQSet(const Container &items) {
    QSet<typename Container::value_type> out;
    out.reserve(items.size());
    for (const auto &v : items) {
        out.insert(v);
    }
    return out;
}

} // namespace wv
