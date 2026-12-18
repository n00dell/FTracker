//
// Created by lee on 11/26/26.
//
// FTracker/cli/goal_cmd.cpp
// Goals (things to buy) and funds (a target you save towards).
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>
#include <cli/wizard.h>

namespace cli {

namespace {

// A pot typed as an id or a name. (A third copy of this idea: we will tidy the duplicates in one refactor.)
pesa::PotId potRef(Context& ctx, const std::string& text) {
    if (const auto id = parseInt(text)) return *id;
    for (const auto& pot : ctx.app.savings().pots()) {
        if (toLower(pot.name) == toLower(text)) return pot.id;
    }
    throw pesa::Error("No pot named '" + text + "'.");
}

int priorityOf(const std::string& text) {
    const auto number = parseInt(text);
    if (!number || *number < 1 || *number > 1000000) {
        throw pesa::Error("The priority must be a whole number from 1 up (lower comes first).");
    }
    return static_cast<int>(*number);
}

// The goal id typed, or a numbered list to pick from.
pesa::GoalId goalIdArg(Context& ctx, ArgReader& reader, const std::string& label) {
    if (const auto text = reader.next()) return parseId(*text, "goal");
    const auto goals = ctx.app.goals().list(false);
    if (goals.empty()) throw pesa::Error("There are no goals to pick from. Try: goal add");
    std::vector<std::string> options;
    for (const auto& g : goals) options.push_back(g.name + "  " + formatMoney(g.amount));
    return goals[ctx.io.askChoice(label, options)].id;
}

std::string potName(Context& ctx, const std::optional<pesa::PotId>& pot) {
    if (!pot) return "none";
    const auto found = ctx.app.savings().findPot(*pot);
    return found ? found->name : "none";
}

// "No pot" or one of the dedicated pots. Main savings is not offered: goals cannot live there.
std::optional<pesa::PotId> pickGoalPot(Context& ctx, const std::optional<pesa::PotId>& current) {
    std::vector<std::string> names{"No pot"};
    std::vector<std::optional<pesa::PotId>> ids{std::nullopt};
    std::size_t preselect = 0;
    for (const auto& p : ctx.app.savings().pots()) {
        if (p.isMain) continue;
        if (current && *current == p.id) preselect = ids.size();
        names.push_back(p.name);
        ids.emplace_back(p.id);
    }
    return ids[ctx.io.askChoice("Save it in which pot", names, preselect)];
}

std::optional<pesa::Date> askDateOrNone(Console& io, const std::string& label, const std::optional<pesa::Date>& current) {
    while (true) {
        const std::string text = io.askText(label + " (date or none)", current ? current->toString() : std::string("none"));
        if (toLower(text) == "none") return std::nullopt;
        try {
            return parseDate(text);
        } catch (const pesa::Error& e) {
            io.out() << "  " << e.what() << "\n";
        }
    }
}

int askPriority(Console& io, int current) {
    while (true) {
        const std::string text = io.askText("Priority (lower comes first)", std::to_string(current));
        try {
            return priorityOf(text);
        } catch (const pesa::Error& e) {
            io.out() << "  " << e.what() << "\n";
        }
    }
}

void askPrice(Console& io, pesa::NewGoal& goal) {
    while (true) {
        const std::string text = io.askText("Price (KES, ~ in front if it is a guess)");
        try {
            const Price price = parsePrice(text);
            goal.amount = price.amount;
            goal.isEstimate = price.estimate;
            return;
        } catch (const pesa::Error& e) {
            io.out() << "  " << e.what() << "\n";
        }
    }
}

} // namespace

int runGoal(Context& ctx, const Args& args) {
    auto& io = ctx.io;
    auto& goals = ctx.app.goals();
    const pesa::Date today = pesa::Date::today();

    Args rest = args;
    const bool savingsFlag = takeFlag(rest, "--savings");
    const bool earnedFlag  = takeFlag(rest, "--earned");
    const bool gift        = takeFlag(rest, "--gift");
    const bool noGift      = takeFlag(rest, "--nogift");
    const bool autoBuy     = takeFlag(rest, "--auto");
    const bool noAuto      = takeFlag(rest, "--noauto");
    const bool noDate      = takeFlag(rest, "--nodate");
    const bool boughtList  = takeFlag(rest, "--bought");
    const bool estimate    = takeFlag(rest, "--estimate");
    const bool exact       = takeFlag(rest, "--exact");
    const auto priceText   = takeOption(rest, "--price");
    const auto priorityText = takeOption(rest, "--priority");
    const auto dateText     = takeOption(rest, "--date");
    const auto nameText     = takeOption(rest, "--name");
    const auto amountText   = takeOption(rest, "--amount");
    const auto howText      = takeOption(rest, "--how");
    const auto potText      = takeOption(rest, "--pot");
    const bool noPot        = takeFlag(rest, "--nopot");
    const bool noExpiry     = takeFlag(rest, "--noexpiry");
    const bool keepOpen     = takeFlag(rest, "--keep-open");
    const bool yes          = takeFlag(rest, "--yes");
    const auto expiryText   = takeOption(rest, "--expiry");
    const auto fromText     = takeOption(rest, "--from");
    if (savingsFlag && earnedFlag) throw pesa::Error("Use either --savings or --earned, not both.");
    if (gift && noGift) throw pesa::Error("Use either --gift or --nogift, not both.");
    if (autoBuy && noAuto) throw pesa::Error("Use either --auto or --noauto, not both.");
    if (estimate && exact) throw pesa::Error("Use either --estimate or --exact, not both.");
    const std::string sub = rest.size() >= 2
        ? rest[1]
        : chooseSubcommand(io, "Goals", {{"Add a goal", "add"}, {"List goals", "list"}, {"Change a goal", "edit"},
                                         {"Buy a goal", "buy"}, {"Delete a goal", "delete"}, {"What is due", "due"},
                                         {"Set money aside for a goal", "fund"}, {"Goal pots: who gets what", "waterfall"}});
    ArgReader reader(rest, 2);

    if (sub == "list") {
        if (boughtList) printBoughtGoals(io, goals.list(true));
        else            printGoals(io, goals.statuses(today));
        return 0;
    }

    if (sub == "manage") {   // one place to pick a goal and then say what to do with it
        const auto id = goalIdArg(ctx, reader, "Which goal");
        const auto goal = goals.find(id);
        if (!goal) throw pesa::Error("No goal with id " + std::to_string(id) + ".");
        const std::string what = chooseSubcommand(io, goal->name, {{"Edit it", "edit"}, {"Set money aside for it", "fund"},
                                                                   {"Buy it", "buy"}, {"Delete it", "delete"}});
        const std::string idText = std::to_string(id);
        if (what == "delete" && !io.askYesNo("Delete '" + goal->name + "'?", false)) {
            io.out() << "Kept it.\n";
            return 0;
        }
        if (what != "edit") return runGoal(ctx, {"goal", what, idText});

        const std::string field = chooseSubcommand(io, "Change what", {{"Name", "--name"}, {"Price", "--amount"},
                                                   {"Priority", "--priority"}, {"Expiry date", "--expiry"}, {"Pot", "--pot"}});
        Args edit{"goal", "edit", idText};
        if (field == "--name") edit.insert(edit.end(), {field, io.askText("New name", goal->name)});
        else if (field == "--amount") edit.insert(edit.end(), {field, std::to_string(io.askAmount("New price (KES)", goal->amount))});
        else if (field == "--priority") edit.insert(edit.end(), {field, std::to_string(askPriority(io, goal->priority))});
        else if (field == "--expiry") {
            const auto date = askDateOrNone(io, "Expiry", goal->expiryDate);
            if (date) edit.insert(edit.end(), {field, date->toString()});
            else edit.push_back("--noexpiry");
        } else {
            const auto pot = pickGoalPot(ctx, goal->potId);
            if (pot) edit.insert(edit.end(), {field, std::to_string(*pot)});
            else edit.push_back("--nopot");
        }
        return runGoal(ctx, edit);
    }

    if (sub == "waterfall") {   // goal waterfall [<pot>]
        if (const auto text = reader.next()) {
            const auto pot = potRef(ctx, *text);
            ctx.focus.pot = pot;
            printWaterfalls(io, {goals.waterfall(pot, today)});
        }
        else printWaterfalls(io, goals.waterfalls(today));
        return 0;
    }

    if (sub == "fund") {   // goal fund <id> [<amount>] [--from <wallet>]
        const auto id = goalIdArg(ctx, reader, "Set money aside for which goal");
        const auto goal = goals.find(id);
        if (!goal) throw pesa::Error("No goal with id " + std::to_string(id) + ".");
        if (!goal->potId) {
            throw pesa::Error("'" + goal->name + "' has no pot. Give it one: goal edit " + std::to_string(id) + " --pot <pot>");
        }
        std::optional<pesa::Money> suggestion;   // what the goal is still short of inside its pot
        for (const auto& e : goals.waterfall(*goal->potId, today).goals) {
            if (e.goal.id == id && e.shortBy > 0) suggestion = e.shortBy;
        }
        const auto amountWord = reader.next();
        const pesa::Money amount = amountWord ? parseAmount(*amountWord) : io.askAmount("Amount to set aside (KES)", suggestion);
        std::optional<pesa::PotId> source;
        if (fromText) source = walletRef(ctx, *fromText);

        printSetAsideResult(io, ctx.app.savings().setAside(today, *goal->potId, amount, source));
        ctx.focus.goal = id;
        io.out() << "\n";
        printWaterfalls(io, {goals.waterfall(*goal->potId, today)});
        autoCoverAfterChange(ctx);
        return 0;
    }

    if (sub == "due") {
        std::vector<pesa::GoalStatus> due;
        for (auto& status : goals.statuses(today)) {
            if (status.goal.dueDate && *status.goal.dueDate <= today) due.push_back(std::move(status));
        }
        if (due.empty()) io.out() << "  Nothing is due.\n"; else printGoals(io, due);
        return 0;
    }

    if (sub == "add") {
        const auto priceWord = reader.next();
        const auto typed = reader.rest();
        const bool guided = !priceWord || !typed;

        // What the command line already said. In the wizard this is also the "sticky" context that carries over.
        pesa::NewGoal next;
        next.fundedFrom = savingsFlag ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned;
        next.donated = gift;
        next.autoBuy = autoBuy;
        next.isEstimate = estimate;
        if (priceWord) {
            const Price price = parsePrice(*priceWord);
            next.amount = price.amount;
            next.isEstimate = next.isEstimate || price.estimate;
        }
        if (typed) next.name = *typed;
        if (dateText) next.dueDate = parseDate(*dateText);
        if (expiryText) next.expiryDate = parseDate(*expiryText);
        if (potText) {
            if (earnedFlag) throw pesa::Error("A goal in a pot is paid from savings. Leave out --earned, or leave out --pot.");
            next.potId = potRef(ctx, *potText);
        }
        if (priorityText) {
            next.priority = priorityOf(*priorityText);
        } else {
            const auto open = goals.list(false);           // by priority: the last one is the lowest priority
            next.priority = open.empty() ? 10 : open.back().priority + 10;
        }

        const auto save = [&](pesa::NewGoal goal) {
            if (goal.potId) goal.fundedFrom = pesa::FundedFrom::Savings;
            const auto id = goals.add(goal);
            ctx.focus.goal = id;
            io.out() << "Added goal #" << id << " (priority " << goal.priority << (goal.isEstimate ? ", estimate" : "") << ")"
                     << (goal.potId ? ", saved in pot '" + potName(ctx, goal.potId) + "'" : std::string()) << ".\n\n";
            printGoals(io, goals.statuses(today));
        };

        if (!guided) {
            save(next);
            return 0;
        }

        const pesa::NewGoal given = next;
        repeatAdding(io, [&](bool first) {
            pesa::NewGoal goal = next;
            bool extras = false;
            std::vector<Step> steps;
            // Stage 1: only what is essential.
            if (!first || !priceWord) steps.push_back({[&] { askPrice(io, goal); }});
            if (!first || !typed) {
                steps.push_back({[&] { goal.name = io.askText("Goal name", goal.name.empty() ? std::nullopt : std::optional(goal.name)); }});
            }
            // Stage 2: one line showing the defaults. Enter saves.
            steps.push_back({[&] {
                extras = askExtras(io, "pot: " + potName(ctx, goal.potId) + ", priority: " + std::to_string(goal.priority) +
                                       ", expiry: " + (goal.expiryDate ? goal.expiryDate->toString() : std::string("none")) +
                                       ", from: " + (goal.potId || goal.fundedFrom == pesa::FundedFrom::Savings ? "savings" : "earned"));
            }});
            const auto wanted = [&] { return extras; };
            steps.push_back({[&] { goal.potId = pickGoalPot(ctx, goal.potId); }, wanted});
            steps.push_back({[&] { goal.priority = askPriority(io, goal.priority); }, wanted});
            steps.push_back({[&] { goal.expiryDate = askDateOrNone(io, "Expiry", goal.expiryDate); }, wanted});
            steps.push_back({[&] {
                goal.fundedFrom = io.askChoice("Paid from", {"Earned money", "Savings"},
                                               goal.fundedFrom == pesa::FundedFrom::Savings ? 1 : 0) == 1
                                      ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned;
            }, [&] { return extras && !goal.potId; }});   // a goal in a pot is always paid from savings
            steps.push_back({[&] { goal.donated = io.askYesNo("Is it a gift (nothing is deducted)", goal.donated); }, wanted});
            steps.push_back({[&] { goal.autoBuy = io.askYesNo("Buy it by itself on a date", goal.autoBuy); }, wanted});
            steps.push_back({[&] { goal.dueDate = io.askDate("Date to buy it", goal.dueDate); },
                             [&] { return extras && goal.autoBuy; }});
            runSteps(steps);

            save(goal);
            // Sticky: pot, savings/earned and the next priority. Everything else starts fresh.
            next = given;
            next.amount = 0;
            next.name.clear();
            next.isEstimate = estimate;
            next.potId = goal.potId;
            next.fundedFrom = goal.fundedFrom;
            next.priority = goal.priority + 10;
            autoCoverAfterChange(ctx);
        });
        return 0;
    }

    if (sub == "edit") {
        const auto id = goalIdArg(ctx, reader, "Change which goal");
        pesa::GoalEdit edit;
        bool changed = false;
        if (nameText)     { edit.name = *nameText;                  changed = true; }
        if (amountText)   { edit.amount = parseAmount(*amountText); changed = true; }
        if (priorityText) { edit.priority = priorityOf(*priorityText); changed = true; }
        if (dateText)     { edit.dueDate = parseDate(*dateText);    changed = true; }
        if (noDate)       { edit.clearDate = true;                  changed = true; }
        if (savingsFlag)  { edit.fundedFrom = pesa::FundedFrom::Savings; changed = true; }
        if (earnedFlag)   { edit.fundedFrom = pesa::FundedFrom::Earned;  changed = true; }
        if (gift)         { edit.donated = true;                    changed = true; }
        if (noGift)       { edit.donated = false;                   changed = true; }
        if (autoBuy)      { edit.autoBuy = true;                    changed = true; }
        if (noAuto)       { edit.autoBuy = false;                   changed = true; }
        if (potText)      { edit.potId = potRef(ctx, *potText);     changed = true; }
        if (noPot)        { edit.clearPot = true;                   changed = true; }
        if (expiryText)   { edit.expiryDate = parseDate(*expiryText); changed = true; }
        if (noExpiry)     { edit.clearExpiry = true;                changed = true; }
        if (!changed) throw pesa::Error("Say what to change, for example --amount 12,000 or --date 2026-12-20.");
        if (estimate)     { edit.isEstimate = true;                 changed = true; }
        if (exact)        { edit.isEstimate = false;                changed = true; }
        goals.edit(id, edit);
        io.out() << "Updated.\n\n";
        printGoals(io, goals.statuses(today));
        return 0;
    }

    if (sub == "buy") {
        const auto id = goalIdArg(ctx, reader, "Buy which goal");
        const auto goal = goals.find(id);
        if (!goal) throw pesa::Error("No goal with id " + std::to_string(id) + ".");

        std::optional<pesa::PotId> pot;
        if (potText) pot = potRef(ctx, *potText);

        pesa::BuyMethod method = goal->fundedFrom == pesa::FundedFrom::Savings ? pesa::BuyMethod::FromSavings
                                                                               : pesa::BuyMethod::FromEarned;
        if (goal->donated) {
            io.out() << "'" << goal->name << "' is a gift, so nothing is deducted.\n";
        } else if (howText) {
            const std::string how = toLower(*howText);
            if      (how == "savings") method = pesa::BuyMethod::FromSavings;
            else if (how == "move")    method = pesa::BuyMethod::MoveToEarned;
            else if (how == "earned")  method = pesa::BuyMethod::FromEarned;
            else throw pesa::Error("Use --how savings, move or earned.");
        } else {
            const auto choice = io.askChoice("How do you pay for it",
                {"Update savings (take it from savings)", "Move savings to earned, then cut from earned", "Cut from earned"},
                method == pesa::BuyMethod::FromSavings ? 0 : 2);
            method = choice == 0 ? pesa::BuyMethod::FromSavings
                   : choice == 1 ? pesa::BuyMethod::MoveToEarned : pesa::BuyMethod::FromEarned;
        }

        // The price actually paid. A gift pays nothing. An estimated goal always asks for the real
        // price, whichever way you pay; --price answers the question up front.
        std::optional<pesa::Money> price;
        if (!goal->donated) {
            if (priceText) price = parseAmount(*priceText);
            else if (goal->isEstimate) price = io.askAmount("Actual price (KES)", goal->amount);   // Enter keeps the estimate
        }
        const pesa::Money cost = price.value_or(goal->amount);

        if (!goal->donated && method != pesa::BuyMethod::FromEarned) {   // warn first; nothing is blocked
            const auto info = ctx.app.savings().findPot(goal->potId.value_or(pot.value_or(ctx.app.savings().mainPot())));
            if (info && info->kind == pesa::PotKind::Locked) {
                io.out() << "Note: '" << info->name << "' is a locked pot. Taking money out early may cost you.\n";
            }
            if (info && info->balance < cost) {
                io.out() << "Note: '" << info->name << "' only has " << formatMoney(info->balance) << ".\n";
            }
        }

        // The last open goal of a pot: the leftover goes to Main savings and the pot closes. Say so, and let the person decline.
        pesa::CloseOut closeOut = keepOpen ? pesa::CloseOut::LeaveOpen : pesa::CloseOut::Sweep;
        if (!keepOpen && !yes) {
            if (const auto closing = goals.potClosingWith(id)) {
                io.out() << "This is the last open goal in '" << closing->name << "'. Once it is bought, whatever is left in the pot "
                         << "moves to Main savings and the pot is closed (its history is kept).\n";
                if (!io.askYesNo("Close the pot and move what is left to Main savings?", true)) closeOut = pesa::CloseOut::LeaveOpen;
            }
        }
        const auto done = goals.buy(id, method, today, pot, price, closeOut);
        io.out() << "Marked '" << goal->name << "' as bought"
                 << (goal->donated ? std::string() : " for KES " + formatMoney(cost))
                 << (goal->isEstimate && !goal->donated ? " (estimated " + formatMoney(goal->amount) + ")" : std::string())
                 << ".\n";
        if (done.fee > 0) io.out() << "  The wallet's spending fee, KES " << formatMoney(done.fee) << ", was charged once to the pot.\n";
        if (done.potClosed) {
            io.out() << "  '" << done.potName << "' is complete: KES " << formatMoney(done.swept)
                     << " moved to Main savings and the pot is closed.\n";
        }
        autoCoverAfterChange(ctx);
        return 0;
    }

    if (sub == "delete") {
        const auto id = goalIdArg(ctx, reader, "Delete which goal");
        goals.remove(id);
        io.out() << "Deleted.\n";
        return 0;
    }

    printUsage(io);
    return 2;
}

int runFund(Context& ctx, const Args& args) {
    auto& io = ctx.io;
    auto& goals = ctx.app.goals();
    const pesa::Date today = pesa::Date::today();

    Args rest = args;
    const auto potText = takeOption(rest, "--pot");
    const auto dateText = takeOption(rest, "--date");
    const std::string sub = rest.size() >= 2
        ? rest[1]
        : chooseSubcommand(io, "Funds", {{"Add a fund", "add"}, {"List funds", "list"},
                                         {"Change a fund's date", "date"}, {"Delete a fund", "delete"}});
    ArgReader reader(rest, 2);

    const auto fundIdArg = [&](const std::string& label) -> pesa::FundId {
        if (const auto text = reader.next()) return parseId(*text, "fund");
        const auto funds = goals.funds();
        if (funds.empty()) throw pesa::Error("There are no funds yet. Try: fund add");
        std::vector<std::string> options;
        for (const auto& f : funds) options.push_back(f.name);
        return funds[io.askChoice(label, options)].id;
    };

    if (sub == "list") {
        printFunds(io, goals.funds(), today);
        return 0;
    }
    if (sub == "add") {
        const auto targetWord = reader.next();
        const auto typed = reader.rest();
        pesa::PotId stickyPot = potText ? potRef(ctx, *potText) : ctx.app.savings().mainPot();
        std::optional<pesa::Date> givenDate;
        if (dateText) givenDate = parseDate(*dateText);

        const auto save = [&](const std::string& name, pesa::Money target, pesa::PotId pot, std::optional<pesa::Date> date) {
            const auto id = goals.addFund(name, target, pot, date);
            ctx.focus.fund = id;
            io.out() << "Added fund #" << id << ".\n\n";
            printFunds(io, goals.funds(), today);
        };

        if (targetWord && typed) {
            save(*typed, parseAmount(*targetWord), stickyPot, givenDate);
            return 0;
        }

        repeatAdding(io, [&](bool first) {
            pesa::Money target = first && targetWord ? parseAmount(*targetWord) : 0;
            std::string name = first && typed ? *typed : std::string();
            pesa::PotId pot = stickyPot;
            std::optional<pesa::Date> date = givenDate;
            bool extras = false;
            std::vector<Step> steps;
            if (!first || !targetWord) {
                steps.push_back({[&] { target = io.askAmount("Target (KES)", target > 0 ? std::optional(target) : std::nullopt); }});
            }
            if (!first || !typed) {
                steps.push_back({[&] { name = io.askText("Fund name (e.g. Emergency fund)", name.empty() ? std::nullopt : std::optional(name)); }});
            }
            steps.push_back({[&] {
                extras = askExtras(io, "pot: " + potName(ctx, pot) + ", date: " + (date ? date->toString() : std::string("none")));
            }});
            steps.push_back({[&] {
                const auto pots = ctx.app.savings().pots();
                std::vector<std::string> names;
                std::size_t preselect = 0;
                for (std::size_t i = 0; i < pots.size(); ++i) {
                    names.push_back(pots[i].name);
                    if (pots[i].id == pot) preselect = i;
                }
                pot = pots[io.askChoice("Track which pot", names, preselect)].id;
            }, [&] { return extras; }});
            steps.push_back({[&] { date = askDateOrNone(io, "Target date", date); }, [&] { return extras; }});
            runSteps(steps);
            save(name, target, pot, date);
            stickyPot = pot;
        });
        return 0;
    }
    if (sub == "date") {   // fund date <id> <date>   or   fund date <id> none
        const auto id = fundIdArg("Change which fund");
        const auto text = reader.next();
        std::optional<pesa::Date> date;
        if (text ? toLower(*text) != "none" : false) date = parseDate(*text);
        else if (!text) date = io.askOptionalDate("New target date");
        goals.setFundDate(id, date);
        io.out() << (date ? "The target date is now " + date->toString() + "." : std::string("The date is removed.")) << "\n";
        return 0;
    }
    if (sub == "delete") {
        goals.removeFund(fundIdArg("Delete which fund"));
        io.out() << "Deleted.\n";
        return 0;
    }
    printUsage(io);
    return 2;
}

} // namespace cli