#pragma once

// ---------------------------------------------------------------------------
// The silent speech engine every announcement test speaks through.
//
// TtsService::EngineMode::Mock uses Qt's "mock" speech engine plugin, which plays
// no sound: a test run must never talk through the machine's own voice (review
// S33-10). The plugin ships with the Qt SDK (plugins/texttospeech/
// qtexttospeech_mock). Without it the test fails rather than skips: QtTest counts
// a skip as a pass, and some of these suites keep no log, so about two dozen
// announcement tests went quiet without anyone seeing it (review R5 M7).
// ---------------------------------------------------------------------------

#include <QTest>
#include <QTextToSpeech>

/// \a tts (a TtsService pointer) speaks through Qt's silent mock engine; fails the test otherwise.
#define MR_REQUIRE_SILENT_SPEECH(tts)                                                                      \
    do {                                                                                                    \
        const auto *silentEngine = (tts)->findChild<QTextToSpeech *>();                                     \
        QVERIFY2(silentEngine && (tts)->isAvailable(),                                                      \
                 "Qt's mock speech engine plugin (plugins/texttospeech/qtexttospeech_mock) is missing: "    \
                 "the announcement tests cannot run without it.");                                          \
        QCOMPARE(silentEngine->engine(), QStringLiteral("mock"));                                           \
    } while (false)
