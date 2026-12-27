#pragma once

#include <QJsonObject>
#include <QObject>
#include <QProcess>

namespace mr {

/// One short-lived Collector command at a time. The only file name this
/// interface accepts is a local component archive, never an input image.
class OcrComponentJob final : public QObject
{
    Q_OBJECT
public:
    explicit OcrComponentJob(QObject *parent = nullptr);
    ~OcrComponentJob() override;
    void start(const QString &action, const QString &file = {});
    void cancel();

Q_SIGNALS:
    void progress(qint64 bytes, qint64 total);
    void verifying();
    void ready(const QString &root);
    void missing();
    void failed(const QString &code);

private:
    void readMessages(QProcess *child);
    void finish(QProcess *child, bool success);

    QProcess *m_child = nullptr;
    QJsonObject m_result;
};

} // namespace mr
