// FTracker/cli/console.cpp
#include <cli/console.h>

#include <cli/text.h>

#include <cctype>
#include <cstdlib>
#include <istream>
#include <ostream>
#include <string_view>

#include <cerrno>
#include <iostream>

#if !defined(_WIN32)
#include <termios.h>
#include <unistd.h>
#endif

namespace cli {

bool stdoutSupportsColor() {
#if defined(_WIN32)
    return false;   // plain text on Windows for now
#else
    const char* noColor = std::getenv("NO_COLOR");
    const char* term = std::getenv("TERM");
    if (noColor != nullptr && *noColor != '\0') return false;
    if (term != nullptr && std::string_view(term) == "dumb") return false;
    return isatty(STDOUT_FILENO) != 0;
#endif
}

Console::Console(std::istream& in, std::ostream& out, std::ostream& err, bool color)
    : in_(in), out_(out), err_(err), color_(color) {}

std::optional<std::string> Console::readLine(const std::string& prompt) {
    out_ << prompt << std::flush;
    std::string line;
    if (!std::getline(in_, line)) return std::nullopt;

    std::size_t start = 0;
    while (start < line.size() && std::isspace(static_cast<unsigned char>(line[start]))) ++start;
    std::size_t end = line.size();
    while (end > start && std::isspace(static_cast<unsigned char>(line[end - 1]))) --end;
    return line.substr(start, end - start);
}

std::string Console::readAnswer(const std::string& prompt) {
    const auto line = readLine(prompt);
    if (!line) {                                  // the input ended (Ctrl-D, or a script ran out)
        out_ << "\n";
        throw Cancelled{};
    }
    if (toLower(*line) == "q") throw Cancelled{};   // q: leave this command
    if (*line == "<") throw GoBack{};               // <: back one question
    return *line;
}

std::string Console::askRaw(const std::string& label, const std::optional<std::string>& def) {
    std::string prompt = label;
    if (def) prompt += " [" + *def + "]";
    prompt += ": ";

    const std::string answer = readAnswer(prompt);
    if (answer.empty()) {
        if (def) return *def;          // Enter = take the default
        throw Cancelled{};             // Enter with no default = back out
    }
    return answer;
}

std::string Console::askText(const std::string& label, const std::optional<std::string>& def) {
    return askRaw(label, def);
}

pesa::Money Console::askAmount(const std::string& label, std::optional<pesa::Money> def) {
    while (true) {
        const std::string text = askRaw(label, def ? std::optional<std::string>(formatMoney(*def))
                                                   : std::nullopt);
        try {
            const pesa::Money amount = parseAmount(text);
            if (amount <= 0) throw pesa::Error("The amount must be more than 0.");
            return amount;
        } catch (const pesa::Error& e) {
            out_ << "  " << e.what() << "\n";
        }
    }
}

std::optional<pesa::Money> Console::askOptionalAmount(const std::string& label) {
    while (true) {
        const std::string text = readAnswer(label + " (Enter to skip): ");
        if (text.empty()) return std::nullopt;
        try {
            const pesa::Money amount = parseAmount(text);
            if (amount <= 0) throw pesa::Error("The amount must be more than 0.");
            return amount;
        } catch (const pesa::Error& e) {
            out_ << "  " << e.what() << "\n";
        }
    }
}

pesa::Date Console::askDate(const std::string& label, std::optional<pesa::Date> def) {
    while (true) {
        const std::string text = askRaw(label + " (today, tomorrow, 2026-11-23)",
                                        def ? std::optional<std::string>(def->toString()) : std::nullopt);
        try {
            return parseDate(text);
        } catch (const pesa::Error& e) {
            out_ << "  " << e.what() << "\n";
        }
    }
}

std::optional<pesa::Date> Console::askOptionalDate(const std::string& label) {
    while (true) {
        const std::string text = readAnswer(label + " (Enter to skip): ");
        if (text.empty()) return std::nullopt;
        try {
            return parseDate(text);
        } catch (const pesa::Error& e) {
            out_ << "  " << e.what() << "\n";
        }
    }
}

pesa::WeekdaySet Console::askDays(const std::string& label, pesa::WeekdaySet def) {
    while (true) {
        const std::string text = askRaw(label + " (mon,wed,.. / daily / weekdays / weekend / none)",
                                        daysInputText(def));
        try {
            return pesa::WeekdaySet::parse(text);
        } catch (const pesa::Error& e) {
            out_ << "  " << e.what() << "\n";
        }
    }
}

bool Console::askYesNo(const std::string& label, bool def) {
    while (true) {
        const std::string text = toLower(askRaw(label + " (y/n)", std::string(def ? "y" : "n")));
        if (text == "y" || text == "yes") return true;
        if (text == "n" || text == "no")  return false;
        out_ << "  Please answer y or n.\n";
    }
}

std::size_t Console::askChoice(const std::string& label, const std::vector<std::string>& options,
                               std::optional<std::size_t> def) {
    if (options.empty()) throw pesa::Error("There is nothing to choose from.");

    out_ << label << ":\n";
    for (std::size_t i = 0; i < options.size(); ++i) {
        out_ << "  " << (i + 1) << ") " << options[i] << "\n";
    }
    while (true) {
        const std::string text = askRaw("Choose a number (q to leave, < to go back)",
                                        def ? std::optional<std::string>(std::to_string(*def + 1))
                                            : std::nullopt);
        const auto number = parseInt(text);
        if (number && *number >= 1 && *number <= static_cast<std::int64_t>(options.size())) {
            return static_cast<std::size_t>(*number - 1);
        }
        out_ << "  Please enter a number from 1 to " << options.size() << ".\n";
    }
}

void runSteps(const std::vector<Step>& steps) {
    std::size_t i = 0;
    bool goingBack = false;
    while (i < steps.size()) {
        const Step& step = steps[i];
        if (step.when && !step.when()) {      // not asked this time: step over it, in the direction we were going
            if (goingBack) {
                if (i == 0) throw Cancelled{};
                --i;
            } else {
                ++i;
            }
            continue;
        }
        try {
            step.ask();
            goingBack = false;
            ++i;
        } catch (const GoBack&) {
            if (i == 0) throw Cancelled{};    // nothing before the first question: leave
            goingBack = true;
            --i;
        }
    }
}


// ---------------- single keys ----------------

bool Console::isTerminal() const {
#if defined(_WIN32)
    return false;
#else
    return &in_ == &std::cin && isatty(STDIN_FILENO) != 0 && isatty(STDOUT_FILENO) != 0;
#endif
}

bool Console::canEditInline() const {
    return &in_ != &std::cin || isTerminal();   // a script feeds keys through the stream; the real keyboard needs a terminal
}

#if !defined(_WIN32)
struct Console::RawInput::Saved { termios original; };
#else
struct Console::RawInput::Saved {};
#endif

Console::RawInput::RawInput(Console& console) : console_(console) {
#if !defined(_WIN32)
    if (!console_.isTerminal()) return;
    termios original{};
    if (tcgetattr(STDIN_FILENO, &original) != 0) return;
    termios raw = original;
    raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | ISIG);   // keys at once, no echo, Ctrl-C arrives as a key
    raw.c_cc[VMIN] = 0;                                             // read() gives up after 0.1 s ...
    raw.c_cc[VTIME] = 1;                                            // ... so a lone Esc can be told from an arrow key
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0) return;
    saved_ = std::make_unique<Saved>(Saved{original});
    console_.rawActive_ = true;
