import QtQuick

// A loader that draws an icon: each shape of the icon is taken as a closed curve
// and turned into a Fourier series, and a trail of points runs along every curve
// the first `harmonics` terms give back - optionally with the turning circles
// (epicycles) that carry the head of the largest one. Any application's icon
// becomes its loading animation.
//
// Give it `source` (an image), `points` (one outline as [[x, y], …] in any units,
// in drawing order) or `paths` (several outlines drawn together, each with its
// own way of moving):
//   paths: [{ points: [[x, y], …], reverse: false, spin: 0 }, …]
// `reverse` runs that outline's trail the other way round; `spin` turns that
// outline by so many degrees, about the centre of the whole figure, each time
// its trail has gone round once - a star that takes a quarter turn per lap.
// The paths share one coordinate system and are scaled together.
// From an image the shapes are found like this: where the image is opaque it is
// split into its light and its dark parts (at the mean brightness); every
// connected light or dark area of some size is a shape, and its outer edge is
// drawn. So a light emblem on a dark plate gives the plate's edge, the emblem's
// parts and the gaps inside them. `detail: false` keeps only the silhouette (the
// edge of everything opaque). `frame: false` (the default) leaves out the icon's
// own border and backing plate - any area that touches the outside or spans the
// whole icon - so only the artwork inside is drawn, enlarged to fill the item.
// At most `shapes` curves are kept, longest first.
// Fewer harmonics give rounder, more abstract figures; more follow the icon
// closely.
// Still (the outlines and resting trails) without motion or while hidden.
Item {
    id: root

    property url source
    property var points: []
    property var paths: []
    // A binding that has not resolved yet gives undefined, not an empty list.
    readonly property int pointCount: points ? points.length : 0
    readonly property int pathCount: paths ? paths.length : 0
    property int harmonics: 40
    property bool detail: true
    // Whether the icon's own frame is drawn too: its outer edge and a plate that
    // fills it. Off, only the artwork inside is drawn, enlarged to fill the item.
    // Ignored without detail (the silhouette is the frame).
    property bool frame: false
    property int shapes: 8
    property color color: "#3b82f6"
    property color pathColor: Qt.rgba(color.r, color.g, color.b, 0.14)
    // Points of the trail on the longest curve; shorter curves get their share.
    property int particles: 64
    // The trail's length as a share of each curve.
    property real trail: 0.36
    property real strokeWidth: Math.max(1.2, Math.min(width, height) / 40)
    // How many of the largest circles are drawn carrying the head; 0 for none.
    property int epicycles: 0
    property color epicycleColor: Qt.rgba(color.r, color.g, color.b, 0.28)
    // The grid the image is read on, in px; larger follows fine detail, costs
    // more once. It is the same on a screen scaled above 100 %: the image is
    // drawn that many device pixels wide to be read.
    property int resolution: 96
    property bool running: true
    property bool animated: true
    property int period: 5200
    property real phase: 0

    // One entry per shape: { terms: [{ k, re, im, amp }] largest first,
    // outline: [[x, y] × 256] in [-1, 1], length, reverse, spin }.
    property var curves: []
    // Completed laps, and the share of a lap a spinning outline takes to turn.
    property int laps: 0
    property real lastPhase: 0
    property real spinShare: 0.18
    readonly property bool ready: curves.length > 0
    // True when `source` could not be read or held no shape; nothing is drawn then.
    property bool failed: false
    readonly property bool travelling: run.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: 64
    implicitHeight: 64

    NumberAnimation {
        id: run
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.period
        loops: Animation.Infinite
        running: root.running && root.animated && root.presentable && root.ready
    }
    onPhaseChanged: {
        if (phase < lastPhase)
            ++laps
        lastPhase = phase
        canvas.requestPaint()
    }
    onColorChanged: canvas.requestPaint()
    onCurvesChanged: canvas.requestPaint()
    onTravellingChanged: {
        // Stopped, the trails rest where `animated: false` shows them, and the
        // next start counts no lap and turns no outline that has not gone round.
        if (!travelling) {
            lastPhase = 0
            phase = 0
            laps = 0
        }
        canvas.requestPaint()
    }
    onPointsChanged: rebuild()
    onPathsChanged: rebuild()
    onHarmonicsChanged: rebuild()
    onDetailChanged: canvas.load()
    onFrameChanged: canvas.load()
    onShapesChanged: canvas.load()
    onSourceChanged: canvas.load()
    Component.onCompleted: rebuild()

    // Reads the lists themselves: the counts above are bindings and may not have
    // followed yet when a change of `paths` or `points` calls this.
    function rebuild() {
        const many = paths || [], one = points || []
        if (many.length > 0 || one.length > 2) {
            canvas.pendingSource = ""
            failed = false
            curves = many.length > 0 ? analyse(fit(many.map(path => path.points)), many)
                                     : analyse([fit([one])[0]])
        } else if (canvas.traced.length > 0)
            curves = analyse(canvas.traced)
        else {
            // Nothing given (yet): no figure from an earlier source stays on screen.
            curves = []
            canvas.load()
        }
    }

    // Outlines given in any units, moved and scaled together into [-1, 1].
    function fit(outlines) {
        let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity
        for (const shape of outlines) {
            for (const p of shape) {
                minX = Math.min(minX, p[0]); maxX = Math.max(maxX, p[0])
                minY = Math.min(minY, p[1]); maxY = Math.max(maxY, p[1])
            }
        }
        const cx = (minX + maxX) / 2, cy = (minY + maxY) / 2
        const half = Math.max(maxX - minX, maxY - minY) / 2 || 1
        return outlines.map(shape => shape.map(p => [(p[0] - cx) / half, (p[1] - cy) / half]))
    }

    // The outer edge of the area labelled `label` in a w x h label grid, walked
    // clockwise from its first pixel (Moore neighbour tracing).
    function trace(labels, w, h, label, start) {
        const steps = [[1, 0], [1, 1], [0, 1], [-1, 1], [-1, 0], [-1, -1], [0, -1], [1, -1]]
        const sx = start % w, sy = Math.floor(start / w)
        const contour = [[sx, sy]]
        let x = sx, y = sy, back = 4
        for (let guard = 0; guard < w * h * 4; ++guard) {
            let moved = false
            for (let i = 1; i <= 8; ++i) {
                const d = (back + i) % 8
                const nx = x + steps[d][0], ny = y + steps[d][1]
                if (nx >= 0 && ny >= 0 && nx < w && ny < h && labels[ny * w + nx] === label) {
                    x = nx
                    y = ny
                    back = (d + 4) % 8
                    moved = true
                    break
                }
            }
            if (!moved || (x === sx && y === sy))
                break
            contour.push([x, y])
        }
        return contour
    }

    // Every connected area of equal class (4-connected) gets its own label.
    // classes: 0 = outside the icon, 1 = dark, 2 = light. Returns the areas as
    // { label, start, size, klass, outer, spanX, spanY }; outer = it touches the
    // outside of the icon.
    function areas(classes, labels, w, h) {
        const found = []
        const stack = []
        let next = 1
        for (let i = 0; i < classes.length; ++i) {
            if (classes[i] === 0 || labels[i] !== 0)
                continue
            const label = next++
            let size = 0, outer = false
            let minX = w, maxX = 0, minY = h, maxY = 0
            labels[i] = label
            stack.push(i)
            while (stack.length > 0) {
                const at = stack.pop()
                ++size
                const x = at % w, y = Math.floor(at / w)
                minX = Math.min(minX, x); maxX = Math.max(maxX, x)
                minY = Math.min(minY, y); maxY = Math.max(maxY, y)
                // At the image's edge, or beside a pixel that is not part of the icon.
                if (x === 0 || x === w - 1 || y === 0 || y === h - 1
                        || classes[at - 1] === 0 || classes[at + 1] === 0 || classes[at - w] === 0 || classes[at + w] === 0)
                    outer = true
                if (x > 0 && labels[at - 1] === 0 && classes[at - 1] === classes[i]) { labels[at - 1] = label; stack.push(at - 1) }
                if (x < w - 1 && labels[at + 1] === 0 && classes[at + 1] === classes[i]) { labels[at + 1] = label; stack.push(at + 1) }
                if (at >= w && labels[at - w] === 0 && classes[at - w] === classes[i]) { labels[at - w] = label; stack.push(at - w) }
                if (at < w * (h - 1) && labels[at + w] === 0 && classes[at + w] === classes[i]) { labels[at + w] = label; stack.push(at + w) }
            }
            found.push({ label: label, start: i, size: size, klass: classes[i], outer: outer,
                         spanX: maxX - minX + 1, spanY: maxY - minY + 1 })
        }
        return found
    }

    // `count` points spaced evenly along the closed polyline `shape`.
    function resample(shape, count) {
        const n = shape.length
        const lengths = [0]
        for (let i = 0; i < n; ++i) {
            const p = shape[i], q = shape[(i + 1) % n]
            lengths.push(lengths[i] + Math.hypot(q[0] - p[0], q[1] - p[1]))
        }
        const total = lengths[n]
        if (total <= 0)
            return { samples: [], length: 0 }
        const out = []
        let seg = 0
        for (let j = 0; j < count; ++j) {
            const at = total * j / count
            while (seg < n - 1 && lengths[seg + 1] < at)
                ++seg
            const p = shape[seg], q = shape[(seg + 1) % n]
            const span = lengths[seg + 1] - lengths[seg]
            const f = span > 0 ? (at - lengths[seg]) / span : 0
            out.push([p[0] + (q[0] - p[0]) * f, p[1] + (q[1] - p[1]) * f])
        }
        return { samples: out, length: total }
    }

    // The discrete Fourier series of each outline (already in [-1, 1]), cut to
    // ±harmonics, with the curve those terms draw.
    function analyse(outlines, ways) {
        const result = []
        for (let index = 0; index < outlines.length; ++index) {
            const shape = outlines[index]
            const way = ways ? ways[index] : null
            const sampled = resample(shape, 256)
            const samples = sampled.samples, n = samples.length
            if (n < 8)
                continue
            const reach = Math.max(1, Math.min(harmonics, Math.floor(n / 2) - 1))
            const terms = []
            for (let k = -reach; k <= reach; ++k) {
                let re = 0, im = 0
                for (let sampleIndex = 0; sampleIndex < n; ++sampleIndex) {
                    const angle = -2 * Math.PI * k * sampleIndex / n
                    const c = Math.cos(angle), s = Math.sin(angle)
                    re += samples[sampleIndex][0] * c - samples[sampleIndex][1] * s
                    im += samples[sampleIndex][0] * s + samples[sampleIndex][1] * c
                }
                re /= n
                im /= n
                terms.push({ k: k, re: re, im: im, amp: Math.hypot(re, im) })
            }
            // The constant term places the figure; the rest are circles, largest first.
            terms.sort((a, b) => (a.k === 0 ? -1 : b.k === 0 ? 1 : b.amp - a.amp))
            const outline = []
            for (let m = 0; m < 256; ++m) {
                let x = 0, y = 0
                for (let i = 0; i < terms.length; ++i) {
                    const angle = 2 * Math.PI * terms[i].k * m / 256
                    const c = Math.cos(angle), s = Math.sin(angle)
                    x += terms[i].re * c - terms[i].im * s
                    y += terms[i].re * s + terms[i].im * c
                }
                outline.push([x, y])
            }
            result.push({ terms: terms, outline: outline, length: sampled.length,
                          reverse: !!(way && way.reverse), spin: way && way.spin ? Number(way.spin) : 0 })
        }
        result.sort((a, b) => b.length - a.length)
        return result
    }

    // How far a spinning outline has turned, in radians: a step per completed lap,
    // taken at the start of the next one and eased to rest.
    function turned(curve) {
        if (!curve.spin || !travelling || laps < 1)
            return 0
        const part = Math.min(1, phase / Math.max(0.01, spinShare))
        return curve.spin * (laps - 1 + 1 - Math.pow(1 - part, 3)) * Math.PI / 180
    }

    // A point of a drawn curve at t in [0, 1), between its stored samples.
    function along(outline, t) {
        const n = outline.length
        const f = ((t % 1) + 1) % 1 * n
        const i = Math.floor(f) % n, j = (i + 1) % n, w = f - Math.floor(f)
        return [outline[i][0] + (outline[j][0] - outline[i][0]) * w, outline[i][1] + (outline[j][1] - outline[i][1]) * w]
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        // The outlines read from `source` (in [-1, 1]), kept so a change of
        // `harmonics` needs no second read.
        property var traced: []
        // The Canvas signal carries no URL. Only consume a completion for
        // the source still selected, with no explicit points or paths.
        property string pendingSource: ""

        function load() {
            traced = []
            pendingSource = ""
            root.failed = false
            if ((root.points || []).length > 2 || (root.paths || []).length > 0)
                return
            root.curves = []
            pendingSource = root.source.toString()
            if (pendingSource.length === 0)
                return
            if (isImageError(root.source) || isImageLoaded(root.source))
                imageStatusChanged()
            else if (!isImageLoading(root.source))
                loadImage(root.source)
        }
        function imageStatusChanged() {
            if (pendingSource === "" || pendingSource !== root.source.toString())
                return
            if (isImageError(root.source)) {
                pendingSource = ""
                root.failed = true
            } else if (isImageLoaded(root.source))
                requestPaint()
        }
        onImageLoaded: imageStatusChanged()
        // An image first laid out smaller than 16 px is read once it has grown.
        onWidthChanged: if (pendingSource !== "") requestPaint()
        onHeightChanged: if (pendingSource !== "") requestPaint()

        function read(ctx) {
            const size = Math.max(16, Math.min(root.resolution, Math.floor(Math.min(width, height))))
            // The canvas paints at the window's device pixel ratio, and getImageData
            // takes its rectangle in device pixels and returns that many (Qt 6.11): on
            // a screen scaled to 150 %, size x size of them hold only the upper-left
            // two thirds of an image drawn size px wide. So the image is drawn size
            // device pixels wide, and the grid is the same at every scale; an upscaled
            // read would only add the smoothing of the enlargement, which the light and
            // dark split takes for shapes. The grid is read at the size the data has,
            // never assumed to be size x size.
            const shown = Window.window
            const ratio = shown && shown.devicePixelRatio > 0 ? shown.devicePixelRatio : Screen.devicePixelRatio
            const drawn = size / (ratio > 0 ? ratio : 1)
            ctx.clearRect(0, 0, width, height)
            ctx.drawImage(root.source, 0, 0, drawn, drawn)
            const image = ctx.getImageData(0, 0, size, size)
            ctx.clearRect(0, 0, width, height)
            const pixels = image.data
            const w = image.width > 0 ? image.width : size
            const h = Math.floor(pixels.length / 4 / w)

            // Inside the icon: what is opaque, or for an image without transparency
            // what differs from its top-left pixel.
            const count = w * h
            let transparent = false
            for (let alphaOffset = 3; alphaOffset < pixels.length; alphaOffset += 4) {
                if (pixels[alphaOffset] < 128) { transparent = true; break }
            }
            const inside = new Array(count)
            const light = new Array(count)
            let sum = 0, members = 0, darkest = 255, lightest = 0
            for (let i = 0; i < count; ++i) {
                const o = i * 4
                inside[i] = transparent
                    ? pixels[o + 3] >= 128
                    : Math.abs(pixels[o] - pixels[0]) + Math.abs(pixels[o + 1] - pixels[1]) + Math.abs(pixels[o + 2] - pixels[2]) > 60
                light[i] = 0.2126 * pixels[o] + 0.7152 * pixels[o + 1] + 0.0722 * pixels[o + 2]
                if (inside[i]) {
                    sum += light[i]; ++members
                    darkest = Math.min(darkest, light[i]); lightest = Math.max(lightest, light[i])
                }
            }
            if (members === 0) {
                root.curves = []
                root.failed = true
                return
            }
            const mean = sum / members
            // The icon's own box, to tell a plate that fills it from the artwork.
            let left = w, right = 0, top = h, bottom = 0
            for (let pixel = 0; pixel < count; ++pixel) {
                if (!inside[pixel])
                    continue
                const x = pixel % w, y = Math.floor(pixel / w)
                left = Math.min(left, x); right = Math.max(right, x)
                top = Math.min(top, y); bottom = Math.max(bottom, y)
            }
            const boxW = right - left + 1, boxH = bottom - top + 1
            // Light and dark are told apart only in an icon that has both. In one of
            // a single colour, the smoothed edge of an image drawn on a scaled screen
            // comes back a level darker than the middle; split at the mean, it would
            // be traced as a ring around the shape instead of the shape.
            const split = root.detail && lightest - darkest >= 16
            const classes = new Array(count)
            for (let classIndex = 0; classIndex < count; ++classIndex)
                classes[classIndex] = !inside[classIndex] ? 0 : (split && light[classIndex] > mean ? 2 : 1)

            const labels = new Array(count).fill(0)
            const found = root.areas(classes, labels, w, h)
            // Specks are noise of the downscaling, not shapes.
            const least = Math.max(6, count / 900)
            const collect = withFrame => {
                const kept = []
                for (const area of found) {
                    if (area.size < least)
                        continue
                    // The border touches the outside; a backing plate spans the icon.
                    if (!withFrame && (area.outer || (area.spanX >= boxW * 0.86 && area.spanY >= boxH * 0.86)))
                        continue
                    const contour = root.trace(labels, w, h, area.label, area.start)
                    if (contour.length >= 12)
                        kept.push(contour)
                }
                return kept
            }
            let outlines = collect(root.frame || !root.detail)
            // An icon that is nothing but its frame still gets drawn.
            if (outlines.length === 0)
                outlines = collect(true)
            if (outlines.length === 0) {
                root.curves = []
                root.failed = true
                return
            }
            outlines.sort((a, b) => b.length - a.length)
            // The shapes are moved and scaled together, so they stay in register and
            // fill the item.
            traced = root.fit(outlines.slice(0, Math.max(1, root.shapes)))
            if (traced.length > 0)
                root.curves = root.analyse(traced)
        }

        onPaint: {
            const ctx = getContext("2d")
            if (pendingSource !== "" && pendingSource === root.source.toString()
                    && !(root.paths || []).length && (root.points || []).length <= 2
                    && width >= 16 && height >= 16 && isImageLoaded(root.source)) {
                pendingSource = ""
                read(ctx)
            }
            ctx.reset()
            if (!root.ready)
                return
            const reach = Math.min(width, height) / 2 - root.strokeWidth
            const cx = width / 2, cy = height / 2
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.lineWidth = root.strokeWidth
            ctx.strokeStyle = root.pathColor
            for (const pathCurve of root.curves) {
                ctx.save()
                ctx.translate(cx, cy)
                ctx.rotate(root.turned(pathCurve))
                ctx.beginPath()
                for (let pointIndex = 0; pointIndex <= pathCurve.outline.length; ++pointIndex) {
                    const p = pathCurve.outline[pointIndex % pathCurve.outline.length]
                    if (pointIndex === 0) ctx.moveTo(p[0] * reach, p[1] * reach)
                    else ctx.lineTo(p[0] * reach, p[1] * reach)
                }
                ctx.stroke()
                ctx.restore()
            }

            if (root.epicycles > 0 && root.travelling) {
                // Each circle turns at its own rate about the tip of the one before.
                const terms = root.curves[0].terms
                ctx.lineWidth = 1
                ctx.strokeStyle = root.epicycleColor
                let x = 0, y = 0
                for (let termIndex = 0; termIndex < terms.length; ++termIndex) {
                    const term = terms[termIndex]
                    const angle = 2 * Math.PI * term.k * root.phase
                    const nx = x + term.re * Math.cos(angle) - term.im * Math.sin(angle)
                    const ny = y + term.re * Math.sin(angle) + term.im * Math.cos(angle)
                    if (term.k !== 0 && termIndex <= root.epicycles) {
                        ctx.beginPath()
                        ctx.arc(cx + x * reach, cy + y * reach, term.amp * reach, 0, Math.PI * 2, false)
                        ctx.stroke()
                        ctx.beginPath()
                        ctx.moveTo(cx + x * reach, cy + y * reach)
                        ctx.lineTo(cx + nx * reach, cy + ny * reach)
                        ctx.stroke()
                    }
                    x = nx
                    y = ny
                }
            }

            ctx.fillStyle = root.color
            const longest = root.curves[0].length || 1
            for (const curve of root.curves) {
                // A shorter curve gets fewer points, so the trails are equally dense.
                const count = Math.max(8, Math.round(root.particles * Math.sqrt(curve.length / longest)))
                const way = curve.reverse ? -1 : 1
                ctx.save()
                ctx.translate(cx, cy)
                ctx.rotate(root.turned(curve))
                for (let i = count - 1; i >= 0; --i) {
                    const behind = i / Math.max(1, count - 1)
                    const fade = Math.pow(1 - behind, 0.56)
                    const p = root.along(curve.outline, way * (root.phase - behind * root.trail))
                    ctx.globalAlpha = 0.04 + fade * 0.96
                    ctx.beginPath()
                    ctx.arc(p[0] * reach, p[1] * reach, root.strokeWidth * (0.22 + 0.55 * fade), 0, Math.PI * 2, false)
                    ctx.fill()
                }
                ctx.restore()
            }
        }
    }
}
