// 设置 (SettingsPage.qml) whole, with its real tabs, over a real AppController on WorkflowBackend and
// the TtsStub double, plus the voice rows its 语音 tab lists: the scene SettingsPage and
// SettingsSpeechTab share. Everything is in an anonymous namespace: each suite gets its own copy
// inside its test executable.
#pragma once

#include "AppController.h"
#include "AppSettings.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "QmlComponentTestSupport.h"
#include "RoleCatalog.h"
#include "TtsStub.h"
#include "WorkflowSceneFixture.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

namespace {

using mrtest::TtsStub;

QVariantMap voiceRow(const QString &name, const QString &label, const QString &locale)
{
    return {{QStringLiteral("id"), QStringLiteral("local:") + name},
            {QStringLiteral("name"), name},
            {QStringLiteral("label"), label},
            {QStringLiteral("locale"), locale},
            {QStringLiteral("provider"), QStringLiteral("local")},
            {QStringLiteral("group"), QStringLiteral("local")}};
}

QVariantMap onlineRow(const QString &id, const QString &label)
{
    return {{QStringLiteral("id"), id},
            {QStringLiteral("name"), id.section(QLatin1Char(':'), 1)},
            {QStringLiteral("label"), label},
            {QStringLiteral("locale"), QStringLiteral("zh-CN")},
            {QStringLiteral("provider"), id.section(QLatin1Char(':'), 0, 0)},
            {QStringLiteral("group"), QStringLiteral("online")}};
}

QJsonObject speechSettingsAnswer(bool hasKey)
{
    return {{QStringLiteral("provider"), QStringLiteral("azure")},
            {QStringLiteral("azure_region"), QStringLiteral("eastasia")},
            {QStringLiteral("openai_base_url"), QStringLiteral("https://api.example.com/v1")},
            {QStringLiteral("openai_model"), QStringLiteral("gpt-4o-mini-tts")},
            {QStringLiteral("voice"), QStringLiteral("zh-CN-XiaoxiaoNeural")},
            {QStringLiteral("has_key"), hasKey},
            {QStringLiteral("configured"), hasKey},
            {QStringLiteral("target_host"), QStringLiteral("eastasia.azure-speech.invalid")},
            {QStringLiteral("azure_voices"), QJsonArray{QJsonObject{
                 {QStringLiteral("name"), QStringLiteral("zh-CN-XiaoxiaoNeural")},
                 {QStringLiteral("label"), QString::fromUtf8("晓晓（女声）")}}}},
            {QStringLiteral("openai_voices"), QJsonArray{QJsonObject{
                 {QStringLiteral("name"), QStringLiteral("alloy")},
                 {QStringLiteral("label"), QStringLiteral("alloy")}}}}};
}

QVariantList speechVoiceRows()
{
    return {voiceRow(QStringLiteral("Microsoft Huihui Desktop"),
                     QString::fromUtf8("Microsoft Huihui Desktop（中文 · 女声）"), QStringLiteral("zh-CN")),
            onlineRow(QStringLiteral("azure:zh-CN-XiaoxiaoNeural"),
                      QString::fromUtf8("晓晓（女声） · 在线（Azure）")),
            onlineRow(QStringLiteral("openai:alloy"), QString::fromUtf8("alloy · 在线（OpenAI 兼容）"))};
}

// The whole settings page with its real sub-pages, a real AppController on a
// scripted backend, persisted settings and a Tts stub.
struct SettingsFixture {
    mr::AppSettings settings;
    TtsStub tts;
    WorkflowBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    // An open combo box popup reads them (StyledComboBox's job icons).
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create(const QString &style = QString())
    {
        auto *const context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &controller);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("Tts"), &tts);
        context->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1280; height: 800; visible: true
    color: Theme.contentBackground
    SettingsPage { objectName: "settingsPage"; anchors.fill: parent }
})", QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QObject *page() const { return item(QStringLiteral("settingsPage")); }
    // Repeater delegates are not QObject children of the window, so the visual
    // tree is searched, the same way main.cpp's self-check does.
    QQuickItem *item(const QString &name) const
    {
        const auto *window = qobject_cast<QQuickWindow *>(root.get());
        return window ? mrtest::findVisualItem(window->contentItem(), name) : nullptr;
    }
    bool selectTab(const QString &id) const
    {
        QObject *nav = item(QStringLiteral("settingsTab_") + id);
        return nav && QMetaObject::invokeMethod(nav, "clicked");
    }
};

/// The first item under \a from, visible or not, whose \a property is \a value.
QQuickItem *findWithProperty(QQuickItem *from, const char *property, const QString &value)
{
    if (!from)
        return nullptr;
    if (from->property(property).toString() == value)
        return from;
    const auto children = from->childItems();
    for (QQuickItem *child : children) {
        if (QQuickItem *match = findWithProperty(child, property, value))
            return match;
    }
    return nullptr;
}

} // namespace
