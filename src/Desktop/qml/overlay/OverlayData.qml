import QtQuick
import MentorRecorder 1.0

// What the statistics float shows, derived once from the application's own
// models (docs/ui-design.md §4.9): the goal progress, the run in progress, the
// per-duty average, the pending records, and the colours and single-character
// badges of the duty categories. The modules and the mini bar read it; nothing
// here writes to the backend.
QtObject {
    id: data

    readonly property var controller: Runtime.app.statisticsOverlay
    readonly property bool labels: controller.labels

    // ------------------------------------------------------------ 累计进度 --
    // Known once the first listed region has been read on this connection: the
    // list holds read regions only. Not App.achievementSettingsLoaded, which is
    // the 成就 editor's region and says nothing about these (review L3-2).
    readonly property var regionalAchievements: Runtime.app.visibleAchievements
    readonly property bool progressKnown: regionalAchievements.length > 0
    readonly property var primaryAchievement: regionalAchievements.length > 0 ? regionalAchievements[0] : ({})
    readonly property string primaryRegion: primaryAchievement.region || "CN"
    readonly property int progress: Number(primaryAchievement.achievement_progress || 0)
    readonly property int goal: Math.max(1, Number(primaryAchievement.goal_count || 2000))
    readonly property int baseline: Number(primaryAchievement.baseline_completed_count || 0)
    readonly property real progressRatio: Math.min(1, progress / goal)
    readonly property int remaining: Math.max(0, goal - progress)
    readonly property string primaryProgressTip: qsTr("累计进度 %1 / %2（%3）\n还差 %4 次 · 含起始次数 %5 次")
        .arg(progress, goal, Runtime.fmt.percent(progressRatio, 1), remaining, baseline)

    readonly property string progressTip: regionalAchievements.map(function(row) {
        return Theme.live(Runtime.fmt.regionLabel(row.region)) + " · "
            + qsTr("累计进度 %1 / %2（%3）\n还差 %4 次 · 含起始次数 %5 次")
              .arg(row.achievement_progress,
                   row.goal_count,
                   Runtime.fmt.percent(row.achievement_progress / Math.max(1, row.goal_count), 1),
                   row.remaining,
                   row.baseline_completed_count)
    }).join("\n\n")
    onPrimaryRegionChanged: { plus = 0; observedProgress = -1; primeProgress() }

    // "+N": the completions counted while the float was open, shown for a
    // few seconds after each one (the design's plus pill). A new 起始次数 or
    // goal moves the figure too but is no completion: like the lap
    // celebration (StatisticsController::observeAchievement), the read that
    // brings it, or one while a save is in flight, only re-primes.
    property int plus: 0
    property int observedProgress: -1
    property int observedBaseline: -1
    property int observedGoal: -1
    // The region's figures are its current character's: another character made
    // current is no completion either (audit 2026-11-20 L3-8).
    property var observedProfile: null
    readonly property Timer plusTimer: Timer {
        interval: 6000
        onTriggered: data.plus = 0
    }
    // The settings are read from App, not from the bindings above: those may
    // not have caught up with the same dashboard update yet.
    function primeProgress() {
        observedProgress = Number(primaryAchievement.achievement_progress || 0)
        observedBaseline = Number(primaryAchievement.baseline_completed_count || 0)
        observedGoal = Number(primaryAchievement.goal_count || 0)
        observedProfile = shownProfile()
    }
    function shownProfile() {
        return primaryAchievement.profile_id === undefined ? null : primaryAchievement.profile_id
    }
    onProgressChanged: {
        const sameSettings = Number(primaryAchievement.baseline_completed_count || 0) === observedBaseline
                             && Number(primaryAchievement.goal_count || 0) === observedGoal
                             && shownProfile() === observedProfile
        // Runs moved onto the current character (BIND, 改角色, 更正原始区服) are no
        // completions either, up to and including the read after the move.
        if (observedProgress >= 0 && progressKnown && sameSettings && !Runtime.app.baselineSaving
                && !Runtime.app.runMovesSettling && progress > observedProgress) {
            plus += progress - observedProgress
            plusTimer.restart()
        }
        if (progressKnown) primeProgress()
    }
    onProgressKnownChanged: if (progressKnown) primeProgress()
    // A switch that leaves the figure as it was still re-primes, or the next
    // completion of the new character would be taken for another switch.
    readonly property var primaryProfile: shownProfile()
    onPrimaryProfileChanged: if (progressKnown) primeProgress()

    // ------------------------------------------------------------ 当前副本 --
    readonly property string runState: Runtime.app.currentRunState
    readonly property var run: Runtime.app.currentRun && Runtime.app.currentRun.run && Runtime.app.currentRun.run.run_id
                               ? Runtime.app.currentRun.run : null
    readonly property string dutyPhase: String(Runtime.app.currentRun.duty_phase || "")
    readonly property bool matched: !!run && runState === "MENTOR_MATCHED"
    readonly property bool entered: !!run && runState === "ENTERED_DUTY"
    readonly property bool completed: !!run && runState === "COMPLETED"
    readonly property bool ended: !!run && runState === "UNKNOWN_FINAL_STATE"
    /// 当前副本 / 副本用时 are shown while one of these holds. Decided from
    /// runState in one step: built from the four booleans above it read a
    /// stale neighbour while they were re-evaluated one after another and
    /// flickered false between 已匹配 and 进本, which rebuilt every module
    /// (whether it surfaced depended on which other bindings read them).
    readonly property bool inRun: !!run && (runState === "MENTOR_MATCHED" || runState === "ENTERED_DUTY"
                                            || runState === "COMPLETED" || runState === "UNKNOWN_FINAL_STATE")
    readonly property string runName: run ? (Theme.dutyName(run) || qsTr("未识别")) : ""
    readonly property string runCategory: run ? String(run.duty_category || "") : ""
    readonly property string runJobName: run ? (Theme.jobName(run) || qsTr("未知")) : ""
    readonly property string runTip: {
        if (matched) return qsTr("已匹配导随，等待进本")
        if (entered) return qsTr("已进入副本 · %1 · %2").arg(runName, runJobName)
        if (completed) return qsTr("通关 · %1 · %2").arg(runName, runJobName)
        if (ended) return qsTr("结果待确认 · %1 · %2").arg(runName, runJobName)
        return ""
    }

    // ------------------------------------------------------------ 副本用时 --
    // Elapsed since entry comes from the controller (extrapolated from the
    // Collector's figure); the wait since the match is counted here.
    property int clockTick: 0
    readonly property Timer clock: Timer {
        interval: 1000
        repeat: true
        running: data.matched
        onTriggered: data.clockTick += 1
    }
    readonly property real elapsedMs: {
        Theme.trackBindingDependency(clockTick)
        if (!run) return 0
        if (matched) {
            const matchedAt = Date.parse(String(run.matched_at_utc || ""))
            return isNaN(matchedAt) ? 0 : Math.max(0, Date.now() - matchedAt)
        }
        if (entered) return Number(Runtime.app.liveElapsedMs || 0)
        return Number(run.duration_ms || 0)
    }
    /// This duty's average over completed runs, from the statistics page's rows.
    readonly property real averageMs: {
        Theme.trackBindingDependency(Runtime.app.dungeons.count)
        if (!run) return 0
        const rows = Runtime.app.dungeons.topRows(0)
        const contentId = Number(run.content_id || 0)
        const name = String(run.duty_name || "")
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            if (String(row.region || "UNKNOWN") !== String(run.region || "UNKNOWN")) continue
            const sameId = contentId > 0 && Number(row.content_id || 0) === contentId
            const sameName = contentId <= 0 && name.length > 0 && String(row.duty_name || "") === name
            if (sameId || sameName) return Number(row.avg_duration_ms || 0)
        }
        return 0
    }
    readonly property bool hasAverage: averageMs > 0
    /// A duty met for the first time has no average yet; until it has, the
    /// timed runs of its category give the pace bar a scale. The rows carry no
    /// count of timed runs, so each duty's average weighs by its completions.
    readonly property real categoryAverageMs: {
        Theme.trackBindingDependency(Runtime.app.dungeons.count)
        if (!run || hasAverage || runCategory.length === 0) return 0
        const rows = Runtime.app.dungeons.topRows(0)
        let total = 0
        let weight = 0
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            if (String(row.region || "UNKNOWN") !== String(run.region || "UNKNOWN")) continue
            const average = Number(row.avg_duration_ms || 0)
            if (average <= 0 || String(row.duty_category || "") !== runCategory) continue
            const completions = Math.max(1, Number(row.completed_count || 0))
            total += average * completions
            weight += completions
        }
        return weight > 0 ? total / weight : 0
    }
    /// The pace bar's scale: the duty's own average, else its category's.
    /// With neither there is nothing to measure against and the bar is not
    /// shown (a span of elapsed × 1.3 held it at 77 % whatever the time).
    readonly property real referenceMs: hasAverage ? averageMs : categoryAverageMs
    readonly property bool hasReference: referenceMs > 0
    /// The bar spans 130 % of the reference, the mark sits at the reference.
    readonly property real paceSpanMs: Math.max(1, referenceMs * 1.3)
    readonly property real paceRatio: hasReference ? Math.min(1, elapsedMs / paceSpanMs) : 0
    readonly property real averageRatio: hasReference ? referenceMs / paceSpanMs : 0
    readonly property bool overAverage: entered && hasReference && elapsedMs > referenceMs
    readonly property bool underAverage: completed && hasAverage && elapsedMs <= averageMs
    readonly property string elapsedText: Runtime.fmt.duration(elapsedMs)
    readonly property string averageText: hasAverage ? qsTr("均 %1").arg(Runtime.fmt.duration(averageMs))
                                                     : qsTr("同类均 %1").arg(Runtime.fmt.duration(referenceMs))
    readonly property string deltaText: {
        if (!completed || !hasAverage) return ""
        const diff = Math.abs(averageMs - elapsedMs)
        return (elapsedMs <= averageMs ? "−" : "+") + Runtime.fmt.duration(diff)
    }
    readonly property string timeTip: {
        if (matched) return qsTr("匹配后已过 %1").arg(elapsedText)
        if (entered) return hasAverage ? qsTr("已进行 %1 · 该副本平均 %2").arg(elapsedText, Runtime.fmt.duration(averageMs))
                          : hasReference ? qsTr("已进行 %1 · 同类副本平均 %2").arg(elapsedText,
                                                                          Runtime.fmt.duration(referenceMs))
                                         : qsTr("已进行 %1").arg(elapsedText)
        if (completed && hasAverage)
            return elapsedMs <= averageMs
                   ? qsTr("用时 %1 · 比平均快 %2").arg(elapsedText, Runtime.fmt.duration(averageMs - elapsedMs))
                   : qsTr("用时 %1 · 比平均慢 %2").arg(elapsedText, Runtime.fmt.duration(elapsedMs - averageMs))
        return qsTr("用时 %1").arg(elapsedText)
    }

    // ------------------------------------------------------------ 待处理 --
    readonly property var pending: Runtime.app.recovery ? Runtime.app.recovery.items : []
    readonly property int pendingCount: pending.length
    // The count holds runs waiting for their result, for a note, or with an
    // unsaved draft, so the words claim none of those for all of them.
    // %n: the count picks its plural form ("1 run" in English; review 2026-12-14, #39).
    readonly property string pendingTip: qsTr("%n 条记录待处理，点击逐条处理", "", pendingCount)
    property bool pendingNew: false
    // How many arrived while the pill is up: one change can bring several
    // (audit 2026-11-10 L3-4).
    property int pendingAdded: 0
    property int observedPending: -1
    readonly property Timer pendingTimer: Timer {
        interval: 3200
        onTriggered: { data.pendingNew = false; data.pendingAdded = 0 }
    }
    onPendingCountChanged: {
        if (observedPending >= 0 && pendingCount > observedPending) {
            pendingAdded += pendingCount - observedPending
            pendingNew = true
            pendingTimer.restart()
        }
        observedPending = pendingCount
    }
    function openPending() {
        if (!Runtime.app.recovery || pendingCount === 0) return
        const first = pending[0]
        Runtime.app.recovery.requestOpen(first.runId || first.run_id)
    }

    // ------------------------------------------------------------ 颜色 --
    readonly property color ok: Theme.green
    /// The design's --warn: the yellow of the gilded themes, a readable amber
    /// in the light ones.
    readonly property color warn: Theme.eorzea
        ? (Theme.dark ? Theme.yellow : (Theme.harendotes ? "#a77a06" : Theme.yellow))
        : (Theme.dark ? "#e6c26a" : "#c58a12")
    /// Big figures: the heading face in gold (classic: the mono face in text).
    readonly property color figure: Theme.eorzea ? Theme.gold2 : Theme.textPrimary
    readonly property color accent: Theme.eorzea ? Theme.gold2 : Theme.accent
    readonly property color barFill: Theme.eorzea ? Theme.gold2 : Theme.accent

    // The category colours mirror the statistics page's category legend
    // (DungeonStatsModel::categoryBreakdown); 极神 is a display-only bucket
    // and uses the trials icon, never a separate run category.
    readonly property var categoryKeys: ["四人迷宫", "讨伐歼灭战", "大型任务", "团队任务", "行会令"]
    function categoryToken(category) {
        switch (String(category || "")) {
        case "四人迷宫": return "dutyDungeon"
        case "讨伐歼灭战": return "dutyTrial"
        case "大型任务": return "dutyAlliance"
        case "团队任务": return "dutyRaid"
        case "行会令": return "dutyGuild"
        default: return "neutral500"
        }
    }
    function categoryColor(category) { return Theme.token(categoryToken(category)) }
    function categoryBadgeForeground(category) {
        return categoryToken(category) === "neutral500" ? Theme.badgeForeground : Theme.dutyBadgeForeground
    }
    function categoryBadge(category) {
        switch (String(category || "")) {
        case "四人迷宫": return qsTr("迷")
        case "讨伐歼灭战": return qsTr("讨")
        case "大型任务": return qsTr("大")
        case "团队任务": return qsTr("团")
        case "行会令": return qsTr("令")
        default: return "?"
        }
    }
    /// Resolve a localized legend label to the game icon's canonical category.
    function categoryForLabel(label) {
        Theme.trackBindingDependency(Theme.langRevision)
        for (let i = 0; i < categoryKeys.length; ++i)
            if (Theme.categoryName(categoryKeys[i]) === label) return categoryKeys[i]
        if (label === qsTr("极神")) return "讨伐歼灭战"
        return ""
    }
    function roleColor(group) { return Theme.token(Runtime.jobs.tokenForRoleGroup(group)) }
}
