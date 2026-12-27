// SPDX-License-Identifier: GPL-2.0-or-later
#include "TerminalOutput.h"

#include <QByteArrayList>
#include <QColor>

#include <algorithm>
#include <array>
#include <utility>

namespace {

// The nearest of xterm's 256 colours past the first 16, which terminal themes change
int xterm256Colour(const QColor& colour)
{
    static constexpr std::array<int, 6> levels{0, 95, 135, 175, 215, 255};
    const auto level = [](const int value) {
        return value < 48 ? 0 : (value < 115 ? 1 : (value - 35) / 40);
    };
    const auto distance = [&colour](const int red, const int green, const int blue) {
        return (colour.red() - red) * (colour.red() - red) + (colour.green() - green) * (colour.green() - green) + (colour.blue() - blue) * (colour.blue() - blue);
    };
    const int red = level(colour.red());
    const int green = level(colour.green());
    const int blue = level(colour.blue());
    const int grey = std::clamp(((colour.red() + colour.green() + colour.blue()) / 3 - 3) / 10, 0, 23);
    const int greyValue = 8 + 10 * grey;
    if (distance(greyValue, greyValue, greyValue) < distance(levels[red], levels[green], levels[blue])) {
        return 232 + grey;
    }
    return 16 + 36 * red + 6 * green + blue;
}

QByteArray sgrCodes(const THeadlessSession::TextRun& run, const TerminalOutput::ColourMode mode)
{
    using Style = THeadlessSession::TextStyle;
    static constexpr std::array<std::pair<Style, const char*>, 9> styleCodes{{{Style::Bold, "1"},
                                                                              {Style::Italic, "3"},
                                                                              {Style::Underline, "4"},
                                                                              {Style::Blink, "5"},
                                                                              {Style::FastBlink, "6"},
                                                                              {Style::Reverse, "7"},
                                                                              {Style::Concealed, "8"},
                                                                              {Style::StrikeOut, "9"},
                                                                              {Style::Overline, "53"}}};
    QByteArrayList codes;
    for (const auto& [style, code] : styleCodes) {
        if (run.styles.testFlag(style)) {
            codes << code;
        }
    }
    const auto colourCode = [mode](const QByteArray& layer, const QColor& colour) {
        if (mode == TerminalOutput::ColourMode::trueColour) {
            return layer + ";2;" + QByteArray::number(colour.red()) + ';' + QByteArray::number(colour.green()) + ';' + QByteArray::number(colour.blue());
        }
        return layer + ";5;" + QByteArray::number(xterm256Colour(colour));
    };
    // The profile's own colours are left to the terminal's theme
    if (!run.defaultForeground) {
        codes << colourCode("38", run.foreground);
    }
    if (!run.defaultBackground) {
        codes << colourCode("48", run.background);
    }
    return codes.join(';');
}

} // namespace

namespace TerminalOutput {

std::optional<ColourMode> colourMode(const QString& policy, const bool isTerminal)
{
#if defined(Q_OS_WINDOWS)
    // Windows consoles may print the codes literally unless explicitly enabled.
    constexpr bool autoSupported = false;
#else
    constexpr bool autoSupported = true;
#endif
    if (policy == QLatin1String("never") || (policy == QLatin1String("auto") && (!autoSupported || !isTerminal || !qEnvironmentVariableIsEmpty("NO_COLOR") || qgetenv("TERM") == "dumb"))) {
        return ColourMode::plain;
    }
    if (policy != QLatin1String("auto") && policy != QLatin1String("always")) {
        return std::nullopt;
    }
    const QByteArray colourTerm = qgetenv("COLORTERM").toLower();
    return (colourTerm == "truecolor" || colourTerm == "24bit") ? ColourMode::trueColour : ColourMode::xterm256;
}

// Each run starts from no style, so a terminal that missed a code is put right by the next
QByteArray renderText(const QString& text, const TextRuns& runs, const ColourMode mode)
{
    if (mode == ColourMode::plain) {
        return text.toUtf8();
    }
    QByteArray line;
    bool styled = false;
    qsizetype end = 0;
    for (const auto& run : runs) {
        const QByteArray codes = sgrCodes(run, mode);
        if (!codes.isEmpty()) {
            line += "\x1b[0;" + codes + 'm';
        } else if (styled) {
            line += "\x1b[0m";
        }
        styled = !codes.isEmpty();
        line += text.mid(run.start, run.length).toUtf8();
        end = run.start + run.length;
    }
    if (styled) {
        line += "\x1b[0m";
    }
    return line + text.mid(end).toUtf8();
}

} // namespace TerminalOutput
