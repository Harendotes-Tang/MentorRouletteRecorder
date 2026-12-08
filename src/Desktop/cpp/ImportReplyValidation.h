#pragma once

#include <QJsonValue>
#include <QVariant>

namespace mr::import_reply {

/// Accepts a JSON number equal to an integer in the inclusive range. Leaves result intact on failure.
inline bool boundedInteger(const QVariant &value, int minimum, int maximum, int &result)
{
    const QJsonValue json = QJsonValue::fromVariant(value);
    if (!json.isDouble() || json.toDouble() < minimum || json.toDouble() > maximum
        || json.toDouble() != json.toInt())
        return false;
    result = json.toInt();
    return true;
}

} // namespace mr::import_reply
