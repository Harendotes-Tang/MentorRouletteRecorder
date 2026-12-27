# ---------------------------------------------------------------------------
# MentorRecorder.Desktop - C++20 / Qt 6 Quick desktop shell
#
# Hard boundary (see docs/privacy-boundary.md):
#   * this process never listens on a socket or a pipe;
#   * this process never performs an outbound network request;
#   * the only IPC is a *client* connection to the Collector's Named Pipe.
# ---------------------------------------------------------------------------

# 6.12: the QML uses Qt.escapeHtml (dialogs/DutyCommunityScope.js) and multi-argument
# string arg(), which Qt 6.11 and earlier do not have.
find_package(Qt6 6.12 REQUIRED COMPONENTS
    Core
    Gui
    Qml
    Quick
    QuickControls2
    QuickTemplates2
    Graphs
    LinguistTools
    Multimedia
    Svg
    Test
    TextToSpeech
    Widgets)

include(cmake/QtPrivateModules.cmake)
mr_find_qt_private_modules()

qt_standard_project_setup(REQUIRES 6.12)

option(MR_DEV_BUILD
    "Development build: own data root (MentorRecorder-dev), own pipe, dev marker; scripts/package.ps1 turns it OFF"
    ON)
if(MINGW AND NOT MR_DEV_BUILD)
    add_compile_options("$<$<AND:$<CONFIG:Debug>,$<COMPILE_LANGUAGE:CXX>>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=/_/src>"
                        "$<$<AND:$<CONFIG:Debug>,$<COMPILE_LANGUAGE:CXX>>:-ffile-prefix-map=${CMAKE_BINARY_DIR}=/_/build>")
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# ---------------------------------------------------------------------------
# Wire primitives have a compile boundary: only Qt Core and the local Windows
# identity API are available here, with no UI/controller include directory.
# The build flavour lives here too: the pipe name depends on it, and the
# library is the lowest one every Desktop target and test links.
qt_add_library(MentorRecorderIpcWire STATIC
    cpp/transport/BuildFlavour.cpp cpp/transport/BuildFlavour.h
    cpp/transport/IpcFraming.cpp cpp/transport/IpcFraming.h
    cpp/transport/PipeName.cpp cpp/transport/PipeName.h)
target_compile_features(MentorRecorderIpcWire PUBLIC cxx_std_20)
target_include_directories(MentorRecorderIpcWire PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/cpp/transport)
target_link_libraries(MentorRecorderIpcWire PUBLIC Qt6::Core)
target_compile_definitions(MentorRecorderIpcWire PRIVATE MR_APP_VERSION="${MR_VERSION_FULL}")
mr_use_ascii_autogen_dir(MentorRecorderIpcWire)
if(WIN32)
    target_link_libraries(MentorRecorderIpcWire PRIVATE advapi32)
endif()

# Completion policy consumes callbacks and Qt value types, never the UI facade.
qt_add_library(MentorRecorderCompletion STATIC
    cpp/workflows/RunCompletionCoordinator.cpp
    cpp/workflows/RunCompletionCoordinator.h
    cpp/workflows/UtcTimestamp.h)
target_compile_features(MentorRecorderCompletion PUBLIC cxx_std_20)
target_include_directories(MentorRecorderCompletion PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/cpp/workflows)
target_link_libraries(MentorRecorderCompletion PUBLIC Qt6::Core)
mr_use_ascii_autogen_dir(MentorRecorderCompletion)

# Application library: workflows, UI adapters and reusable presentation logic.
# The unit tests link this target so
# the IPC framing, the pipe-name derivation and the mock statistics can be
# exercised without starting a GUI.
# ---------------------------------------------------------------------------
qt_add_library(MentorRecorderDesktopLib STATIC)
mr_use_ascii_autogen_dir(MentorRecorderDesktopLib)

target_compile_features(MentorRecorderDesktopLib PUBLIC cxx_std_20)

# UpdateController prints this build's version beside the one the Collector
# reports, and it lives in the library the unit tests link, so the definition
# cannot be left on the executable alone. The full string, suffix included: this
# is what the title bar and the 关于 page show, and a test build must be
# recognisable as one there (MR_VERSION_FULL, root CMakeLists.txt).
target_compile_definitions(MentorRecorderDesktopLib
    PRIVATE MR_APP_VERSION="${MR_VERSION_FULL}")

# 唯一更新记录随程序嵌入；内容修改后由构建资源依赖重新编译。
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/resources/release-notes/presentation.json"
    PROPERTIES QT_RESOURCE_ALIAS "presentation.json")
qt_add_resources(MentorRecorderDesktopLib "mr_release_notes"
    PREFIX "/release-notes"
    BASE "${CMAKE_SOURCE_DIR}"
    FILES "${CMAKE_SOURCE_DIR}/CHANGELOG.md"
          "${CMAKE_CURRENT_SOURCE_DIR}/resources/release-notes/presentation.json")

# The reminder identifies itself with the same local application artwork.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/resources/app/app.png"
    PROPERTIES QT_RESOURCE_ALIAS "app.png")
