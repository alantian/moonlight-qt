import QtQuick 2.9
import QtTest 1.2

import "../../app/gui/LaunchWarnings.js" as LaunchWarnings

// The launch warning card in StreamSegue.qml (helper in app/gui/LaunchWarnings.js):
// warnings are appended, never replaced, and an empty list keeps what is shown.
TestCase {
    name: "LaunchWarnings"

    function test_append_data() {
        return [
            { tag: "nothing", existing: "", warnings: [], expected: "" },
            { tag: "undefined list", existing: "", warnings: undefined, expected: "" },
            { tag: "one", existing: "", warnings: ["A"], expected: "A" },
            { tag: "two joined", existing: "", warnings: ["A", "B"], expected: "A\n\nB" },
            { tag: "keeps existing on empty list", existing: "A", warnings: [], expected: "A" },
            { tag: "appends to existing", existing: "A", warnings: ["B", "C"], expected: "A\n\nB\n\nC" },
            { tag: "skips empty entries", existing: "A", warnings: ["", "B"], expected: "A\n\nB" },
            { tag: "only empty entries", existing: "A", warnings: [""], expected: "A" },
        ]
    }
    function test_append(data) {
        compare(LaunchWarnings.append(data.existing, data.warnings), data.expected)
    }

    function test_unseen_data() {
        return [
            { tag: "undefined list", warnings: undefined, shown: 0, expected: [] },
            { tag: "empty list", warnings: [], shown: 0, expected: [] },
            { tag: "all new", warnings: ["A", "B"], shown: 0, expected: ["A", "B"] },
            { tag: "one late", warnings: ["A", "B"], shown: 1, expected: ["B"] },
            { tag: "nothing new", warnings: ["A", "B"], shown: 2, expected: [] },
            { tag: "shown beyond length", warnings: ["A"], shown: 3, expected: [] },
        ]
    }
    function test_unseen(data) {
        compare(LaunchWarnings.unseen(data.warnings, data.shown), data.expected)
    }
}
