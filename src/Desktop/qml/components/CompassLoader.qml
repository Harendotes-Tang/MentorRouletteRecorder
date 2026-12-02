import QtQuick
import MentorRecorder 1.0

// The application's own loader, for a wait that lasts seconds and fills its area
// (a first fetch, a library being read): the compass of the application icon
// drawn as four strokes (motion/MotionIconLoader). The three rings are one line
// each, running in alternate directions; the four-pointed star is one line and
// takes a quarter turn each time it has been drawn once. A line of text or a
// button uses BusyMark instead.
MotionIconLoader {
    id: root

    function ring(radius) {
        const points = []
        for (let i = 0; i < 72; ++i)
            points.push([Math.cos(i / 72 * Math.PI * 2) * radius, Math.sin(i / 72 * Math.PI * 2) * radius])
        return points
    }

    implicitWidth: 56
    implicitHeight: 56
    animated: Theme.motion
    color: Theme.eorzea ? Theme.gold2 : Theme.accent
    harmonics: 60
    period: 2600
    strokeWidth: Math.max(1.4, Math.min(width, height) / 30)
    // The icon's proportions: outer ring, inner ring, hub; the star's long points
    // stand upright, its short ones lie level.
    paths: [
        { points: ring(1.0), reverse: false },
        { points: ring(0.76), reverse: true },
        { points: ring(0.17), reverse: false },
        { points: [[0, -0.86], [0.11, -0.11], [0.62, 0], [0.11, 0.11], [0, 0.86], [-0.11, 0.11], [-0.62, 0], [-0.11, -0.11]], spin: 90 }
    ]
}
