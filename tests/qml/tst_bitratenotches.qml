import QtQuick 2.9
import QtTest 1.2

import "../../app/gui/BitrateNotches.js" as BitrateNotches

// The stepped bitrate slider in SettingsView.qml (helpers in app/gui/BitrateNotches.js).
// The notch tables and rules are shared with Android and iOS.
TestCase {
    name: "BitrateNotches"

    readonly property var stock: BitrateNotches.stockTableKbps
    readonly property var pyro: BitrateNotches.pyroWaveTableKbps

    function indexOf(table, kbps) {
        var i = table.indexOf(kbps)
        verify(i >= 0, kbps + " kbps is a notch")
        return i
    }

    // Tables

    function test_tables_ascending_data() {
        return [ { tag: "stock", table: stock }, { tag: "pyrowave", table: pyro } ]
    }
    function test_tables_ascending(data) {
        for (var i = 1; i < data.table.length; i++) {
            verify(data.table[i] > data.table[i - 1], "notch " + i + " (" + data.table[i] + ") above " + data.table[i - 1])
        }
    }

    function test_table_ranges() {
        compare(stock.length, 43)
        compare(stock[0], 500)
        // Hosts convert a stock codec's bitrate to bps in an int (overflows above ~2147 Mbps)
        compare(stock[stock.length - 1], 2000000)
        compare(pyro.length, 38)
        compare(pyro[0], 5000)
        compare(pyro[pyro.length - 1], 3000000)
        compare(BitrateNotches.pyroWaveMinKbps, 200000)
        verify(pyro.indexOf(BitrateNotches.pyroWaveMinKbps) >= 0)
    }

    // Where the ranges overlap, both tables have the same notches
    function test_tables_overlap_identically() {
        var lo = pyro[0], hi = stock[stock.length - 1]
        var a = stock.filter(function(k) { return k >= lo && k <= hi })
        var b = pyro.filter(function(k) { return k >= lo && k <= hi })
        compare(a, b)
    }

    // nearestIndex: ties go to the lower notch

    function test_nearestIndex_data() {
        return [
            { tag: "exact 20 Mbps", table: stock, kbps: 20000, expected: 20000 },
            { tag: "22 Mbps -> 20 (notch 16)", table: stock, kbps: 22000, expected: 20000 },
            { tag: "23 Mbps -> 25", table: stock, kbps: 23000, expected: 25000 },
            { tag: "tie 2.25 Mbps -> lower", table: stock, kbps: 2250, expected: 2000 },
            { tag: "tie 22.5 Mbps -> lower", table: stock, kbps: 22500, expected: 20000 },
            { tag: "below the table", table: stock, kbps: 1, expected: 500 },
            { tag: "zero", table: stock, kbps: 0, expected: 500 },
            { tag: "above the table", table: stock, kbps: 5000000, expected: 2000000 },
            { tag: "pyrowave below", table: pyro, kbps: 500, expected: 5000 },
            { tag: "pyrowave default floor", table: pyro, kbps: 200000, expected: 200000 },
            { tag: "pyrowave 2.2 Gbps", table: pyro, kbps: 2200000, expected: 2000000 },
            { tag: "pyrowave above", table: pyro, kbps: 9000000, expected: 3000000 }
        ]
    }
    function test_nearestIndex(data) {
        compare(BitrateNotches.nearestIndex(data.table, data.kbps), indexOf(data.table, data.expected))
    }
    function test_nearestIndex_selftest_vector() {
        // Same vector as the app's QML self-test (off-notch bitrate kept)
        compare(BitrateNotches.nearestIndex(stock, 22000), 16)
    }

    // jumpIndex: PgUp/PgDn, LB/RB (10 Mbps), Ctrl/Command+PgUp/PgDn, LT/RT (100 Mbps):
    // the nearest notch at least that far from the shown value; -1 = nothing to do

    function test_jumpIndex_data() {
        return [
            { tag: "+10 from 20", table: stock, shown: 20000, amount: 10000, expected: 30000 },
            { tag: "+10 from off-notch 22", table: stock, shown: 22000, amount: 10000, expected: 40000 },
            { tag: "-10 from 20", table: stock, shown: 20000, amount: -10000, expected: 10000 },
            { tag: "-10 from 15", table: stock, shown: 15000, amount: -10000, expected: 5000 },
            { tag: "-10 from 8 clamps to lowest", table: stock, shown: 8000, amount: -10000, expected: 500 },
            { tag: "+100 from 20", table: stock, shown: 20000, amount: 100000, expected: 120000 },
            { tag: "-100 from 500", table: stock, shown: 500000, amount: -100000, expected: 400000 },
            { tag: "+10 near the top clamps", table: stock, shown: 1995000, amount: 10000, expected: 2000000 },
            { tag: "-10 from above the table", table: stock, shown: 2500000, amount: -10000, expected: 2000000 },
            { tag: "+100 pyrowave from 200", table: pyro, shown: 200000, amount: 100000, expected: 300000 },
            { tag: "+100 pyrowave to the top", table: pyro, shown: 2950000, amount: 100000, expected: 3000000 },
            { tag: "-10 pyrowave from 12", table: pyro, shown: 12000, amount: -10000, expected: 5000 }
        ]
    }
    function test_jumpIndex(data) {
        compare(BitrateNotches.jumpIndex(data.table, data.shown, data.amount), indexOf(data.table, data.expected))
    }
    function test_jumpIndex_noop_data() {
        return [
            { tag: "+10 at the top", table: stock, shown: 2000000, amount: 10000 },
            { tag: "+100 at the top", table: stock, shown: 2000000, amount: 100000 },
            { tag: "-10 at the bottom", table: stock, shown: 500, amount: -10000 },
            { tag: "pyrowave +10 at the top", table: pyro, shown: 3000000, amount: 10000 },
            { tag: "pyrowave -100 at the bottom", table: pyro, shown: 5000, amount: -100000 }
        ]
    }
    function test_jumpIndex_noop(data) {
        compare(BitrateNotches.jumpIndex(data.table, data.shown, data.amount), -1)
    }

    // stepIndex: Left/Right, the next notch strictly above/below the shown value

    function test_stepIndex_data() {
        return [
            { tag: "up from 20", table: stock, shown: 20000, up: true, expected: 25000 },
            { tag: "down from 20", table: stock, shown: 20000, up: false, expected: 18000 },
            { tag: "up from off-notch 22", table: stock, shown: 22000, up: true, expected: 25000 },
            { tag: "down from off-notch 22", table: stock, shown: 22000, up: false, expected: 20000 },
            { tag: "up from below the table", table: stock, shown: 100, up: true, expected: 500 },
            // (no notch below: the lowest one, which differs from the shown value)
            { tag: "down from below the table", table: stock, shown: 100, up: false, expected: 500 },
            { tag: "down from above the table", table: stock, shown: 2500000, up: false, expected: 2000000 },
            { tag: "pyrowave up from 2000", table: pyro, shown: 2000000, up: true, expected: 2500000 },
            { tag: "pyrowave up from 5000", table: pyro, shown: 5000, up: true, expected: 6000 }
        ]
    }
    function test_stepIndex(data) {
        compare(BitrateNotches.stepIndex(data.table, data.shown, data.up), indexOf(data.table, data.expected))
    }
    function test_stepIndex_noop_data() {
        return [
            { tag: "up at the top", table: stock, shown: 2000000, up: true },
            { tag: "down at the bottom", table: stock, shown: 500, up: false },
            { tag: "pyrowave up at the top", table: pyro, shown: 3000000, up: true },
            { tag: "pyrowave down at the bottom", table: pyro, shown: 5000, up: false }
        ]
    }
    function test_stepIndex_noop(data) {
        compare(BitrateNotches.stepIndex(data.table, data.shown, data.up), -1)
    }

    // Walking the whole table one step at a time visits every notch once
    function test_step_walk() {
        var shown = stock[0], visited = 1, i
        while ((i = BitrateNotches.stepIndex(stock, shown, true)) >= 0) {
            verify(stock[i] > shown)
            shown = stock[i]
            visited++
        }
        compare(visited, stock.length)
        compare(shown, 2000000)
    }

    // bitrateAfterCodecSwitch (same rule on Android and iOS): -1 = keep the stored bitrate

    function test_codecSwitch_data() {
        var stockMax = 2000000, pyroMax = 3000000
        return [
            { tag: "to PyroWave, automatic: default", was: false, is: true, auto: true,
              current: 20000, def: 350000, max: pyroMax, expected: 350000 },
            { tag: "to PyroWave, automatic: default as given (its floor is in C++)", was: false, is: true, auto: true,
              current: 20000, def: 200000, max: pyroMax, expected: 200000 },
            { tag: "to PyroWave, manual low: raised to the PyroWave default", was: false, is: true, auto: false,
              current: 50000, def: 350000, max: pyroMax, expected: 350000 },
            { tag: "to PyroWave, manual between 200 Mbps and the default: raised to the default", was: false, is: true, auto: false,
              current: 250000, def: 350000, max: pyroMax, expected: 350000 },
            { tag: "to PyroWave, manual low, default below 200 Mbps: raised to 200 Mbps", was: false, is: true, auto: false,
              current: 50000, def: 150000, max: pyroMax, expected: 200000 },
            { tag: "to PyroWave, manual high: kept", was: false, is: true, auto: false,
              current: 800000, def: 350000, max: pyroMax, expected: 800000 },
            { tag: "from PyroWave, manual: default for the mode", was: true, is: false, auto: false,
              current: 800000, def: 20000, max: stockMax, expected: 20000 },
            { tag: "from PyroWave, automatic: default", was: true, is: false, auto: true,
              current: 350000, def: 20000, max: stockMax, expected: 20000 },
            { tag: "stock to stock, in range: kept", was: false, is: false, auto: false,
              current: 80000, def: 20000, max: stockMax, expected: -1 },
            { tag: "stock to stock, above max: capped", was: false, is: false, auto: false,
              current: 2500000, def: 20000, max: stockMax, expected: 2000000 },
            { tag: "stock to stock, at max: kept", was: false, is: false, auto: true,
              current: 2000000, def: 20000, max: stockMax, expected: -1 },
            { tag: "PyroWave reselected: kept", was: true, is: true, auto: false,
              current: 50000, def: 350000, max: pyroMax, expected: -1 }
        ]
    }
    function test_codecSwitch(data) {
        compare(BitrateNotches.bitrateAfterCodecSwitch(data.was, data.is, data.auto, data.current, data.def, data.max),
                data.expected)
    }
}