qt_add_resources(MentorRecorderDesktopLib "mr_app_identity"
    PREFIX "/app"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/app/app.png")

# Developer Collector discovery (CollectorProcess::resolveDefaultExecutable): the
# MR_COLLECTOR_PATH override and the walk up into a source checkout's C# build
# output. A release build must never start a Collector found either way (review
# OH-8), so it is OFF unless a developer turns it on for a plain IDE build
# (review DT2-X3). scripts/build.ps1 stages a real Collector beside the built
# Desktop, so its builds need neither, and scripts/package.ps1 refuses an
# executable compiled with it. PUBLIC so a test can tell which build it runs in.
option(MR_DEV_COLLECTOR_DISCOVERY
    "Developer builds only: honour MR_COLLECTOR_PATH and find the Collector in a source checkout"
    OFF)
if(MR_DEV_COLLECTOR_DISCOVERY)
    target_compile_definitions(MentorRecorderDesktopLib PUBLIC MR_DEV_COLLECTOR_DISCOVERY)
    message(STATUS "MR_DEV_COLLECTOR_DISCOVERY=ON: development Collector discovery is compiled in; "
                   "scripts/package.ps1 refuses to package this build")
endif()

# Development build versus distribution build (cpp/transport/BuildFlavour.h). ON by
# default, so a Qt Creator build and a bare cmake configure of a new build directory
# produce a development build, and scripts/build.ps1 passes ON explicitly: its
# Collector data root defaults to %LOCALAPPDATA%\MentorRecorder-dev, its pipe
# carries a ".dev" segment and its version reads "x.y.z dev", so running it can
# never open - let alone migrate - the installed software's database. Only
# scripts/package.ps1 configures OFF (through scripts/build.ps1 -Distribution),
# in a directory of its own (build-distribution\ by default, never build\), and
# refuses to package anything else (Assert-DesktopExecutable). option() keeps a
# cached value, so a directory once configured OFF stays OFF until it is
# configured again with -DMR_DEV_BUILD=ON. PUBLIC on the wire library, so the pipe
# name, the Desktop library, the application and the tests all compile as the
# same flavour. docs/build-and-package.md section 3.7.
if(MR_DEV_BUILD)
    target_compile_definitions(MentorRecorderIpcWire PUBLIC MR_DEV_BUILD)
    message(STATUS "MR_DEV_BUILD=ON: development build; data under %LOCALAPPDATA%/MentorRecorder-dev, "
                   "pipe *.dev.v1, version shown with a dev marker; scripts/package.ps1 refuses to package it")
else()
    message(STATUS "MR_DEV_BUILD=OFF: distribution build; data under %LOCALAPPDATA%/MentorRecorder")
endif()

target_include_directories(MentorRecorderDesktopLib
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/cpp)

target_link_libraries(MentorRecorderDesktopLib
    PUBLIC
        MentorRecorderIpcWire
        MentorRecorderCompletion
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::TextToSpeech
    PRIVATE
        Qt6::Graphs
        Qt6::Multimedia
        Qt6::Svg
        Qt6::Widgets)

if(WIN32)
    # ConvertSidToStringSidW lives in advapi32; it is used only to derive the
    # per-user Named Pipe name. No other process is opened.
    target_link_libraries(MentorRecorderDesktopLib PUBLIC advapi32)
    # dwmapi: DwmSetWindowAttribute rounds the frameless window's corners on Windows 11.
    target_link_libraries(MentorRecorderDesktopLib PUBLIC dwmapi PRIVATE dxgi Qt6::GuiPrivate)
endif()

set(MR_CPP_SOURCES
    cpp/BundledFonts.cpp
    cpp/BundledFonts.h
    cpp/ReplayGraphics.cpp
    cpp/ReplayGraphics.h
    cpp/AutomaticRecordingController.cpp
    cpp/AutomaticRecordingController.h
    cpp/GameSelectionController.cpp
    cpp/GameSelectionController.h
    cpp/AppController.cpp
    cpp/DutyCommunityController.cpp
    cpp/MentorPoolController.cpp
    cpp/MentorPoolController.h
    cpp/AppController.h
    cpp/workflows/DailyBackupScheduler.cpp
    cpp/workflows/DailyBackupScheduler.h
    cpp/workflows/HistoryImageCleanupController.cpp
    cpp/workflows/HistoryImageCleanupController.h
    cpp/workflows/DisplayTimeZoneSync.cpp
    cpp/workflows/DisplayTimeZoneSync.h
    cpp/HistoryController.cpp
    cpp/HistoryController.h
    cpp/HistoryFilterFacets.cpp
    cpp/HistoryFilterFacets.h
    cpp/HistoryColumnsController.cpp
    cpp/HistoryColumnsController.h
    cpp/StatisticsController.cpp
    cpp/StatisticsControllerProfiles.cpp
    cpp/StatisticsControllerIdentities.cpp
    cpp/StatisticsController.h
    cpp/StatisticsOverlayController.cpp
    cpp/StatisticsOverlayController.h
    cpp/RecoveryController.cpp
    cpp/RecoveryController.h
    cpp/AppSettings.cpp
    cpp/AppSettings.h
    cpp/LanguageManager.cpp
    cpp/LanguageManager.h
    cpp/GameNames.cpp
    cpp/GameNames.h
    cpp/LiveText.h
    cpp/CollectorText.cpp
    cpp/CollectorText.h
    cpp/CollectorTextCatalog.g.cpp
    cpp/CollectorTextCatalog.h
    cpp/ReleaseNotesController.cpp
    cpp/ReleaseNotesController.h
    cpp/EvidenceSubmissionController.cpp
    cpp/EvidenceSubmissionController.h
    cpp/CaptureValidationController.cpp
    cpp/CaptureValidationController.h
    cpp/CalibrationController.cpp
    cpp/CalibrationController.h
    cpp/CandidateReviewController.cpp
    cpp/CandidateReviewController.h
    cpp/CollectorProcess.cpp
    cpp/CollectorProcess.h
    cpp/DutyCatalog.cpp
    cpp/DutyCatalog.h
    cpp/ExportController.cpp
    cpp/ExportController.h
    cpp/DisplayTimeZone.cpp
    cpp/DisplayTimeZone.h
    cpp/Formatters.cpp
    cpp/Formatters.h
    cpp/transport/IBackend.cpp
    cpp/transport/IBackend.h
    cpp/transport/IpcBackend.cpp
    cpp/transport/IpcBackend.h
    cpp/transport/IpcClient.cpp
    cpp/transport/IpcClient.h
    cpp/ImportRecordsController.cpp
    cpp/ImportRecordsController.h
    cpp/ImportPreviewClient.cpp
    cpp/ImportPreviewClient.h
    cpp/ImportReplyValidation.h
    cpp/ScreenshotImportStaging.cpp
    cpp/ScreenshotImportStaging.h
    cpp/OcrComponentJob.cpp
    cpp/OcrComponentJob.h
    cpp/OfflineOcrEngine.cpp
    cpp/OfflineOcrEngine.h
    cpp/OcrImageSnapshot.h
    cpp/ScreenshotNoteReread.cpp
    cpp/ScreenshotNoteReread.h
    cpp/ScreenshotImportParser.cpp
    cpp/ScreenshotImportParser.h
    cpp/ScreenshotRowLayout.cpp
    cpp/ScreenshotRowLayout.h
    cpp/ScreenshotOcrText.cpp
    cpp/ScreenshotOcrText.h
    cpp/InstallerVerifier.cpp
    cpp/InstallerVerifier.h
    cpp/JobCatalog.cpp
    cpp/JobCatalog.h
    cpp/IconSource.h
    cpp/JobIconClassifier.cpp
    cpp/JobIconClassifier.h
    cpp/MockBackend.cpp
    cpp/MockBackendCandidates.cpp
    cpp/MockBackendShared.cpp
    cpp/MockBackendSpeech.cpp
    cpp/MockBackendUpdate.cpp
    cpp/MockBackendProfiles.cpp
    cpp/MockBackendIdentities.cpp
    cpp/MockBackendCommunity.cpp
    cpp/MockBackend.h
    cpp/MockBackendStats.cpp
    cpp/MockData.h
    cpp/NoteImageStore.cpp
    cpp/NoteImageStore.h
    cpp/QmlWarningCounter.cpp
    cpp/QmlWarningCounter.h
    cpp/RoleCatalog.cpp
    cpp/RoleCatalog.h
    cpp/RunFormValidator.cpp
    cpp/RunFormValidator.h
    cpp/StatusCatalog.cpp
    cpp/StatusCatalog.h
    cpp/RunListModel.cpp
    cpp/RunListModel.h
    cpp/ReflectionLibraryController.cpp
    cpp/ReflectionLibraryController.h
    cpp/ReflectionShareController.cpp
    cpp/ReflectionShareController.h
    cpp/SharedCalibrationController.cpp
    cpp/SharedCalibrationController.h
    cpp/SingleInstanceGuard.cpp
    cpp/SingleInstanceGuard.h
    cpp/SpeechAudioFile.cpp
    cpp/SpeechAudioFile.h
    cpp/SpeechController.cpp
    cpp/SpeechController.h
    cpp/SpeechTarget.h
    cpp/SpeechPlayer.cpp
    cpp/SpeechPlayer.h
    cpp/RunStatistics.h
    cpp/StatsModels.cpp
    cpp/StatsModels.h
    cpp/TrayController.cpp
    cpp/TrayController.h
    cpp/TtsService.cpp
    cpp/TtsService.h
    cpp/TtsServiceOnline.cpp
    cpp/UpdateController.cpp
    cpp/UpdateController.h)

target_sources(MentorRecorderDesktopLib PRIVATE ${MR_CPP_SOURCES})

set(MR_QML_FILES
    qml/Main.qml
    qml/Theme.qml
    qml/charts/GraphsTrendChart.qml
    qml/charts/TrendChart.qml
    qml/charts/TrendMotionLayer.qml
    qml/charts/CompletionPieChart.qml
    qml/charts/ShareDonut.qml
    qml/charts/ShareDonutHead.qml
    qml/components/AppButton.qml
    qml/components/GuideButton.qml
    qml/components/GuideIcon.qml
    qml/components/BusyMark.qml
    qml/components/Card.qml
    qml/components/CardKicker.qml
    qml/components/CharacterIdentityPrompt.qml
    qml/components/CharacterNames.qml
    qml/components/CharacterProfileDialog.qml
    qml/components/CharacterSelector.qml
    qml/components/HistoryAssignCharacterDialog.qml
    qml/components/HistoryRegionMigrationDialog.qml
    qml/calibration/CalibrationCard.qml
    qml/calibration/CalibrationCopy.qml
    qml/calibration/CalibrationDialog.qml
    qml/calibration/CandidateValidationCard.qml
    qml/components/CapCell.qml
    qml/components/CategoryIcon.qml
    qml/components/Chip.qml
    qml/components/ChoiceGlide.qml
    qml/components/ChoiceGlideWindow.qml
    qml/components/DateField.qml
    qml/components/HistoryFilterButton.qml
    qml/components/HistoryFilterChoice.qml
    qml/components/HistoryDateFilter.qml
    qml/components/HistoryRegionFilter.qml
    qml/components/DialogFrame.qml
    qml/components/ElideTip.qml
    qml/components/Entrance.qml
    qml/components/MotionDialog.qml
    qml/components/FieldLabel.qml
    qml/components/HeadingLabel.qml
    qml/components/HistoryCell.qml
    qml/components/HistoryReflectionNote.qml
    qml/components/HistoryRunCells.qml
    qml/components/HistorySharePage.qml
    qml/components/HistoryColumnsDialog.qml
    qml/components/HistoryTableHeader.qml
    qml/calibration/ImportCalibrationCodeDialog.qml
    qml/components/InsetBox.qml
    qml/components/JobIcon.qml
    qml/components/Lucide.js
    qml/components/NavItem.qml
    qml/components/NavPlate.qml
    qml/components/NoteImageStrip.qml
    qml/components/OnlineSpeechPanel.qml
    qml/components/PageHeader.qml
    qml/components/PickChip.qml
    qml/components/PickSurface.qml
    qml/components/PanelDecoration.qml
    qml/components/ChartTip.qml
    qml/components/AppToolTip.qml
    qml/components/PopupPlacement.qml
    qml/components/PopMark.qml
    qml/components/ProgressRing.qml
    qml/components/AchievementConfetti.qml
    qml/overlay/StatisticsFloatingWindow.qml
    qml/overlay/StatisticsFloatingContent.qml
    qml/overlay/OverlayPeriodSelector.qml
    qml/overlay/OverlayAttemptsModule.qml
    qml/components/OverlayIcons.js
    qml/overlay/OverlayIcon.qml
    qml/overlay/OverlayIconButton.qml
    qml/overlay/OverlayGuideButton.qml
    qml/overlay/OverlayToolTip.qml
    qml/overlay/OverlayData.qml
    qml/overlay/OverlayBar.qml
    qml/overlay/OverlayTypeBadge.qml
    qml/overlay/OverlayPlusPill.qml
    qml/overlay/OverlayStatusIcon.qml
    qml/overlay/OverlayHourglass.qml
    qml/overlay/OverlayRunRow.qml
    qml/overlay/OverlayModuleLabel.qml
    qml/overlay/OverlayProgressModule.qml
    qml/overlay/OverlayCurrentDutyModule.qml
    qml/overlay/OverlayDutyNotesModule.qml
    qml/overlay/OverlayElapsedModule.qml
    qml/overlay/OverlayDutyStatsModule.qml
    qml/overlay/OverlayJobsModule.qml
    qml/overlay/OverlayCalibrationProgress.qml
    qml/overlay/OverlayPendingModule.qml
    qml/overlay/OverlayPendingButton.qml
    qml/overlay/OverlayMiniBar.qml
    qml/overlay/OverlayCustomizePanel.qml
    qml/components/RecoveryInbox.qml
    qml/components/RecoveryReminderWindow.qml
    qml/components/RecordingWarningWindow.qml
    qml/components/PendingWorkContent.qml
    qml/components/ReflectionCard.qml
    qml/components/KeyedRows.qml
    qml/components/ReflectionShareCard.qml
    qml/components/ReflectionShareEntry.qml
    qml/components/ReflectionShareHeading.qml
    qml/components/ReleaseNotesEntry.qml
    qml/components/RoleIcon.qml
    qml/components/RollingNumber.qml
    qml/components/SegmentedControl.qml
    qml/components/SelectionCheckBox.qml
    qml/components/SelectionIndicator.qml
    qml/components/RunSelectionBox.qml
    qml/components/StackedResultBar.qml
    qml/components/StatBar.qml
    qml/components/SettingToggleRow.qml
    qml/components/SettingsPanel.qml
    qml/components/SettingsRow.qml
    qml/components/SettingsUpdateActions.qml
    qml/calibration/SharedCalibrationSection.qml
    qml/components/SliderRow.qml
    qml/components/StyledSlider.qml
    qml/components/SliderDragCancel.qml
    qml/components/StatCard.qml
    qml/components/ActionRow.qml
    qml/components/StatusLed.qml
    qml/components/StatusPulse.qml
    qml/components/StatusTag.qml
    qml/components/StyledComboBox.qml
    qml/components/StyledTextArea.qml
    qml/components/StyledTextField.qml
    qml/components/SuggestionPopup.qml
    qml/components/SuggestionRow.qml
    qml/components/SuggestionTextField.qml
    qml/components/Tag.qml
    qml/components/TapBurst.qml
    qml/motion/MotionBarChart.qml
    qml/motion/MotionBottomSheet.qml
    qml/motion/MotionBurst.qml
    qml/motion/MotionCheckMark.qml
    qml/motion/MotionChecklist.qml
    qml/motion/MotionChevron.qml
    qml/motion/MotionCloudTransfer.qml
    qml/motion/MotionDialogEnter.qml
    qml/motion/MotionDialogExit.qml
    qml/motion/MotionDotMatrix.qml
    qml/motion/MotionDragRipple.qml
    qml/motion/MotionDropLine.qml
    qml/motion/MotionDropdownEnter.qml
    qml/motion/MotionDropdownExit.qml
    qml/motion/MotionFabMenu.qml
    qml/motion/MotionFieldStatus.qml
    qml/motion/MotionFollowButton.qml
    qml/motion/MotionGauge.qml
    qml/motion/MotionIconLoader.qml
    qml/motion/MotionInkFill.qml
    qml/motion/MotionLayoutSwitch.qml
    qml/motion/MotionLevelSlider.qml
    qml/motion/MotionLineChart.qml
    qml/motion/MotionNumberFormat.js
    qml/motion/MotionOtp.qml
    qml/motion/MotionPop.qml
    qml/motion/MotionPopupEnter.qml
    qml/motion/MotionPopupExit.qml
    qml/motion/MotionProgressBar.qml
    qml/motion/MotionRadioGroup.qml
    qml/motion/MotionRangeSlider.qml
    qml/motion/MotionReaction.qml
    qml/motion/MotionReorder.qml
    qml/motion/MotionRing.qml
    qml/motion/MotionRippleLean.qml
    qml/motion/MotionRollingNumber.qml
    qml/motion/MotionRowHighlight.qml
    qml/motion/MotionRowReveal.qml
    qml/motion/MotionSearchReveal.qml
    qml/motion/MotionSelectionSlide.qml
    qml/motion/MotionShockwave.qml
    qml/motion/MotionShimmer.qml
    qml/motion/MotionSignalBars.qml
    qml/motion/MotionSlide.qml
    qml/motion/MotionSpinSettle.qml
    qml/motion/MotionSpinner.qml
    qml/motion/MotionSquircleLoader.qml
    qml/motion/MotionSyncIcon.qml
    qml/motion/MotionToggle.qml
    qml/motion/MotionTypingDots.qml
    qml/motion/MotionValueRoll.qml
    qml/motion/MotionVoiceOrb.qml
    qml/components/ThemeReveal.qml
    qml/components/TimeField.qml
    qml/components/PageNumberInput.qml
    qml/components/RunSearchField.qml
    qml/components/RunPager.qml
    qml/components/Toast.qml
    qml/components/PageHost.qml
    qml/components/ToggleSwitch.qml
    qml/components/TrendBars.qml
    qml/components/RecordRegionSelector.qml
    qml/components/RegionalAchievementCard.qml
    qml/components/CaptureAdapterModel.qml
    qml/components/CaptureAdapterSelector.qml
    qml/components/CaptureRegionSelector.qml
    qml/components/UpdateDownloadStatus.qml
    qml/components/UpdateNotice.qml
    qml/evidence/EvidenceCandidateRound.qml
    qml/evidence/EvidenceClock.qml
    qml/evidence/EvidenceHint.qml
    qml/evidence/EvidenceIcon.qml
    qml/evidence/EvidenceIdentityStep.qml
    qml/evidence/EvidenceMarkingStep.qml
    qml/evidence/EvidenceOperationError.qml
    qml/evidence/EvidencePage.qml
    qml/evidence/EvidencePulse.qml
    qml/evidence/EvidenceReadinessStep.qml
    qml/evidence/EvidenceReportStep.qml
    qml/evidence/EvidenceSaveStep.qml
    qml/evidence/EvidenceSession.qml
    qml/evidence/EvidenceSetupStep.qml
    qml/evidence/EvidenceSidebar.qml
    qml/evidence/EvidenceStep.qml
    qml/dialogs/BaselineDialog.qml
    qml/dialogs/PageTour.qml
    qml/dialogs/DisclosureDialog.qml
    qml/dialogs/ReleaseNotesDialog.qml
    qml/dialogs/CalibrationEvidenceDialog.qml
    qml/dialogs/EditRunDialog.qml
    qml/dialogs/OnlineSpeechConfirmDialog.qml
    qml/dialogs/ReflectionDialog.qml
    qml/dialogs/ResultPopupContent.qml
    qml/dialogs/ReflectionShareDialog.qml
    qml/dialogs/ReflectionShareWindow.qml
    qml/dialogs/ImportRecordsDialog.qml
    qml/dialogs/RunDetailPanel.qml
    qml/components/DutyGuideButton.qml
    qml/components/DutyGuideAction.qml
    qml/components/MultiFilterButton.qml
    qml/components/ActionMenuButton.qml
    qml/components/CompassLoader.qml
    qml/components/ContentTypeTag.qml
    qml/dialogs/DutyCommunityDialog.qml
    qml/dialogs/MentorPoolDialog.qml
    qml/dialogs/DutyCommunityToolbar.qml
    qml/dialogs/DutyCommunityRail.qml
    qml/dialogs/DutyCommunityReview.qml
    qml/dialogs/DutyCommunityList.qml
    qml/dialogs/DutyCommunityDetail.qml
    qml/dialogs/DutyCommunityEditor.qml
    qml/dialogs/DutyCommunityBodyEdit.qml
    qml/dialogs/DutyCommunityJobPicker.qml
    qml/dialogs/DutyCommunityAuthorization.qml
    qml/dialogs/DutyCommunitySubmission.qml
    qml/dialogs/DutyCommunityMatch.js
    qml/dialogs/DutyCommunityScope.js
    qml/dialogs/RunWizardDutyStep.qml
    qml/dialogs/RunWizardResultStep.qml
    qml/dialogs/RunWizardTimeStep.qml
    qml/pages/CapturePage.qml
    qml/pages/CaptureAdapterPicker.qml
    qml/pages/CaptureChainModel.qml
    qml/pages/CaptureHeroCopy.qml
    qml/pages/CaptureHeroPanel.qml
    qml/pages/GameSelectionPanel.qml
    qml/pages/CaptureMaintainerSection.qml
    qml/pages/CaptureNotices.qml
    qml/pages/CaptureParsePanel.qml
    qml/pages/CaptureToolsPanel.qml
    qml/pages/CaptureValidationEvidenceCard.qml
    qml/pages/CandidateReviewPage.qml
    qml/pages/DashboardPage.qml
    qml/pages/DungeonsPage.qml
    qml/pages/HistoryPage.qml
    qml/pages/ReflectionsPage.qml
    qml/pages/JobsPage.qml
    qml/pages/SettingsAboutTab.qml
    qml/pages/SettingsDataTab.qml
    qml/pages/SettingsGeneralTab.qml
    qml/pages/SettingsGoalTab.qml
    qml/pages/SettingsPage.qml
    qml/pages/SettingsSpeechTab.qml
    qml/pages/RecordWorkspacePage.qml
    qml/dialogs/EditRunContent.qml
    qml/dialogs/WizardSlide.qml
    qml/dialogs/ReflectionEditorContent.qml
    qml/dialogs/ReflectionEditSession.qml
    qml/dialogs/ManualRunSubmission.qml)

# Preserve published resource URLs while physical sources reflect their owner.
# Explicit aliases also keep relative JavaScript imports stable in packaged QML.
foreach(mr_qml_file IN LISTS MR_QML_FILES)
    if(mr_qml_file MATCHES "^qml/(overlay|calibration)/")
        get_filename_component(mr_qml_name "${mr_qml_file}" NAME)
        set_source_files_properties("${mr_qml_file}" PROPERTIES
            QT_RESOURCE_ALIAS "qml/components/${mr_qml_name}")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# Icon resources.
#
# The job, role, content-type and status-effect PNGs are FINAL FANTASY XIV art,
# (C) SQUARE ENIX, bundled under the FINAL FANTASY XIV Materials Usage License
# (non-commercial use with attribution; the notice is shown on the settings page and
# in THIRD_PARTY_NOTICES.md). They are not covered by this project's GPL licence.
# -DMR_BUNDLE_GAME_ICONS=OFF builds without them: the UI then draws text badges for
# jobs, roles and content types and leaves status names as plain text, and a player
# may supply their own PNGs under %LOCALAPPDATA%\MentorRecorder\icons\ (JobCatalog,
# RoleCatalog and StatusCatalog look there first). The manifests hold no art and are
# bundled in every build: manifest.json, the role and content-type tables, and
# statuses.json (the status names in every client language and each icon's file
# name), so a player's own status icons are found without the game art too.
# See resources/icons/LICENSE-NOTE.md.
# ---------------------------------------------------------------------------
option(MR_BUNDLE_GAME_ICONS "Bundle the FFXIV icon PNGs (SQUARE ENIX art, Materials Usage License)" ON)
set(MR_ICON_JOBS "")
set(MR_ICON_JOBS_FRAMED "")
set(MR_ICON_CONTENT "")
set(MR_ICON_ROLES "")
set(MR_ICON_STATUSES "")
if(MR_BUNDLE_GAME_ICONS)
    file(GLOB MR_ICON_JOBS        RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} resources/icons/jobs/*.png)
    file(GLOB MR_ICON_JOBS_FRAMED RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} resources/icons/jobs_framed/*.png)
    file(GLOB MR_ICON_CONTENT     RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} resources/icons/content_types/*.png)
    file(GLOB MR_ICON_ROLES       RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} resources/icons/roles/*.png)
    # Status-effect icons drawn in reminder text (StatusCatalog); statuses.json, which
    # names them, is bundled below in every build. generate.py --status-icons adds and
    # drops PNGs together with that manifest, so the glob is re-read on every build
    # (CONFIGURE_DEPENDS): an IDE build that did not reconfigure would otherwise bundle
    # a manifest naming icons the resources lack, or list a PNG that is gone.
    file(GLOB MR_ICON_STATUSES    RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS
         resources/icons/statuses/*.png)
    message(STATUS "Bundling FFXIV icons (SQUARE ENIX art, Materials Usage License, non-commercial)")
endif()

# The icon resources live on the *library*, not on the executable: JobCatalog,
# RoleCatalog and StatusCatalog read them from ":/resources/icons/...", and the
# unit tests link the library only.
qt_add_resources(MentorRecorderDesktopLib "mr_icons"
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    FILES
        ${MR_ICON_JOBS}
        ${MR_ICON_JOBS_FRAMED}
        ${MR_ICON_CONTENT}
        ${MR_ICON_ROLES}
        ${MR_ICON_STATUSES}
        resources/icons/manifest.json
        resources/icons/statuses.json
        resources/status-terms.json
        resources/icons/content_types.json
        resources/icons/roles/manifest.json)

# Classifier weights derive from the same local game artwork as personal icons.
# Keep the public distribution boundary of MR_BUNDLE_GAME_ICONS unchanged.
if(MR_BUNDLE_GAME_ICONS)
    target_compile_definitions(MentorRecorderDesktopLib PRIVATE MR_BUNDLE_JOB_CLASSIFIER)
    qt_add_resources(MentorRecorderDesktopLib "mr_job_classifier"
        PREFIX "/"
        BASE ${CMAKE_CURRENT_SOURCE_DIR}
        FILES resources/models/job-icon-classifier.json)
endif()

# ---------------------------------------------------------------------------
# Bundled duty reference data.
#
# Read-only reference: it maps content_id to a level and an expansion so the history
# and statistics pages can fill the two cells $defs/Run and
# $defs/DungeonStatsRow are not allowed to carry. It never identifies a
# roulette and never makes a protocol profile usable. Screenshot import may
# also propose a name from this data, with visible original OCR and user review.
# (data/duties/README.md, docs/privacy-boundary.md section 7).
# ---------------------------------------------------------------------------
file(GLOB MR_DUTY_CATALOGUES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../../data/duties/*.json")
list(FILTER MR_DUTY_CATALOGUES EXCLUDE REGEX "[.]sample[.]json$")
file(GLOB MR_ROULETTE_CATALOGUES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../../data/roulettes/*.json")
qt_add_resources(MentorRecorderDesktopLib "mr_duties"
    PREFIX "/"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    FILES
        ${MR_DUTY_CATALOGUES}
        "${CMAKE_CURRENT_SOURCE_DIR}/../../data/duty-guides/ff14-org.json"
        # Display names of duties, jobs and roulettes in 繁體中文 / English / 日本語
        # (GameNames, data/i18n/README.md), and the Chinese roulette names they are
        # looked up by.
        "${CMAKE_CURRENT_SOURCE_DIR}/../../data/i18n/game-names.2026-12-14.json"
        ${MR_ROULETTE_CATALOGUES})

# Templates are saved from embedded bytes, independent of install location/network.
qt_add_resources(MentorRecorderDesktopLib "mr_import_templates"
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    FILES
        resources/import-templates/personal-records.xlsx
        resources/import-templates/personal-records.json
        resources/import-templates/instructions.txt)

qt_add_resources(MentorRecorderDesktopLib "mr_statistics"
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    FILES resources/statistics/main-scenario-membership.json)

# User-provided scroll materials are local and independent of the application theme.
qt_add_resources(MentorRecorderDesktopLib "mr_reflection_share"
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    FILES
        resources/reflection-share/duty-notes-scroll-v1.4.1/paper_tile.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/scroll_top.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/scroll_mid.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/scroll_bottom.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/frame_9slice.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/header_art.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/header_rule.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/side_gem.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/end_ornament.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/rail_node.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/rail_line.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/icon_plate.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/icon_tile.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/icon_placeholder.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/stamp_complete_1.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/stamp_complete_2.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/stamp_complete_3.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/entry_rule.png
        resources/reflection-share/duty-notes-scroll-v1.4.1/tag_9slice.png
)

# ---------------------------------------------------------------------------
# Bundled fonts.
#
# Cinzel and IBM Plex Mono carry Latin headings and figures; static Noto SC
# faces keep Chinese share typography independent of installed system fonts.
# Each family's SIL OFL 1.1 text is embedded alongside the original font files.
# registerBundledFonts() registers these resources before QML is loaded.
# ---------------------------------------------------------------------------
qt_add_resources(MentorRecorderDesktopLib "mr_fonts"
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}
    FILES
        resources/fonts/Cinzel-Regular.ttf
        resources/fonts/Cinzel-Bold.ttf
        resources/fonts/OFL.txt
        resources/fonts/IBMPlexMono-Medium.ttf
        resources/fonts/IBMPlexMono-SemiBold.ttf
        resources/fonts/IBMPlexMono-OFL.txt
        resources/fonts/NotoSerifSC-Regular.otf
        resources/fonts/NotoSerifSC-Bold.otf
        resources/fonts/NotoSerifSC-OFL.txt
        resources/fonts/NotoSansSC-Regular.otf
        resources/fonts/NotoSansSC-OFL.txt)

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
# The executable icon is original artwork (resources/app/README.md); windres compiles it.
# CMake's default RC compiler is the bare name "windres", which only works when the
# toolchain's bin directory is on PATH at build time. Resolve it next to the C++ compiler.
if(MINGW AND (NOT CMAKE_RC_COMPILER OR CMAKE_RC_COMPILER STREQUAL "windres"))
    get_filename_component(_mr_toolchain_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(MR_WINDRES NAMES windres llvm-windres x86_64-w64-mingw32-windres
        HINTS "${_mr_toolchain_bin}" NO_DEFAULT_PATH)
    if(MR_WINDRES)
        set(CMAKE_RC_COMPILER "${MR_WINDRES}" CACHE FILEPATH "Resource compiler" FORCE)
    endif()
endif()
enable_language(RC)

# ---------------------------------------------------------------------------
# Version stamping.
#
# MR_VERSION comes from Directory.Build.props through the root CMakeLists.txt.
# It reaches the executable by exactly two routes and no other:
#   * resources/app/app.rc.in -> ${CMAKE_CURRENT_BINARY_DIR}/app.rc, which is
#     what Explorer's "Details" tab and the installer's version check read;
#   * the MR_APP_VERSION compile definition, which main.cpp passes to
#     QApplication::setApplicationVersion (the --version output).
#
# Two shapes, deliberately: a Windows VERSIONINFO resource has four numeric
# fields and no room for a prerelease label, so FILEVERSION / PRODUCTVERSION and
# the FileVersion string use the numeric MR_VERSION, while the ProductVersion
# string - the one a person reads - carries MR_VERSION_FULL with its suffix.
# ---------------------------------------------------------------------------
set(MR_VERSION "${MentorRecorder_VERSION}")
set(MR_VERSION_MAJOR "${MentorRecorder_VERSION_MAJOR}")
set(MR_VERSION_MINOR "${MentorRecorder_VERSION_MINOR}")
set(MR_VERSION_PATCH "${MentorRecorder_VERSION_PATCH}")
set(MR_APP_RC "${CMAKE_CURRENT_BINARY_DIR}/app.rc")
configure_file(resources/app/app.rc.in "${MR_APP_RC}" @ONLY)
# windres resolves an ICON path against the directory of the script it is
# compiling, and it cannot open a path containing non-ASCII characters (this
# repository's name is Chinese by design - see mr_use_ascii_autogen_dir in the
# root CMakeLists.txt for the same problem in AUTOMOC). Copying the icon next to
# the generated script keeps the reference relative and the script pure ASCII.
configure_file(resources/app/app.ico "${CMAKE_CURRENT_BINARY_DIR}/app.ico" COPYONLY)
# The application manifest goes the same way and is embedded by app.rc.in (review
# OJ-5). Listing it as a source of the executable also tells Qt's finalizer
# (_qt_internal_finalize_windows_app) that the project brings its own, so no
# placeholder MentorRecorder.Desktop.exe.manifest is generated beside the binary.
configure_file(resources/app/MentorRecorder.Desktop.manifest
    "${CMAKE_CURRENT_BINARY_DIR}/MentorRecorder.Desktop.manifest" COPYONLY)
set_source_files_properties("${MR_APP_RC}" PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_BINARY_DIR}/app.ico;${CMAKE_CURRENT_BINARY_DIR}/MentorRecorder.Desktop.manifest")

qt_add_executable(MentorRecorder.Desktop WIN32
    cpp/main.cpp
    cpp/Motion.cpp
    cpp/Motion.h
    cpp/ScreenshotRun.cpp
    cpp/ScreenshotRun.h
    "${MR_APP_RC}"
    resources/app/MentorRecorder.Desktop.manifest)

target_compile_definitions(MentorRecorder.Desktop
    PRIVATE MR_APP_VERSION="${MR_VERSION_FULL}")

mr_use_ascii_autogen_dir(MentorRecorder.Desktop)

target_link_libraries(MentorRecorder.Desktop
    PRIVATE
        MentorRecorderDesktopLib Qt6::Widgets Qt6::QuickTemplates2Private Qt6::QuickPrivate)

# Distribution build only: pin Qt's prefix to the application folder (audit 2026-11-03
# Z4-1). Beside a deployed Qt6Core.dll, Qt takes the PARENT folder as its prefix whenever
# <parent>\lib\libQt6Core.a exists - for D:\MentorRecorder that is D:\lib, which any local
# account can create - and then looks for plugins and QML modules in <parent>\plugins and
# <parent>\qml ahead of the application's own. Qt reads an embedded :/qt/etc/qt.conf before
# any qt.conf or qt6.conf on disk, and "[Paths] Prefix = ." makes the prefix the application
# folder, which is what an untouched installation gets anyway. A development build loads Qt
# from the SDK and must keep the SDK as its prefix, so it gets nothing; the distribution
# build tree has no plugins beside the executable, so its tests name the SDK's through
# QT_PLUGIN_PATH and QML_IMPORT_PATH (tests/Desktop.Tests/CMakeLists.txt).
if(NOT MR_DEV_BUILD)
    # MinGW keeps a large COFF symbol table even in Release. Strip only the
    # distributed executable so development builds retain their symbols.
    if(MINGW)
        target_link_options(MentorRecorder.Desktop PRIVATE "$<$<CONFIG:Release>:-s>")
    endif()

    set(MR_QT_CONF "${CMAKE_CURRENT_BINARY_DIR}/qt-conf/qt.conf")
    file(CONFIGURE OUTPUT "${MR_QT_CONF}" CONTENT "[Paths]\nPrefix = .\n")
    set_source_files_properties("${MR_QT_CONF}" PROPERTIES QT_RESOURCE_ALIAS qt.conf)
    qt_add_resources(MentorRecorder.Desktop "mr_qt_conf" PREFIX "/qt/etc" FILES "${MR_QT_CONF}")
endif()

# ---------------------------------------------------------------------------
# Stage the C# Collector beside the Desktop executable.
#
# The Desktop launches MentorRecorder.Collector.exe from its own directory. An
# IDE build does not run scripts/build.ps1, so without this step the UI starts
# with "未找到 Collector" and every status stays at its default. Requires the
# .NET SDK on PATH; skipped with a notice otherwise.
# ---------------------------------------------------------------------------
option(MR_STAGE_COLLECTOR "Build the C# Collector and copy it next to MentorRecorder.Desktop.exe" ON)
find_program(MR_DOTNET_EXE dotnet)
get_filename_component(MR_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(MR_STAGE_COLLECTOR AND MR_DOTNET_EXE)
    add_custom_target(mr_stage_collector ALL
        COMMAND "${MR_DOTNET_EXE}" build
                "${MR_REPO_ROOT}/src/Collector/MentorRecorder.Collector.csproj"
                -c $<IF:$<CONFIG:Debug>,Debug,Release> -p:Platform=x64 --nologo -v q
        COMMAND "${CMAKE_COMMAND}"
                -DSOURCE_DIRECTORY=${MR_REPO_ROOT}/src/Collector/bin/x64/$<IF:$<CONFIG:Debug>,Debug,Release>/net8.0-windows/win-x64
                -DDEST=$<TARGET_FILE_DIR:MentorRecorder.Desktop>
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageCollector.cmake"
        COMMENT "Staging MentorRecorder.Collector beside the Desktop executable"
        VERBATIM)
    # Qt Creator builds the selected executable target, not necessarily ALL.
    # Stage its runtime prerequisite even when the Desktop binary is up to date;
    # a POST_BUILD command would miss a deleted or stale Collector in that case.
    # TARGET_FILE_DIR does not add the reverse dependency (CMP0112 is NEW).
    add_dependencies(MentorRecorder.Desktop mr_stage_collector)
else()
    message(STATUS "Collector staging skipped (MR_STAGE_COLLECTOR=${MR_STAGE_COLLECTOR}, dotnet=${MR_DOTNET_EXE}); run scripts/build.ps1, which stages one beside the Desktop, or configure with -DMR_DEV_COLLECTOR_DISCOVERY=ON and set MR_COLLECTOR_PATH")
endif()


set_source_files_properties(qml/Theme.qml
    PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

include(cmake/ProjectQtGraphs.cmake)

# JavaScript helpers are imported by file path (the icon tables, the community
# matchers, and MotionKit's MotionNumberFormat.js, which MotionLineChart and
# MotionRangeSlider import). Exporting them again through qmldir makes Qt reject
# the explicit versioned module import together with QTP0004's implicit
# self-import as ambiguous. Keep them embedded, compiled and linted.
set_source_files_properties(
    qml/components/Lucide.js
    qml/components/OverlayIcons.js
    qml/dialogs/DutyCommunityMatch.js
    qml/dialogs/DutyCommunityScope.js
    qml/motion/MotionNumberFormat.js
    PROPERTIES QT_QML_SKIP_QMLDIR_ENTRY TRUE)

# Put the QML module directly on the executable.  Keeping QML out of the
# reusable C++ library avoids an unnecessary static QML plugin and lets the
# unit tests link only the production logic they exercise.
# Qt Creator's QML/JS code model reads this cache entry independently of the
# executable. It needs the parent of the generated MentorRecorder/ directory.
list(APPEND QML_IMPORT_PATH "${CMAKE_CURRENT_BINARY_DIR}")
list(REMOVE_DUPLICATES QML_IMPORT_PATH)
set(QML_IMPORT_PATH "${QML_IMPORT_PATH}" CACHE STRING "QML import paths for Qt Creator" FORCE)

qt_add_qml_module(MentorRecorder.Desktop
    URI MentorRecorder
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    NO_IMPORT_SCAN
    SOURCES cpp/QmlRuntime.h cpp/QmlRuntime.cpp cpp/PopupMotion.h cpp/PopupMotion.cpp
    QML_FILES ${MR_QML_FILES}
    # MotionShockwave's compiled shader, loaded from beside the component. It is
    # built in the kit (tools/build_shaders.py), so no Qt Shader Tools here.
    RESOURCES qml/motion/MotionShockwave.frag.qsb)

# ---------------------------------------------------------------------------
# Interface translations (界面语言).
#
# Simplified Chinese is the source text of every qsTr() / tr(); i18n/*.ts hold
# 繁體中文, English and 日本語. lrelease compiles them into :/i18n/*.qm on every
# build; the `update_translations` target (lupdate) refreshes the .ts files from
# the QML and C++ sources and is run by hand after strings change. Locations are
# left out so a moved line does not rewrite the catalogues.
# ---------------------------------------------------------------------------
# Bundled data, fonts and licence texts carry no translatable strings.
set_property(TARGET MentorRecorder.Desktop MentorRecorderDesktopLib
    PROPERTY QT_EXCLUDE_SOURCES_FROM_TRANSLATION "*/resources/*" "*/data/*")
qt_add_translations(MentorRecorder.Desktop
    SOURCE_TARGETS MentorRecorder.Desktop MentorRecorderDesktopLib
    TS_FILES
        i18n/mentor_recorder_zh_TW.ts
        i18n/mentor_recorder_en.ts
        i18n/mentor_recorder_ja.ts
    NO_GENERATE_PLURALS_TS_FILE
    RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -source-language zh_CN -locations none -no-obsolete)

set_target_properties(MentorRecorder.Desktop PROPERTIES
    OUTPUT_NAME "MentorRecorder.Desktop"
    QT_QML_MODULE_NO_IMPORT_SCAN TRUE)

# The screenshot / headless CLI needs console output on Windows; keep the GUI
# subsystem but write diagnostics through qInstallMessageHandler to stderr,
# which is attached when started from a console.
