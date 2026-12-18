// FTracker/cli/category_cmd.cpp
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

namespace cli {

namespace {

// The id typed after the command, or a numbered list to pick from.
pesa::CategoryId categoryIdArg(Context& ctx, ArgReader& reader, pesa::Visibility show,
                               const std::string& label, const CategoryFilter& filter = {}) {
    if (const auto text = reader.next()) return parseId(*text, "category");
    return pickCategory(ctx, show, label, filter);
}

// Misc is built in: it can't be renamed, paused, deleted or made short-lived.
bool isEditable(const pesa::Category& c) { return !c.isSystem; }

// Asks until the answer is a valid threshold. q still leaves, < still goes back.
int askThreshold(Console& io, int def) {
    while (true) {
        const std::string text = io.askText("Warn when this much is used (%)", std::to_string(def));
        try {
            return parseThresholdPercent(text);
        } catch (const pesa::Error& e) {
            io.out() << "  " << e.what() << "\n";
        }
    }
}

std::string budgetSentence(const pesa::Category& c) {
    if (!c.budgetAmount) return "no budget";
    return "budget KES " + formatMoney(*c.budgetAmount) + " per period, warns at " +
           std::to_string(c.approachingPercent) + "%";
}

} // namespace

int runCategory(Context& ctx, const Args& args) {
    auto& categories = ctx.app.categories();
    auto& io = ctx.io;

    Args rest = args;
    const auto untilText     = takeOption(rest, "--until");
    const auto budgetText    = takeOption(rest, "--budget");
    const auto thresholdText = takeOption(rest, "--threshold");
    const std::string sub = rest.size() >= 2
        ? rest[1]
        : chooseSubcommand(io, "Categories", {{"Add a category", "add"}, {"List categories", "list"},
                                              {"Rename a category", "rename"},
                                              {"Set or change a budget", "budget"}, {"Remove a budget", "unbudget"},
                                              {"Short-lived: set an end date", "until"}, {"Keep forever", "forever"},
                                              {"Pause a category", "deactivate"},
                                              {"Resume a category", "activate"}, {"Delete a category", "delete"},
                                              {"Restore a deleted category", "restore"}});
    ArgReader reader(rest, 2);

    if (sub == "add") {
        const auto typed = reader.rest();
        std::string name = typed ? *typed : std::string();

        std::optional<pesa::Money> budget;
        std::optional<int> percent;
        if (budgetText) budget = parseAmount(*budgetText);
        if (thresholdText) percent = parseThresholdPercent(*thresholdText);
        if (percent && !budget) throw pesa::Error("--threshold needs --budget.");

        const bool guided = !typed;                    // a missing name means "ask me things"
        std::vector<Step> steps;
        if (!typed) steps.push_back({[&] { name = io.askText("Category name", name.empty() ? std::nullopt : std::optional(name)); }});
        if (guided && !budget) {
            steps.push_back({[&] { budget = io.askOptionalAmount("Budget for each pay period (KES)"); }});
        }
        if (guided && !percent) {
            // Only asked when there is a budget to warn about.
            steps.push_back({[&] { percent = askThreshold(io, pesa::kDefaultApproachingPercent); },
                             [&] { return budget.has_value(); }});
        }
        runSteps(steps);

        const auto id = categories.add(name);
        if (untilText) categories.setExpiry(id, parseDate(*untilText));
        if (budget) categories.setBudget(id, *budget, percent);

        ctx.focus.category = id;
        const auto added = categories.find(id);
        io.out() << "Added category '" << added->name << "' (#" << id << ")"
                 << (untilText ? ", in use until " + *untilText : std::string())
                 << (budget ? ", " + budgetSentence(*added) : std::string()) << ".\n";
        return 0;
    }
    if (sub == "list") {
        Args flags = rest;
        const auto show = takeVisibility(flags);
        printCategories(io, categories.list(show), categories.budgetStatuses(pesa::Date::today()));
        return 0;
    }
    if (sub == "rename") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Rename which category", isEditable);
        const auto typed = reader.rest();
        categories.rename(id, typed ? *typed : io.askText("New name"));
        io.out() << "Renamed.\n";
        return 0;
    }
    if (sub == "budget") {
        // category budget <id> <amount> [--threshold 80]   |   category budget <id> --threshold 90
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Set the budget of which category");
        const auto current = categories.find(id);
        if (!current || current->isDeleted) throw pesa::Error("No category with id " + std::to_string(id) + ".");

        const auto amountWord = reader.next();
        std::optional<pesa::Money> amount;
        std::optional<int> percent;
        if (amountWord) amount = parseAmount(*amountWord);
        if (thresholdText) percent = parseThresholdPercent(*thresholdText);

        if (!amountWord && !thresholdText) {           // nothing typed: ask, Enter keeps what is there now
            std::vector<Step> steps;
            steps.push_back({[&] {
                amount = io.askAmount("Budget for each pay period (KES)", amount ? amount : current->budgetAmount);
            }});
            steps.push_back({[&] { percent = askThreshold(io, percent.value_or(current->approachingPercent)); }});
            runSteps(steps);
        }

        if (amount) categories.setBudget(id, *amount, percent);
        else categories.setApproachingPercent(id, *percent);   // threshold only: refused if there is no budget

        io.out() << "'" << categories.find(id)->name << "': " << budgetSentence(*categories.find(id)) << ".\n";
        return 0;
    }
    if (sub == "unbudget") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Remove the budget of which category",
                                      [](const pesa::Category& c) { return c.budgetAmount.has_value(); });
        categories.clearBudget(id);
        io.out() << "Budget removed.\n";
        return 0;
    }
    if (sub == "until") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Which category ends", isEditable);
        const auto text = reader.next();
        const pesa::Date last = text ? parseDate(*text) : io.askDate("Last day it is in use");
        categories.setExpiry(id, last);
        io.out() << "It pauses itself after " << last.toString() << " (its items are hidden with it).\n";
        return 0;
    }
    if (sub == "forever") {
        categories.setExpiry(categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Which category", isEditable),
                             std::nullopt);
        io.out() << "It stays until you pause or delete it.\n";
        return 0;
    }
    if (sub == "deactivate") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Pause which category",
                                      [](const pesa::Category& c) { return c.isActive && !c.isSystem; });
        categories.setActive(id, false);
        io.out() << "Paused. Its name stays reserved and its items are hidden.\n";
        return 0;
    }
    if (sub == "activate") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Resume which category",
                                      [](const pesa::Category& c) { return !c.isActive; });
        categories.setActive(id, true);
        io.out() << "Resumed (and no longer short-lived).\n";
        return 0;
    }
    if (sub == "delete") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::IncludeInactive, "Delete which category", isEditable);
        categories.remove(id);
        io.out() << "Deleted. Its name is free again; 'category restore' undoes this.\n";
        return 0;
    }
    if (sub == "restore") {
        const auto id = categoryIdArg(ctx, reader, pesa::Visibility::DeletedOnly, "Restore which category");
        categories.restore(id);
        io.out() << "Restored.\n";
        return 0;
    }
    printUsage(io);
    return 2;
}

} // namespace cli