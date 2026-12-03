pragma ComponentBehavior: Bound
import QtQuick

// A halo of light that grows from a point and passes over the content like a
// shockwave: four soft colour rings, and the content under them bent a few
// pixels as if by one lens. After "A physical shockwave halo effect"
// (vibedesign.tips, no. 013). About a second long and hard to miss, so it
// belongs to rare moments (a language or workspace switch, calling an
// assistant), never to a button pressed all day.
//
// Lay it exactly over `source` as a sibling above it, never inside it:
//
//     Item { id: page; anchors.fill: parent /* the content */ }
//     MotionShockwave { id: wave; anchors.fill: page; source: page; dark: ... }
//
//   wave.play(x, y)            the halo alone, from (x, y) in this item
//   wave.reveal(change, x, y)  captures the content, calls change() (which
//                              swaps a language, a data set, a layout...) and
//                              lets the halo's front uncover the new content:
//                              outside the front the old frame, inside it the
//                              live one, so nothing changes at a stroke
//
// Without `source` only the rings are drawn, over whatever lies below. Nothing
// is drawn or kept at rest: the frame exists only while a halo runs and never
// takes input. With `animated` false, on a renderer without shaders
// (`supported` false), or while the item or its window is hidden or minimised
// (`presentable` false), play() does nothing and returns false, and reveal()
// just calls change() at once and returns false.
// finished() follows every reveal() - after its halo, or, when none is drawn,
// shortly after change() has been applied - and every play() that returned
// true; it is emitted on a later turn of the event loop, never from inside the call.
// Not reproduced from the reference: glints on borders and the glass bevel at
// the edge (both need a second capture of the page's lines).
Item {
    id: root

    property bool animated: true
    /// The content that is bent and, for reveal(), captured. Must cover the
    /// same area as this item and must not contain it.
    property Item source: null
    /// True adds light (screen blending), false tints: set it to the host's dark mode.
    property bool dark: false
    /// The rings, inside to outside. The defaults are the reference's "Halo" palette.
    property color ring0: root.dark ? "#ff963c" : "#ff8c32"
    property color ring1: root.dark ? "#ffbe46" : "#ffaf3c"
    property color ring2: root.dark ? "#ffe178" : "#f5c850"
    property color ring3: root.dark ? "#fff5d2" : "#ffe196"
    /// One ring's width; the halo spans about six of them.
    property real ringWidth: 110
    /// The lens's largest push, in pixels; 0 leaves the content straight.
    property real bend: 7
    /// How far red and blue part from green along the push; 0 keeps small text clean.
    property real split: 0.08
    /// The lens fades out over this distance before the item's edge.
    property real edgeFade: 56
    property int duration: 1000
    /// The front's radius at the start; it ends one ring past the farthest corner.
    property real startRadius: 20
    /// Frames a reveal lets pass after its change; the ring sets off on the frame
    /// after them (so settleFrames + 1 frames after the change).
    property int settleFrames: 2
    /// reveal() gives up waiting for the capture after this long and just calls change().
    property int captureTimeout: 1000

    readonly property bool running: root.frame !== null || root.pendingChange !== null
    /// A hidden or minimised window draws nothing and never answers a capture,
    /// so no halo starts there and reveal() applies its change at once.
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    /// The software renderer draws no shader effects.
    readonly property bool supported: root.GraphicsInfo.api !== GraphicsInfo.Software
                                      && root.GraphicsInfo.api !== GraphicsInfo.Unknown
    /// The frame while a halo is on screen, otherwise null.
    property Item frame: null
    /// Halos started so far.
    property int playedCount: 0
    property var pendingChange: null
    property int generation: 0
    property int finishesDue: 0

    signal finished()

    function canPlay() {
        return root.animated && root.supported && root.presentable && root.width > 0 && root.height > 0
                && root.duration > 0
    }

    /// Returns whether a halo was started.
    function play(x, y) {
        root.finish()
        if (!root.canPlay())
            return false
        root.show(null, x, y)
        return true
    }

    /// Returns whether a halo may follow (the capture was requested); either way
    /// change() is applied exactly once and finished() follows.
    function reveal(change, x, y) {
        root.finish()
        if (!root.canPlay() || !root.source || !root.source.visible) {
            change()
            root.finishLater()
            return false
        }
        const generation = ++root.generation
        root.pendingChange = change
        // Device pixels, so the old frame stays sharp on a scaled display.
        const ratio = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        const size = Qt.size(Math.ceil(root.source.width * ratio), Math.ceil(root.source.height * ratio))
        const requested = root.source.grabToImage(function(result) {
            if (generation !== root.generation)
                return
            captureWait.stop()
            root.pendingChange = null
            change()
            if (root.canPlay())
                root.show(result, x, y)
            else
                root.finishLater()
        }, size)
        if (!requested) {
            root.pendingChange = null
            change()
            root.finishLater()
            return false
        }
        captureWait.restart()
        return true
    }

    /// Ends a halo now; a change still waiting for its capture is applied.
    function finish() {
        captureWait.stop()
        root.generation += 1
        const change = root.pendingChange
        root.pendingChange = null
        if (change) {
            change()
            // That reveal ends here without a halo.
            root.finishLater()
        }
        root.dropFrame()
    }

    // finished() for a reveal that drew no halo, after the caller has returned
    // (a host may connect to the signal right after calling reveal()).
    // Counted, because Qt.callLater runs a function once however often it is queued.
    function finishLater() {
        root.finishesDue += 1
        Qt.callLater(root.emitFinished)
    }
    function emitFinished() {
        while (root.finishesDue > 0) {
            root.finishesDue -= 1
            root.finished()
        }
    }

    function dropFrame() {
        if (!root.frame)
            return
        const item = root.frame as HaloFrame
        root.frame = null
        item.stopAndHide()
        item.destroy()
        root.finished()
    }

    function show(grab, x, y) {
        const generation = root.generation
        const item = frameComponent.createObject(root, { grab: grab, centerX: x, centerY: y })
        if (!item) {
            root.finishLater()
            return
        }
        root.playedCount += 1
        root.frame = item
        item.done.connect(function() {
            if (generation === root.generation && root.frame === item)
                root.dropFrame()
        })
        item.start()
    }

    onAnimatedChanged: if (!root.animated) root.finish()
    // Hidden or minimised mid-reveal: the change waiting for its capture is
    // applied now, and a running halo ends, like every other MotionKit motion.
    onPresentableChanged: if (!root.presentable) root.finish()

    // A window that is not drawn for another reason never delivers the capture either.
    Timer {
        id: captureWait
        interval: root.captureTimeout
        onTriggered: root.finish()
    }

    Component {
        id: frameComponent

        HaloFrame {
        }
    }

    component HaloFrame: Item {
        id: frame

        property var grab: null
        property real centerX: 0
        property real centerY: 0
        /// 0..1 over the halo's life.
        property real progress: 0
        readonly property real farthest: Math.hypot(Math.max(frame.centerX, frame.width - frame.centerX),
                                                    Math.max(frame.centerY, frame.height - frame.centerY))
        // Very fast at first, slow near the far edge.
        readonly property real radius: root.startRadius
                + (frame.farthest + root.ringWidth - root.startRadius)
                  * (1 - Math.pow(2, -9 * frame.progress)) / (1 - Math.pow(2, -9))
        // Up within the first 3%, gone by the end.
        readonly property real strength: Math.min(1, frame.progress / 0.03) * (1 - Math.pow(frame.progress, 2.2))

        signal done()

        // The change behind a reveal (a retranslated or restyled window) costs
        // one long frame. The halo sets off only after that frame is on screen,
        // behind the still old picture: started at once, its clock would run
        // through the stall and the ring would appear already far out.
        function start() {
            if (frame.grab && root.settleFrames > 0) {
                settle.seen = 0
                settle.start()
            } else {
                grow.start()
            }
        }

        function stopAndHide() {
            settle.stop()
            grow.stop()
            frame.visible = false
        }

        FrameAnimation {
            id: settle
            property int seen: 0
            onTriggered: {
                settle.seen += 1
                if (settle.seen > root.settleFrames) {
                    settle.stop()
                    grow.start()
                }
            }
        }

        anchors.fill: parent

        Image {
            id: capturedFrame
            anchors.fill: parent
            source: frame.grab ? frame.grab.url : ""
            visible: false
            cache: false
            asynchronous: false
            smooth: true
        }

        // Bound in place of a missing source, so the shader always has a texture.
        Rectangle {
            id: blank
            width: 1
            height: 1
            visible: false
            color: "transparent"
        }

        ShaderEffectSource {
            id: liveContent
            anchors.fill: parent
            sourceItem: root.source ? root.source : blank
            live: true
            hideSource: false
            visible: false
        }

        ShaderEffect {
            anchors.fill: parent
            blending: true

            property variant source: liveContent
            property variant oldFrame: frame.grab ? capturedFrame : liveContent
            property size itemSize: Qt.size(width, height)
            property point center: Qt.point(frame.centerX, frame.centerY)
            property real radius: frame.radius
            property real strength: frame.strength
            property real ringWidth: root.ringWidth
            property real bend: root.bend
            property real split: root.split
            property real edgeFade: root.edgeFade
            property real darkMode: root.dark ? 1 : 0
            property real swapFrames: frame.grab ? 1 : 0
            property real hasSource: root.source ? 1 : 0
            property color ring0: root.ring0
            property color ring1: root.ring1
            property color ring2: root.ring2
            property color ring3: root.ring3

            fragmentShader: Qt.resolvedUrl("MotionShockwave.frag.qsb")
        }

        NumberAnimation {
            id: grow
            target: frame
            property: "progress"
            from: 0
            to: 1
            duration: root.duration
            onFinished: frame.done()
        }
    }
}
