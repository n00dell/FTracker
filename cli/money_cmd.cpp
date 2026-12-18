//
// Created by lee on 11/25/26.
//
// FTracker/cli/money_cmd.cpp
// Periods, income and savings: status, paid, delay, income, savings.
#include <cli/commands.h>
#include <cli/pickers.h>
#include <cli/display.h>

#include <algorithm>

namespace cli {
    namespace {
        // A pot typed as an id or a name.
        pesa::PotId potRef(Context &ctx, const std::string &text) {
            if (const auto id = parseInt(text)) return *id;
            for (const auto &pot: ctx.app.savings().pots()) {
                if (toLower(pot.name) == toLower(text)) return pot.id;
            }
            throw pesa::Error("No pot named '" + text + "'.");
        }

        // --pot <name|id>, or Main savings.
        pesa::PotId potOption(Context &ctx, Args &args) {
            if (const auto text = takeOption(args, "--pot")) return potRef(ctx, *text);
            return ctx.app.savings().mainPot();
        }

        // savings aside <amount> [--pot <pot>] [--from <wallet>] [--fee <n>]    (also: savings add ... --from <wallet>)
        // Takes money out of an earned wallet and puts it in a pot. Same wallet as the pot = a free earmark.
        int setMoneyAside(Context &ctx, Args &rest, const std::optional<std::string> &fromText,
                          const std::optional<std::string> &feeText) {
            auto &io = ctx.io;
            auto &savings = ctx.app.savings();
            const pesa::Date today = pesa::Date::today();

            const auto potText = takeOption(rest, "--pot");
            ArgReader reader(rest, 2);
            const auto amountText = reader.next();

            std::optional<pesa::PotId> pot;
            std::optional<pesa::Money> amount;
            std::optional<pesa::PotId> source;
            std::optional<pesa::Money> fee;
            if (potText) pot = potRef(ctx, *potText);
            if (amountText) amount = parseAmount(*amountText);
            if (fromText) source = walletRef(ctx, *fromText);
            if (feeText) fee = parseAmount(*feeText);

            const bool manyWallets = ctx.app.wallets().list(today).size() > 1;
            const bool guided = !pot || !amount;
            std::optional<pesa::PotId> home; // set when the person moves a brand-new pot to another wallet

            std::vector<Step> steps;
            if (!pot) {
                steps.push_back({[&] {
                    const auto pots = savings.pots();
                    std::vector<std::string> names;
                    for (const auto &p: pots) names.push_back(p.name + "  (" + p.walletName + ")  " + formatMoney(p.balance));
                    pot = pots[io.askChoice("Set money aside into which pot", names, 0)].id;
                }});
            }
            // The first time money goes into a pot, say which wallet the pot lives in.
            steps.push_back({[&] {
                const auto info = savings.findPot(*pot);
                const bool hasHistory = std::ranges::any_of(savings.ledger(), [&](const pesa::LedgerLine &l) { return l.potId == *pot; });
                if (hasHistory) return;
                home = pickWallet(ctx, "Which wallet does '" + info->name + "' live in", home ? home : std::optional(info->walletId));
            }, [&] { return guided && manyWallets && !fromText; }});
            if (!amount) steps.push_back({[&] { amount = io.askAmount("Amount to set aside (KES)", amount); }});
            if (!fromText) {
                steps.push_back({[&] {
                    const auto info = savings.findPot(*pot);
                    const pesa::PotId pool = home.value_or(info->walletId);
                    source = pickWallet(ctx, "Take it from which wallet (the pot's own wallet is free)", source ? source : std::optional(pool));
                }, [&] { return guided && manyWallets; }});
            }
            runSteps(steps);

            if (home && *home != savings.findPot(*pot)->walletId) savings.setPotWallet(*pot, *home);
            printSetAsideResult(io, savings.setAside(today, *pot, *amount, source, fee));
            ctx.focus.pot = pot;
            io.out() << "\n";
            printPots(io, savings.pots());
            autoCoverAfterChange(ctx);
            return 0;
        }
    } // namespace

    int runStatus(Context &ctx, const Args &args) {
        // --horizon changes which figure leads for this one run; 'settings horizon' makes it permanent.
        Args rest = args;
        const auto horizonText = takeOption(rest, "--horizon");
        if (rest.size() > 1) {
            printUsage(ctx.io);
            return 2;
        }
        const pesa::Date today = pesa::Date::today();
        // parseHorizon throws a friendly pesa::Error ("Use day, week or period.") on a bad word.
        const pesa::Horizon horizon = horizonText ? parseHorizon(*horizonText) : ctx.app.settings().safeHorizon();

        printStatus(ctx.io.out(), ctx.app.periods().summary(today), ctx.app.savings().total(),
                    ctx.app.settings().incomeMode());
        ctx.io.out() << "\n";
        printSafeToSpend(ctx.io.out(), ctx.app.planner().safeToSpend(today), horizon);
        printBudgetSummary(ctx.io.out(), ctx.app.categories().budgetStatuses(today));
        if (const int issues = ctx.app.log().issueCount(); issues > 0) {
            ctx.io.out() << "  " << issues << (issues == 1 ? " issue" : " issues") <<
                    " in the log. See 'log issues'.\n";
        }

        printWalletBalances(ctx.io.out(), ctx.app.wallets().list(today));
        const auto sources = ctx.app.income().sources();
        if (!sources.empty()) {
            ctx.io.out() << "  Expected, not counted yet:\n";
            for (const auto& s : sources) {
                ctx.io.out() << "    " << s.name << "  KES " << formatMoney(s.usualAmount) << "  "
                             << (s.frequency == pesa::Frequency::WithPay ? "with my pay"
                                 : s.nextExpected ? "around " + s.nextExpected->toString() : std::string("no plan yet"))
                             << (s.goesTo == "Earned" ? "" : "  -> " + s.goesTo) << "\n";
            }
        }
        return 0;
    }

