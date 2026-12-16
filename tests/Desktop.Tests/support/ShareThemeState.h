// The page theme the share card scene (ReflectionShareCardScene.h) sets on its QML: dark or light.
// A QObject several reflection suites share: it lives in namespace mrtest, and the reflection test
// executable lists this header under MOC_HEADERS (tests/Desktop.Tests/CMakeLists.txt), so AUTOMOC
// compiles its meta-object once.
#pragma once

#include <QObject>

namespace mrtest {

class ShareThemeState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool dark MEMBER dark NOTIFY changed)
public:
    bool dark = false;
Q_SIGNALS:
    void changed();
};

} // namespace mrtest