#endif
}

Console::RawInput::~RawInput() {
#if !defined(_WIN32)
    if (saved_) tcsetattr(STDIN_FILENO, TCSADRAIN, &saved_->original);
#endif
    console_.rawActive_ = false;
}

std::optional<int> Console::readByte(bool block) {
#if !defined(_WIN32)
    if (rawActive_) {
        while (true) {
            unsigned char c = 0;
            const ssize_t n = ::read(STDIN_FILENO, &c, 1);
            if (n == 1) return c;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return std::nullopt;     // the terminal went away
            if (!block) return std::nullopt;    // the 0.1 s passed with no key
        }
    }
#endif
    (void)block;
    const int c = in_.get();
    if (c == std::istream::traits_type::eof()) return std::nullopt;
    return c;
}

std::optional<KeyPress> Console::readEscape() {
    // A scripted stream cannot "time out", so look at the next character without taking it.
    if (!rawActive_) {
        const int next = in_.peek();
        if (next != '[' && next != 'O') return KeyPress{Key::Escape, 0};
        in_.get();
    } else {
        const auto next = readByte(false);
        if (!next || (*next != '[' && *next != 'O')) return KeyPress{Key::Escape, 0};
    }
    std::string params;
    while (true) {
        const auto b = readByte(true);
        if (!b) return std::nullopt;
        const char c = static_cast<char>(*b);
        if (c >= 0x40 && c <= 0x7E) {                       // the final byte of the sequence
            switch (c) {
                case 'A': return KeyPress{Key::Up, 0};
                case 'B': return KeyPress{Key::Down, 0};
                case 'C': return KeyPress{Key::Right, 0};
                case 'D': return KeyPress{Key::Left, 0};
                case '~': if (params == "3") return KeyPress{Key::Delete, 0}; break;
                default: break;
            }
            return KeyPress{Key::Escape, 0};                // Home, End, F-keys ...: not used
        }
        params += c;
    }
}

std::optional<KeyPress> Console::readKey() {
    const auto b = readByte(true);
    if (!b) return std::nullopt;
    switch (*b) {
        case '\r': case '\n': return KeyPress{Key::Enter, 0};
        case 127: case 8:     return KeyPress{Key::Backspace, 0};
        case '\t':            return KeyPress{Key::Tab, 0};
        case 3: case 4:       return KeyPress{Key::Interrupt, 0};     // Ctrl-C, Ctrl-D
        case 27:              return readEscape();
        default:              return KeyPress{Key::Char, static_cast<char>(*b)};
    }
}

} // namespace cli