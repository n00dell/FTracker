// FTracker/cli/menu.cpp
// The guided menu: six groups, each with its own list. It only chooses WHICH command to run and then
// hands over to the normal command router, so no business logic lives here.
#include <cli/commands.h>

#include <cli/display.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace cli {

namespace {

// ---------------- the menu as data ----------------

// Read: prints something to look at, so we pause afterwards. Guided: asks questions and changes something.
enum class ActionKind { Read, Guided };
// The key figure printed after a guided action succeeds.
enum class Figure { None, Earned, EarnedAndSavings };
// A question asked BEFORE the command runs, whose answer is added to the command.
enum class Ask { Nothing, Day, Words };

struct Action {
    std::string label;
    Args command;                       // what runs; it is also shown as the hint
    ActionKind kind = ActionKind::Guided;
    Figure figure = Figure::None;
    Ask ask = Ask::Nothing;
    std::string askLabel;
};

struct Section {
    std::string title;
    std::string commands;               // shown next to the title at the top level
    std::vector<std::string> names;     // words that jump here: menu savings, menu rules ...
    std::vector<Action> actions;
};

const std::vector<Section>& sections() {
    using K = ActionKind;
    using F = Figure;
    // A function-local static is built once, the first time this runs, and then reused.
    static const std::vector<Section> all = {
        {"Today & entries", "day, entry", {"today", "day", "entries", "entry"}, {
            {"See today", {"day"}, K::Read},
            {"See another day", {"day"}, K::Read, F::None, Ask::Day, "Which day"},
            {"Add an entry from the catalog", {"entry", "add"}, K::Guided, F::Earned},
            {"Add a one-off", {"entry", "oneoff"}, K::Guided, F::Earned},
            {"Change an amount", {"entry", "amount"}, K::Guided, F::Earned},
            {"Change earned or savings", {"entry", "fund"}, K::Guided, F::EarnedAndSavings},
            {"Change the wallet", {"entry", "pot"}, K::Guided, F::Earned},
            {"Delete an entry", {"entry", "delete"}, K::Guided, F::Earned},
        }},
        {"Status, pay & periods", "status, paid, period, income", {"status", "pay", "paid", "periods", "period", "income"}, {
            {"Where I stand", {"status"}, K::Read},
            {"I got paid", {"paid"}, K::Guided, F::EarnedAndSavings},
            {"Undo the latest \"I got paid\"", {"paid", "--undo"}, K::Guided, F::EarnedAndSavings},
            {"My pay is late", {"delay"}, K::Guided, F::Earned},
            {"List periods", {"period", "list"}, K::Read},
            {"Move the start of this period", {"period", "move"}, K::Guided, F::EarnedAndSavings},
            {"Income this period", {"income", "list"}, K::Read},
            {"Add income", {"income", "add"}, K::Guided, F::Earned},
            {"Pay raises and expected income", {"income"}, K::Guided},
            {"Report", {"report"}, K::Read},
            {"Target calculator", {"report", "target"}, K::Read, F::None, Ask::Words,
             "What to plan: goal 3, fund 1 or an amount (add --deadline <date>)"},
        }},
        {"Savings, wallets & fees", "savings, pot", {"savings", "wallets", "wallet", "fees", "fee", "pots", "pot"}, {
            {"Savings pots", {"savings"}, K::Read},
            {"Every savings movement", {"savings", "ledger"}, K::Read},
            {"Add to savings", {"savings", "add"}, K::Guided, F::EarnedAndSavings},
            {"Move savings to earned", {"savings", "move"}, K::Guided, F::EarnedAndSavings},
            {"Pay entries from savings", {"savings", "cover"}, K::Guided, F::EarnedAndSavings,
             Ask::Words, "Entry ids to cover (see 'day' for the ids)"},
            {"New savings pot", {"savings", "newpot"}, K::Guided, F::EarnedAndSavings},
            {"Wallets, fees and savings pots", {"pot", "list"}, K::Read},
            {"Add a wallet, set a fee or the default", {"pot"}, K::Guided},
            {"Wallets: tariffs, links and transfers", {"wallet"}, K::Guided, F::Earned},
            {"Tariff presets", {"wallet", "preset", "list"}, K::Read},
            {"Set money aside", {"savings", "aside"}, K::Guided, F::EarnedAndSavings},
        }},
        {"Goals, funds & debts", "goal, fund, debt", {"goals", "goal", "funds", "fund", "debts", "debt"}, {
            {"Goals still to buy", {"goal", "list"}, K::Read},
            {"Goals you bought", {"goal", "list", "--bought"}, K::Read},
            {"Add, buy, change or delete a goal", {"goal"}, K::Guided, F::EarnedAndSavings},
            {"Goal pots: who gets what", {"goal", "waterfall"}, K::Read},
            {"Funds you save towards", {"fund", "list"}, K::Read},
            {"Add, change or delete a fund", {"fund"}, K::Guided},
            {"Debts and the net position", {"debt", "list"}, K::Read},
            {"Add a debt or record a payment", {"debt"}, K::Guided, F::EarnedAndSavings},
            {"Debt payments that are due", {"debt", "due"}, K::Guided, F::EarnedAndSavings},
        }},
        {"Catalog, rules & skips", "catalog, rule, skip, wipe", {"catalog", "rules", "rule", "skips", "skip", "wipe"}, {
            {"See the catalog", {"catalog"}, K::Read},
            {"Add a category or an item", {"catalog", "add"}, K::Guided},
            {"Change a category or an item", {"catalog", "edit"}, K::Guided},
            {"List rules", {"rule", "list"}, K::Read},
            {"Rules: add, change, end", {"rule"}, K::Guided},
            {"List skips", {"skip", "list"}, K::Read},
            {"Skips: add or remove", {"skip"}, K::Guided},
            {"Wipe untouched past days", {"wipe"}, K::Guided, F::Earned},
        }},
        {"Log & settings", "log, settings, job, restore", {"log", "settings", "job", "restore"}, {
            {"What happened (log)", {"log"}, K::Read},
            {"Problems (issues)", {"log", "issues"}, K::Read},
            {"Settings", {"settings"}, K::Read},
            {"Change a setting", {"settings"}, K::Guided, F::None,
             Ask::Words, "Setting and value (for example autocover on, or horizon week)"},
            {"Run the daily posting now", {"job"}, K::Read},
            {"Restore points", {"restore"}, K::Read},
            {"Go back to a restore point", {"restore"}, K::Guided, F::EarnedAndSavings,
             Ask::Words, "Restore point id (see the list)"},
        }},
    };
    return all;
}

// "[entry oneoff]", "[day <date>]"
std::string hintOf(const Action& action) {
    std::string text = joinFrom(action.command, 0);
    if (action.ask == Ask::Day) text += " <date>";
    else if (action.ask == Ask::Words) text += " ...";
    return "[" + text + "]";
}

// "menu savings", "menu rules", "menu 3"
const Section& requireSection(const std::string& word) {
    const std::string wanted = toLower(word);
    const auto& all = sections();
    if (const auto number = parseInt(wanted); number && *number >= 1 && *number <= static_cast<std::int64_t>(all.size())) {
        return all[static_cast<std::size_t>(*number - 1)];
    }
    for (const Section& section : all) {
        if (std::ranges::find(section.names, wanted) != section.names.end()) return section;
    }
    throw pesa::Error("No menu section called '" + word + "'. Try: today, status, savings, goals, catalog or log.");
}

// ---------------- showing the menus ----------------

void printTop(Console& io) {
    const auto& all = sections();
    std::size_t width = 0;
    for (const Section& s : all) width = std::max(width, displayWidth(s.title));

    io.out() << paintText("Main menu", Style::Bold, io.color()) << "\n";
    for (std::size_t i = 0; i < all.size(); ++i) {
        io.out() << "  " << (i + 1) << ") " << all[i].title << std::string(width - displayWidth(all[i].title), ' ')
                 << "  " << paintText("[" + all[i].commands + "]", Style::Dim, io.color()) << "\n";
    }
}

void printSection(Console& io, const Section& section) {
    std::size_t width = 0;
    for (const Action& a : section.actions) width = std::max(width, displayWidth(a.label));

    io.out() << paintText(section.title, Style::Bold, io.color()) << "\n";
    for (std::size_t i = 0; i < section.actions.size(); ++i) {
        const Action& a = section.actions[i];
        io.out() << "  " << (i + 1) << ") " << a.label << std::string(width - displayWidth(a.label), ' ') << "  "
                 << paintText(hintOf(a), Style::Dim, io.color()) << "\n";
    }
}

// ---------------- reading what the person typed ----------------

enum class MenuKey { Enter, Refresh, Back, Quit, Number, Command };

struct Input {
    MenuKey key = MenuKey::Enter;
    std::size_t number = 0;     // for MenuKey::Number
    Args words;                 // for MenuKey::Command
};

Input readInput(Console& io, const std::string& prompt) {
    Input input;
    const auto line = io.readLine(prompt);
    if (!line) {                                     // the input ended (Ctrl-D, or a script ran out)
        io.out() << "\n";
        input.key = MenuKey::Quit;
        return input;
    }
    const std::string lower = toLower(*line);
    if (lower.empty()) {
        input.key = MenuKey::Enter;
    } else if (lower == "q" || lower == "quit" || lower == "exit") {
        input.key = MenuKey::Quit;
    } else if (*line == "<") {
        input.key = MenuKey::Back;
    } else if (lower == "r") {
        input.key = MenuKey::Refresh;
    } else if (const auto number = parseInt(*line)) {
        input.key = MenuKey::Number;
        input.number = *number < 0 ? 0 : static_cast<std::size_t>(*number);
    } else {
        try {
            input.words = splitLine(*line);          // may throw for a quote that never closes
            input.key = input.words.empty() ? MenuKey::Enter : MenuKey::Command;
        } catch (const pesa::Error& e) {
            io.err() << "Error: " << e.what() << "\n";
            input.key = MenuKey::Enter;
        }
    }
    return input;
}

// ---------------- running things ----------------

// Where to go after something ran: stay in this menu, go up one level, or leave the menu.
enum class Next { Stay, Up, Leave };

// Commands that only look, so "r" can safely run them again. Anything else could add a second entry.
bool isReadOnly(const Args& words) {
    if (words.empty()) return false;
    const std::string& command = words[0];
    const std::string sub = (words.size() > 1 && !words[1].starts_with("--")) ? words[1] : std::string();

    if (command == "day" || command == "status" || command == "report" || command == "log" || command == "job" || command == "help") return true;
    if (command == "savings") return sub.empty() || sub == "show" || sub == "ledger";
    if (command == "catalog" || command == "settings") return sub.empty() || sub == "show";
    if (command == "restore") return words.size() == 1;
    if (command == "goal" && sub == "due") return true;
    if (command == "goal" || command == "fund" || command == "debt" || command == "rule" || command == "skip" ||
        command == "period" || command == "income" || command == "pot" || command == "category" || command == "item") {
        return sub == "list" || sub == "preview" || sub == "history";
    }
    return false;
}

// Runs a command the person typed. "menu" inside the menu would nest menus, so it is refused politely.
bool runTyped(Context& ctx, const Args& words) {
    if (words[0] == "menu") {
        ctx.io.out() << "You are already in the menu.\n";
        return false;
    }
    runGuarded(ctx, words);       // prints its own errors and "Cancelled."
    return true;
}

constexpr const char* kPausePrompt = "[Enter] menu \xC2\xB7 [r] refresh \xC2\xB7 [<] back \xC2\xB7 [q] leave menu (or type a command): ";

// The single line shown after a readout, instead of reprinting the menu on top of it.
Next afterReadout(Context& ctx, Args words) {
    auto& io = ctx.io;
    while (true) {
        const Input input = readInput(io, kPausePrompt);
        switch (input.key) {
            case MenuKey::Enter: return Next::Stay;
            case MenuKey::Back: return Next::Up;
            case MenuKey::Quit: return Next::Leave;
            case MenuKey::Refresh:
                if (isReadOnly(words)) runGuarded(ctx, words);
                else io.out() << "Nothing to refresh: that command changed something.\n";
                break;
            case MenuKey::Number:
                io.out() << "Press Enter for the menu, or type a command.\n";
                break;
            case MenuKey::Command:
                if (runTyped(ctx, input.words)) words = input.words;     // "r" now repeats this one
                break;
        }
    }
}

// The command to run, with the answer to the item's extra question added. Empty = the question was cancelled.
std::optional<Args> resolve(Context& ctx, const Action& action) {
    Args words = action.command;
    try {
        if (action.ask == Ask::Day) {
            words.push_back(ctx.io.askDate(action.askLabel, pesa::Date::today()).toString());
        } else if (action.ask == Ask::Words) {
            for (std::string& word : splitLine(ctx.io.askText(action.askLabel))) words.push_back(std::move(word));
        }
    } catch (const Cancelled&) {
        ctx.io.out() << "Cancelled.\n\n";
        return std::nullopt;
    } catch (const GoBack&) {
        ctx.io.out() << "Cancelled.\n\n";
        return std::nullopt;
    } catch (const pesa::Error& e) {
        ctx.io.err() << "Error: " << e.what() << "\n";
        return std::nullopt;
    }
    return words;
}

// One line with the number that matters after a change. Read from the core: nothing is worked out here.
void printFigure(Context& ctx, Figure figure) {
    if (figure == Figure::None || !ctx.app.settings().setupDone() || !ctx.app.periods().current()) return;
    auto& out = ctx.io.out();
    out << "Earned remaining: " << formatMoney(ctx.app.periods().summary(pesa::Date::today()).earnedRemaining());
    if (figure == Figure::EarnedAndSavings) out << " \xC2\xB7 Savings: " << formatMoney(ctx.app.savings().total());
    out << "\n";
}

Next runAction(Context& ctx, const Action& action) {
    const auto words = resolve(ctx, action);
    if (!words) return Next::Stay;

    const int result = runGuarded(ctx, *words);
    if (action.kind == ActionKind::Read) return afterReadout(ctx, *words);

    if (result == 0) printFigure(ctx, action.figure);
    ctx.io.out() << "\n";
    return Next::Stay;
}

Next runSection(Context& ctx, const Section& section) {
    auto& io = ctx.io;
    while (true) {
        printSection(io, section);
        const Input input = readInput(io, "Choose a number (< back, q leave, or type a command): ");

        Next next = Next::Stay;
        switch (input.key) {
            case MenuKey::Quit: return Next::Leave;
            case MenuKey::Back: return Next::Up;
            case MenuKey::Enter:
            case MenuKey::Refresh:
                break;
            case MenuKey::Number:
                if (input.number < 1 || input.number > section.actions.size()) {
                    io.out() << "Please enter a number from 1 to " << section.actions.size() << ".\n";
                } else {
                    next = runAction(ctx, section.actions[input.number - 1]);
                }
                break;
            case MenuKey::Command:
                if (runTyped(ctx, input.words)) next = afterReadout(ctx, input.words);
                break;
        }
        if (next != Next::Stay) return next;
    }
}

} // namespace

int runMenu(Context& ctx, const Args& args) {
    if (args.size() > 2) {
        printUsage(ctx.io);
        return 2;
    }
    auto& io = ctx.io;

    if (args.size() == 2) {                           // menu savings: straight to one group
        runSection(ctx, requireSection(args[1]));     // Up and Leave both just end the menu here
        return 0;
    }

    const auto& all = sections();
    while (true) {
        printTop(io);
        const Input input = readInput(io, "Choose a number (q leave, or type a command): ");
        switch (input.key) {
            case MenuKey::Quit:
            case MenuKey::Back:
                return 0;
            case MenuKey::Enter:
            case MenuKey::Refresh:
                break;
            case MenuKey::Number:
                if (input.number < 1 || input.number > all.size()) {
                    io.out() << "Please enter a number from 1 to " << all.size() << ".\n";
                } else if (runSection(ctx, all[input.number - 1]) == Next::Leave) {
                    return 0;
                }
                break;
            case MenuKey::Command:
                if (runTyped(ctx, input.words) && afterReadout(ctx, input.words) != Next::Stay) return 0;
                break;
        }
    }
}

} // namespace cli