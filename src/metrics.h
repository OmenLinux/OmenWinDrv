// SPDX-License-Identifier: GPL-3.0-only
// `omenrgb metrics`: process, CPU, GPU and network figures for the GUI. Runs as
// the user, needs no service. Prints one JSON line per line read from stdin.
#pragma once

namespace omen {
int runMetrics();
}
