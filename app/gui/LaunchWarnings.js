.pragma library

// Pure helper of the launch warning card in StreamSegue.qml, kept free of QML
// context so tests/qml can exercise it (tst_launchwarnings.qml).
//
// Warnings stay on the card until the connection succeeds (connectionStarted)
// or the attempt ends (the segue is popped); they are not cleared when the
// connection attempt begins. Later warnings are appended below the ones
// already shown instead of replacing them.

var separator = "\n\n"

// existing: text already on the card ("" if none); warnings: array of strings.
// Returns the new card text. Empty warnings are ignored.
function append(existing, warnings) {
    var added = []
    for (var i = 0; warnings && i < warnings.length; i++) {
        if (warnings[i]) {
            added.push(warnings[i])
        }
    }
    if (added.length === 0) {
        return existing || ""
    }
    var text = added.join(separator)
    return existing ? existing + separator + text : text
}

// warnings: the session's whole (append-only) list; shown: how many of them are
// already on the card. Returns the ones not shown yet.
function unseen(warnings, shown) {
    if (!warnings || warnings.length <= shown) {
        return []
    }
    var result = []
    for (var i = Math.max(shown, 0); i < warnings.length; i++) {
        result.push(warnings[i])
    }
    return result
}