    int runPaid(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &periods = ctx.app.periods();

        Args rest = args;
        const bool undo = takeFlag(rest, "--undo");
        const bool yes = takeFlag(rest, "--yes");
        const auto dateText = takeOption(rest, "--date");
        const auto amountText = takeOption(rest, "--amount");
        const auto nextText = takeOption(rest, "--next");
        const auto potText = takeOption(rest, "--pot"); // the SAVINGS pot the leftover goes to
        const auto walletText = takeOption(rest, "--wallet"); // the earned wallet the pay is deposited into
        if (rest.size() > 1) {
            printUsage(io);
            return 2;
        }

        if (undo) {
            // Same pattern as every change that reaches back: preview, ask, then do it.
            // The preview itself throws a plain-words Error when there is nothing Pesa can undo.
            printUndoPaid(io.out(), periods.undoLastPaid(pesa::Mode::Preview), "This would undo");
            if (!yes && !io.askYesNo("Go ahead?", false)) {
                io.out() << "Nothing was changed.\n";
                return 0;
            }
            periods.undoLastPaid();
            io.out() << "Undone.\n";
            return 0;
        }
        const bool guided = !dateText && !amountText && !nextText && !potText && !walletText; // a bare 'paid' asks

        const pesa::Date today = pesa::Date::today();
        const bool regular = ctx.app.settings().incomeMode() == pesa::IncomeMode::Regular;

        pesa::PaidOptions options;
        options.paidOn = dateText ? parseDate(*dateText) : (guided ? io.askDate("Date you were paid", today) : today);

        if (amountText) options.amount = parseAmount(*amountText);
        else if (guided) options.amount = io.askAmount("Amount that arrived (KES)", ctx.app.income().payOn(options.paidOn));

        if (nextText) options.nextPayday = parseDate(*nextText);
        else if (guided && regular) {
            options.nextPayday = io.askDate("Next payday (an estimate)", periods.estimateNextPayday(options.paidOn));
        }
        if (potText) options.leftoverPot = potRef(ctx, *potText);
        if (walletText) options.wallet = walletRef(ctx, *walletText);

        printPaid(io.out(), periods.markPaid(options));
        if (options.paidOn < today) {
            io.out() << "  Pay was dated " << options.paidOn.toString() << ", so entries and income from that day on now count in the new period.\n";
        }
        return 0;
    }

    int runDelay(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &periods = ctx.app.periods();
        const pesa::Date today = pesa::Date::today();

        const auto expected = periods.summary(today).period.expectedPayday;
        if (!expected) throw pesa::Error("There is no expected payday to move.");

        const std::string text = args.size() >= 2
                                     ? args[1]
                                     : io.askText("Delay by how many days (or give a date)", std::string("3"));
        pesa::Date target;
        if (const auto days = parseInt(text)) {
            if (*days < 1) throw pesa::Error("Delay by at least 1 day.");
            // From the expected payday, or from today when that has already passed.
            target = std::max(*expected, today).addDays(static_cast<int>(*days));
        } else {
            target = parseDate(text);
        }
        periods.delayPayday(target, today);
        io.out() << "Expected payday is now " << target.toString() << ".\n";
        return 0;
    }

