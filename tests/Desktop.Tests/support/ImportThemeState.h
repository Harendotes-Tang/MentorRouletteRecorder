// The theme the production ImportRecordsDialog reads as App in the import suites' scenes: dark or
// light. A QObject several suites of the import executable share: it lives in namespace mrtest, and
// the executable lists this header under MOC_HEADERS, so AUTOMOC compiles its meta-object once.
#pragma once

#include <QObject>

namespace mrtest {

class ImportThemeState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool dark MEMBER dark NOTIFY changed)
public:
    bool dark = false;
Q_SIGNALS:
    void changed();
};

} // namespace mrtest
