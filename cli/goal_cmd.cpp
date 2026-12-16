//
// Created by lee on 11/26/26.
//
// FTracker/cli/goal_cmd.cpp
// Goals (things to buy) and funds (a target you save towards).
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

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

    if (sub == "waterfall") {   // goal waterfall [<pot>]
        if (const auto text = reader.next()) printWaterfalls(io, {goals.waterfall(potRef(ctx, *text), today)});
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
        const pesa::Money price = priceWord ? parseAmount(*priceWord) : io.askAmount("Price (KES)");
        const std::string name = typed ? *typed : io.askText("Goal name");

        int priority = 0;
        if (priorityText) {
            priority = priorityOf(*priorityText);
        } else {
            const auto open = goals.list(false);           // by priority: the last one is the lowest priority
            priority = open.empty() ? 10 : open.back().priority + 10;
        }

        pesa::NewGoal goal{.name = name, .amount = price, .priority = priority,
                   .fundedFrom = savingsFlag ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned,
                   .donated = gift, .autoBuy = autoBuy, .isEstimate = estimate};
        if (dateText) goal.dueDate = parseDate(*dateText);
        if (expiryText) goal.expiryDate = parseDate(*expiryText);
        if (potText) {
            if (earnedFlag) throw pesa::Error("A goal in a pot is paid from savings. Leave out --earned, or leave out --pot.");
            goal.potId = potRef(ctx, *potText);
        }

        const auto id = goals.add(goal);
        io.out() << "Added goal #" << id << " (priority " << priority << ")"
                 << (potText ? ", saved in pot '" + *potText + "'" : std::string()) << ".\n\n";
        printGoals(io, goals.statuses(today));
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
        const pesa::Money target = targetWord ? parseAmount(*targetWord) : io.askAmount("Target (KES)");
        const std::string name = typed ? *typed : io.askText("Fund name (e.g. Emergency fund)");
        const pesa::PotId pot = potText ? potRef(ctx, *potText) : ctx.app.savings().mainPot();
        std::optional<pesa::Date> date;
        if (dateText) date = parseDate(*dateText);
        const auto id = goals.addFund(name, target, pot, date);
        io.out() << "Added fund #" << id << ".\n\n";
        printFunds(io, goals.funds(), today);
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