    int runSavings(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &savings = ctx.app.savings();
        const pesa::Date today = pesa::Date::today();

        Args rest = args;
        const bool locked = takeFlag(rest, "--locked");
        const bool tied = takeFlag(rest, "--tied");
        const bool open = takeFlag(rest, "--open");
        const bool all = takeFlag(rest, "--all");
        const auto fromText = takeOption(rest, "--from");
        const auto walletText = takeOption(rest, "--wallet");
        const auto feeText = takeOption(rest, "--fee");
        const std::string sub = rest.size() >= 2 ? rest[1] : "show";

        if (sub == "pot") { // one menu item for both
            const std::string what = chooseSubcommand(io, "Savings pots", {{"New pot", "newpot"}, {"Close a pot", "close"}});
            return runSavings(ctx, {"savings", what});
        }
        if (sub == "show") {
            printPots(io, savings.pots(all));
            return 0;
        }
        if (sub == "aside" || (sub == "add" && fromText)) return setMoneyAside(ctx, rest, fromText, feeText);
        if (sub == "asides") {
            printSetAsides(io, savings.setAsides());
            return 0;
        }
        if (sub == "unaside") {
            ArgReader reader(rest, 2);
            const auto text = reader.next();
            if (!text) throw pesa::Error("Give the set-aside id (see 'savings asides').");
            savings.undoSetAside(parseId(*text, "set-aside"));
            io.out() << "Undone. The money is back in the wallet it came from, and any fee entry is gone too.\n";
            return 0;
        }
        if (sub == "close") {
            ArgReader reader(rest, 2);
            pesa::PotId id = 0;
            if (const auto text = reader.rest()) {
                id = potRef(ctx, *text);
            } else {
                std::vector<pesa::Pot> pots;
                for (auto &p: savings.pots()) if (!p.isMain) pots.push_back(std::move(p));
                if (pots.empty()) throw pesa::Error("There is no pot to close. Main savings cannot be closed.");
                std::vector<std::string> names;
                for (const auto &p: pots) names.push_back(p.name + "  " + formatMoney(p.balance));
                id = pots[io.askChoice("Close which pot", names)].id;
            }
            const std::string name = savings.findPot(id)->name;
            const pesa::Money moved = savings.closePot(id, today);
            io.out() << "Closed '" << name << "'. KES " << formatMoney(moved) << " moved to Main savings; its history is kept.\n";
            return 0;
        }
        if (sub == "ledger") {
            printLedger(io, savings.ledger());
            return 0;
        }
        if (sub == "newpot") {
            ArgReader reader(rest, 2);
            const auto typed = reader.rest();
            std::string name = typed ? *typed : std::string();
            std::optional<pesa::PotId> wallet;
            if (walletText) wallet = walletRef(ctx, *walletText);
            const bool guided = !typed || !(locked || tied || open);
            std::optional<pesa::PotKind> kind;
            if (locked) kind = pesa::PotKind::Locked;
            else if (tied) kind = pesa::PotKind::Tied;
            else if (open) kind = pesa::PotKind::Open;

            std::vector<Step> steps;
            if (!typed) steps.push_back({[&] { name = io.askText("Pot name", name.empty() ? std::nullopt : std::optional(name)); }});
            if (!kind) {
                steps.push_back({[&] {
                    const auto pick = io.askChoice("What kind of pot is it",
                        {"Open: spendable", "Locked: set aside (you are warned when you take money out)",
                         "Tied: contributions only, like a Sacco"}, 0);
                    kind = pick == 0 ? pesa::PotKind::Open : pick == 1 ? pesa::PotKind::Locked : pesa::PotKind::Tied;
                }});
            }
            // Only asked when there is a real choice: more than one earned wallet.
            steps.push_back({[&] { wallet = pickWallet(ctx, "Which wallet will this pot live in", wallet); },
                             [&] { return guided && !walletText && ctx.app.wallets().list(today).size() > 1; }});
            runSteps(steps);

            const auto id = savings.addPot(name, *kind, wallet);
            ctx.focus.pot = id;
            io.out() << "Added pot #" << id << ".\n\n";
            printPots(io, savings.pots());
            return 0;
        }
        if (sub == "add" || sub == "move") {
            const auto pot = potOption(ctx, rest); // takes --pot out of the words first
            ArgReader reader(rest, 2);
            const auto amountText = reader.next();
            const auto note = reader.rest();
            const pesa::Money amount = amountText ? parseAmount(*amountText) : io.askAmount("Amount (KES)");

            if (sub == "add") {
                savings.add(today, pot, amount, note ? *note : "Added by hand");
                io.out() << "Added.\n\n";
            } else {
                const auto info = savings.findPot(pot);
                if (info && info->kind == pesa::PotKind::Locked) {
                    io.out() << "Note: '" << info->name << "' is a locked pot. Taking money out early may cost you.\n";
                }
                if (info && amount > info->balance) {
                    io.out() << "Note: '" << info->name << "' only has " << formatMoney(info->balance) << ".\n";
                }
                savings.moveToEarned(today, pot, amount);
                io.out() << "Moved " << formatMoney(amount) << " to earned.\n\n";
            }
            printPots(io, savings.pots());
            return 0;
        }
        if (sub == "cover") {
            ArgReader reader(rest, 2);
            std::vector<pesa::EntryId> ids;
            while (const auto text = reader.next()) ids.push_back(parseId(*text, "entry"));
            if (ids.empty()) throw pesa::Error("Give at least one entry id (see 'day' for the ids).");

            const pesa::Money total = ctx.app.entries().coverFromSavings(ids);
            io.out() << "Covered " << formatMoney(total) << " from Main savings.\n";
            if (const auto main = savings.findPot(savings.mainPot()); main && main->balance < 0) {
                io.out() << "Note: Main savings is now below zero (" << formatMoney(main->balance) << ").\n";
            }
            return 0;
        }
        printUsage(io);
        return 2;
    }
} // namespace cli