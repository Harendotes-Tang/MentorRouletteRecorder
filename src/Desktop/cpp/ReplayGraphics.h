#pragma once

#include <QtGlobal>
#include <QList>
#include <functional>

namespace mr {

struct ReplayAdapter
{
    int index;
    quint32 vendor;
    bool hardware;
    bool dedicatedMemory;
};

// The index must be the original DXGI ordinal, even when there are virtual devices.
int replayAdapterIndex(const QList<ReplayAdapter> &adapters,
                       const std::function<bool(int)> &usableIntegrated);
bool preferIntegratedGraphicsForReplay();

} // namespace mr
