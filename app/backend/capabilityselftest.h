#pragma once

// Part of the MOONLIGHT_QML_SELFTEST=1 build check: runs the shared host-capability
// vectors (moonlight-common-c tests/vectors/capability, embedded as
// qrc:/capability-vectors) through NvComputer / NvApp and compares the gating
// decisions with the vectors' .expect files. Prints PASS/FAIL lines to stdout and
// returns a process exit code (0 = all passed). Never contacts the network.
namespace CapabilitySelfTest {
int run();
}
