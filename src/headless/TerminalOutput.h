// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "THeadlessSession.h"

#include <optional>

namespace TerminalOutput {

enum class ColourMode { plain, xterm256, trueColour };
using TextRuns = QList<THeadlessSession::TextRun>;

std::optional<ColourMode> colourMode(const QString& policy, bool isTerminal);
QByteArray renderText(const QString& text, const TextRuns& runs, ColourMode mode);

} // namespace TerminalOutput
