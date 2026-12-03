.pragma library

// Pure helpers of the stepped bitrate slider in SettingsView.qml, kept free of
// QML context so tests/qml can exercise them (tst_bitratenotches.qml).
// All bitrates are kbps; "table" is one of the notch tables below.

// Same notches on Android and iOS. Stock codecs stop at 2000 Mbps:
// Sunshine/Vibeshine convert a stock codec's bitrate to bps in an int, which
// overflows above ~2147 Mbps.
var stockTableKbps = [
    500, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 7000, 8000, 9000,
    10000, 12000, 15000, 18000, 20000, 25000, 30000, 40000, 50000, 60000,
    70000, 80000, 100000, 120000, 150000, 200000, 250000, 300000, 350000,
    400000, 450000, 500000, 600000, 700000, 800000, 900000, 1000000,
    1250000, 1500000, 1750000, 2000000
]

// PyroWave: 5-3000 Mbps, the same notches where the ranges overlap
var pyroWaveTableKbps = [
    5000, 6000, 7000, 8000, 9000, 10000, 12000, 15000, 18000, 20000, 25000,
    30000, 40000, 50000, 60000, 70000, 80000, 100000, 120000, 150000,
    200000, 250000, 300000, 350000, 400000, 450000, 500000, 600000, 700000,
    800000, 900000, 1000000, 1250000, 1500000, 1750000, 2000000, 2500000,
    3000000
]

// Choosing PyroWave with a hand-set bitrate raises it to at least this
var pyroWaveMinKbps = 200000

// Index of the notch nearest to kbps (ties go to the lower one)
function nearestIndex(table, kbps) {
    var best = 0
    for (var i = 1; i < table.length; i++) {
        if (Math.abs(table[i] - kbps) < Math.abs(table[best] - kbps)) {
            best = i
        }
    }
    return best
}

// PgUp/PgDn, LB/RB, LT/RT: the nearest notch at least |amount| away from the
// shown value (clamped to the table ends). -1 if that is the shown value.
function jumpIndex(table, shownKbps, amount) {
    var target = shownKbps + amount
    var index
    if (amount > 0) {
        index = table.length - 1
        for (var i = 0; i < table.length; i++) {
            if (table[i] >= target) {
                index = i
                break
            }
        }
    }
    else {
        index = 0
        for (var j = table.length - 1; j >= 0; j--) {
            if (table[j] <= target) {
                index = j
                break
            }
        }
    }
    return table[index] === shownKbps ? -1 : index
}

// One notch from the shown value: the next notch strictly above/below it, also
// when the shown value lies between two notches. -1 if there is none.
function stepIndex(table, shownKbps, up) {
    var index = up ? table.length - 1 : 0
    for (var i = 0; i < table.length; i++) {
        var k = up ? i : table.length - 1 - i
        if (up ? table[k] > shownKbps : table[k] < shownKbps) {
            index = k
            break
        }
    }
    return table[index] === shownKbps ? -1 : index
}

// Bitrate after the codec selection changed (same rule on Android and iOS):
// choosing PyroWave sets the PyroWave default for the mode while the bitrate is
// automatic and raises a hand-set bitrate to at least that default (never below
// 200 Mbps), leaving it returns to the default
// for the mode even from a hand-set value; switching between two other codecs
// only caps it at the new table's maximum. The automatic/manual state is not
// changed. Returns the new bitrate, or -1 to keep the stored one.
function bitrateAfterCodecSwitch(wasPyroWave, isPyroWave, autoAdjust, currentKbps, defaultKbps, maxKbps) {
    if (isPyroWave !== wasPyroWave) {
        if (!isPyroWave || autoAdjust) {
            return defaultKbps
        }
        return Math.max(currentKbps, defaultKbps, pyroWaveMinKbps)
    }
    if (currentKbps > maxKbps) {
        return maxKbps
    }
    return -1
}
