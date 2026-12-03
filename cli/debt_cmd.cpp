//
// Created by lee on 12/3/26.
//
// FTracker/cli/debt_cmd.cpp
// Debts: money people owe you, and money you owe.
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

namespace cli {

namespace {

// A pot typed as an id or a name; "earned" means no pot at all.
// (Yet another copy of this idea: it belongs in one shared place, in the refactor we planned.)
pesa::PotId potRef(Context& ctx, const std::string& text) {
    if (toLower(text) == "earned") return pesa::kEarnedPot;
    if (const auto id = parseInt(text)) return *id;
    for (const auto& pot : ctx.app.savings().pots()) {
        if (toLower(pot.name) == toLower(text)) return pot.id;
    }
    throw pesa::Error("No pot named '" + text + "'.");
}

std::optional<pesa::Frequency> frequencyOf(const std::string& text) {
    const std::string t = toLower(text);
    if (t == "once" || t == "oneoff" || t == "one-off" || t == "none") return pesa::Frequency::OneOff;
    if (t == "monthly")                                               return pesa::Frequency::Monthly;
    if (t == "3months" || t == "quarterly")                           return pesa::Frequency::Quarterly;
    if (t == "yearly")                                                return pesa::Frequency::Yearly;
    return std::nullopt;
}

std::optional<pesa::DebtDirection> directionOf(const std::string& text) {
    const std::string t = toLower(text);
    if (t == "owed" || t == "owed_to_you")  return pesa::DebtDirection::OwedToYou;
    if (t == "owe"  || t == "you_owe")      return pesa::DebtDirection::YouOwe;
    return std::nullopt;
}

// The debt id typed, or a numbered list of the active ones to pick from.
pesa::DebtId debtIdArg(Context& ctx, ArgReader& reader, const std::string& label,
                       std::optional<pesa::DebtDirection> only = std::nullopt) {
    if (const auto text = reader.next()) return parseId(*text, "debt");
    std::vector<pesa::Debt> debts;
    for (auto& d : ctx.app.debts().list(pesa::DebtFilter::Active)) {
        if (!only || d.direction == *only) debts.push_back(std::move(d));
    }
    if (debts.empty()) throw pesa::Error("There are no debts to pick from. Try: debt add");
    std::vector<std::string> options;
    for (const auto& d : debts) {
        options.push_back(d.who + "  " + formatMoney(d.balanceLeft()) + " left  (" +
                          (d.direction == pesa::DebtDirection::OwedToYou ? "owed to you" : "you owe") + ")");
    }
    return debts[ctx.io.askChoice(label, options)].id;
}

// "KES 3,000 into Main savings. KES 7,000 still owed."
void tellPaid(Console& io, const pesa::DebtPaid& r, bool received) {
    io.out() << (received ? r.who + " paid back KES " + formatMoney(r.amount) + ", into " + r.potName + "."
                          : "Paid " + r.who + " KES " + formatMoney(r.amount) + ", from " + r.potName + ".") << "\n";
    if (r.settled) io.out() << "  Settled. It stays in 'debt list --settled' as history.\n";
    else {
        io.out() << "  KES " << formatMoney(r.balanceLeft) << (received ? " still owed to you." : " still to pay.") << "\n";
        if (r.nextDue) io.out() << "  Next payment expected around " << r.nextDue->toString() << ".\n";
    }
}

} // namespace

// The questions Pesa asks on launch for debt payments that have come due: did it happen, skip, not yet, remove.
// In a script it only reminds you, because a script must never stop and ask.
void answerDueDebts(Context& ctx, bool interactive) {
    auto& io = ctx.io;
    auto& debts = ctx.app.debts();
    const pesa::Date today = pesa::Date::today();

    for (const pesa::Debt& debt : debts.due(today)) {
        const bool owedToYou = debt.direction == pesa::DebtDirection::OwedToYou;
        const std::string what = debt.who + " (" + (owedToYou ? "owes you" : "you owe") + " KES " +
                                 formatMoney(debt.balanceLeft()) +
                                 (debt.usualPayment ? ", usually " + formatMoney(*debt.usualPayment) : std::string()) +
                                 ", expected " + debt.nextDue->toString() + ")";
        if (!interactive) {
            io.err() << "A debt payment is due: " << what << ". 'debt due' to answer.\n";
            continue;
        }
        try {
            std::vector<std::pair<std::string, std::string>> options{
                {owedToYou ? "Yes, it arrived" : "Yes, I paid", "yes"}};
            if (debt.frequency != pesa::Frequency::OneOff) options.push_back({"Skipped this time", "skip"});
            options.push_back({"Not yet (ask again tomorrow)", "later"});
            options.push_back({"Remove it", "remove"});

            const std::string answer = chooseSubcommand(io, "Payment due? " + what, options);
            if (answer == "yes") {
                const pesa::Money left = debt.balanceLeft();
                const pesa::Money suggestion = std::min(debt.usualPayment.value_or(left), left);
                const pesa::Money amount = io.askAmount(owedToYou ? "Amount that arrived (KES)" : "Amount you paid (KES)",
                                                        suggestion);
                tellPaid(io, owedToYou ? debts.received(debt.id, amount, std::nullopt, today)
                                       : debts.pay(debt.id, amount, std::nullopt, today), owedToYou);
            } else if (answer == "skip") {
                io.out() << "Skipped. Next expected around " << debts.skip(debt.id, today).toString() << ".\n";
            } else if (answer == "later") {
                debts.notYet(debt.id, today);
                io.out() << "OK, I will ask again tomorrow.\n";
            } else {
                debts.remove(debt.id);
                io.out() << "Removed " << debt.who << ".\n";
            }
        } catch (const Cancelled&) {
            io.out() << "Left for now. It will ask again next time.\n";
            return;
        } catch (const GoBack&) {
            io.out() << "Left for now. It will ask again next time.\n";
            return;
        }
    }
}

int runDebt(Context& ctx, const Args& args) {
    auto& io = ctx.io;
    auto& debts = ctx.app.debts();
    const pesa::Date today = pesa::Date::today();

    // Options can be typed anywhere; pull them out first so the rest is just words.
    Args rest = args;
    const bool lentNow     = takeFlag(rest, "--lent-now");
    const bool receivedNow = takeFlag(rest, "--received-now");
    const bool settledOnly = takeFlag(rest, "--settled");
    const bool all         = takeFlag(rest, "--all");
    const auto usualText   = takeOption(rest, "--usual");
    const auto oftenText   = takeOption(rest, "--often");
    const auto nextText    = takeOption(rest, "--next");
    const auto potText     = takeOption(rest, "--pot");
    const auto routeText   = takeOption(rest, "--route");

    const std::string sub = rest.size() >= 2
        ? rest[1]
        : chooseSubcommand(io, "Debts", {{"Add a debt", "add"}, {"List debts", "list"},
                                         {"Someone paid me back", "got"}, {"I paid a debt", "pay"},
                                         {"Joe paid me and I passed it on", "passthrough"},
                                         {"What is due", "due"}, {"Skip this payment", "skip"},
                                         {"Not yet", "later"}, {"Payment history", "history"},
                                         {"Delete a debt", "delete"}});
    ArgReader reader(rest, 2);

    const auto optionalPot = [&]() -> std::optional<pesa::PotId> {
        if (potText) return potRef(ctx, *potText);
        return std::nullopt;
    };

    if (sub == "list") {
        if (settledOnly && all) throw pesa::Error("Use either --settled or --all, not both.");
        printDebts(io, debts.list(all ? pesa::DebtFilter::All : settledOnly ? pesa::DebtFilter::Settled
                                                                            : pesa::DebtFilter::Active));
        if (!settledOnly) printDebtPosition(io, debts.position());
        return 0;
    }

    if (sub == "add") {
        if (lentNow && receivedNow) throw pesa::Error("Use either --lent-now or --received-now, not both.");

        const auto directionWord = reader.next();
        const auto totalWord = reader.next();
        const auto typed = reader.rest();

        std::optional<pesa::DebtDirection> direction;
        if (directionWord) {
            direction = directionOf(*directionWord);
            if (!direction) throw pesa::Error("Say 'owed' (money owed to you) or 'owe' (money you owe).");
        }
        pesa::NewDebt debt;
        debt.total = totalWord ? parseAmount(*totalWord) : 0;
        if (typed) debt.who = *typed;
        if (usualText) debt.usualPayment = parseAmount(*usualText);
        if (nextText) debt.nextDue = parseDate(*nextText);
        if (potText) debt.defaultPot = potRef(ctx, *potText);

        std::optional<pesa::Frequency> frequency;
        if (oftenText) {
            frequency = frequencyOf(*oftenText);
            if (!frequency) throw pesa::Error("Use --often once, monthly, 3months or yearly.");
        }
        const bool guided = !directionWord || !totalWord || !typed;

        std::vector<Step> steps;
        if (!direction) {
            steps.push_back({[&] {
                direction = io.askChoice("Which kind of debt", {"Someone owes me", "I owe someone"},
                                         direction == pesa::DebtDirection::YouOwe ? 1 : 0) == 0
                                ? pesa::DebtDirection::OwedToYou : pesa::DebtDirection::YouOwe;
            }});
        }
        if (!typed) {
            steps.push_back({[&] {
                debt.who = io.askText(direction == pesa::DebtDirection::OwedToYou ? "Who owes you" : "Who do you owe",
                                      debt.who.empty() ? std::nullopt : std::optional(debt.who));
            }});
        }
        if (!totalWord) {
            steps.push_back({[&] { debt.total = io.askAmount("Total owed (KES)", debt.total > 0 ? std::optional(debt.total) : std::nullopt); }});
        }
        if (guided && !usualText) {
            steps.push_back({[&] { debt.usualPayment = io.askOptionalAmount("Usual payment (KES)"); }});
        }
        if (guided && !nextText) {
            steps.push_back({[&] { debt.nextDue = io.askOptionalDate("Next payment expected"); }});
        }
        if (guided && !frequency) {
            steps.push_back({[&] {
                const auto pick = io.askChoice("How often", {"Once", "Monthly", "Every 3 months", "Yearly"}, 1);
                frequency = pick == 0 ? pesa::Frequency::OneOff : pick == 1 ? pesa::Frequency::Monthly
                          : pick == 2 ? pesa::Frequency::Quarterly : pesa::Frequency::Yearly;
            }, [&] { return debt.nextDue.has_value(); }});   // Pesa only asks about a plan that has a date
        }
        runSteps(steps);

        debt.direction = *direction;
        // One-liners: with a date and no --often, a monthly plan is the usual case.
        debt.frequency = frequency.value_or(debt.nextDue ? pesa::Frequency::Monthly : pesa::Frequency::OneOff);
        debt.moveMoneyNow = lentNow || receivedNow;
        if (lentNow && debt.direction != pesa::DebtDirection::OwedToYou) {
            throw pesa::Error("--lent-now is for money owed to you. For a loan you took, use --received-now.");
        }
        if (receivedNow && debt.direction != pesa::DebtDirection::YouOwe) {
            throw pesa::Error("--received-now is for a debt you owe. For money you lent, use --lent-now.");
        }

        const auto id = debts.add(debt, today);
        io.out() << "Added debt #" << id << ".\n";
        if (debt.moveMoneyNow) io.out() << "  The money moved today. 'status' shows earned, 'savings' shows the pots.\n";
        io.out() << "\n";
        printDebts(io, debts.list());
        printDebtPosition(io, debts.position());
        autoCoverAfterChange(ctx);
        return 0;
    }

    if (sub == "got" || sub == "pay") {
        const bool received = sub == "got";
        const auto id = debtIdArg(ctx, reader, received ? "Who paid you back" : "Which debt did you pay",
                                  received ? pesa::DebtDirection::OwedToYou : pesa::DebtDirection::YouOwe);
        const auto amountText = reader.next();
        const std::optional<pesa::Money> amount = amountText ? std::optional(parseAmount(*amountText)) : std::nullopt;
        const auto done = received ? debts.received(id, amount, optionalPot(), today)
                                   : debts.pay(id, amount, optionalPot(), today);
        tellPaid(io, done, received);
        autoCoverAfterChange(ctx);
        return 0;
    }

    if (sub == "passthrough") {
        // debt passthrough <owed-to-you-id> <you-owe-id> <amount that arrived> [--route <amt>] [--pot <remainder pot>]
        const auto from = debtIdArg(ctx, reader, "Who paid you", pesa::DebtDirection::OwedToYou);
        const auto to = debtIdArg(ctx, reader, "Which debt did you pay with it", pesa::DebtDirection::YouOwe);
        const auto amountText = reader.next();
        const pesa::Money amount = amountText ? parseAmount(*amountText) : io.askAmount("Amount that arrived (KES)");
        std::optional<pesa::Money> routed;
        if (routeText) routed = parseAmount(*routeText);

        const auto r = debts.passThrough(from, to, amount, routed, optionalPot(), today);
        io.out() << r.from << " paid KES " << formatMoney(r.received) << ", and KES " << formatMoney(r.routed)
                 << " went straight on to " << r.to << ".\n";
        if (r.remainder > 0) io.out() << "  KES " << formatMoney(r.remainder) << " was left, and went into " << r.remainderGoesTo << ".\n";
        if (r.fromSettled) io.out() << "  " << r.from << " has paid in full.\n";
        if (r.toSettled) io.out() << "  " << r.to << " is paid off.\n";
        autoCoverAfterChange(ctx);
        return 0;
    }

    if (sub == "due") {
        answerDueDebts(ctx, true);
        return 0;
    }

    if (sub == "skip" || sub == "later") {
        const auto id = debtIdArg(ctx, reader, sub == "skip" ? "Skip which payment" : "Ask again tomorrow about which");
        if (sub == "skip") {
            io.out() << "Skipped. Next expected around " << debts.skip(id, today).toString() << ".\n";
        } else {
            debts.notYet(id, today);
            io.out() << "OK, it will ask again tomorrow.\n";
        }
        return 0;
    }

    if (sub == "history") {
        const auto id = debtIdArg(ctx, reader, "Show the history of which debt");
        printDebtPayments(io, debts.payments(id));
        return 0;
    }

    if (sub == "delete") {
        const auto id = debtIdArg(ctx, reader, "Delete which debt");
        debts.remove(id);
        io.out() << "Deleted. Money that already moved is not undone.\n";
        return 0;
    }

    printUsage(io);
    return 2;
}

} // namespace cli