// FTracker/cli/entry_cmd.cpp
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>
#include <cli/wizard.h>

namespace cli {

namespace {

// The entry id typed, or: ask for a day, then pick from that day's entries.
pesa::EntryId entryIdArg(Context& ctx, ArgReader& reader, bool& guided, const std::optional<pesa::Date>& day) {
    if (const auto text = reader.next()) return parseId(*text, "entry");
    guided = true;
    return pickEntry(ctx, day ? *day : ctx.io.askDate("Which day", pesa::Date::today()));
}

// The optional questions of an entry, shared by 'entry add' and 'entry oneoff'.
struct EntryExtras {
    pesa::Date date;
    pesa::FundedFrom fund = pesa::FundedFrom::Earned;
    std::optional<pesa::PotId> wallet;      // empty = the default wallet
    std::optional<pesa::Money> fee;         // empty = the wallet's tariff
};

std::string summaryOf(Context& ctx, const EntryExtras& e) {
    std::string wallet = "default";
    if (e.wallet) wallet = ctx.app.wallets().find(*e.wallet, e.date)->name;
    return "date: " + e.date.toString() + ", from: " + (e.fund == pesa::FundedFrom::Savings ? "savings" : "earned") +
           (e.fund == pesa::FundedFrom::Savings ? std::string()
                : ", wallet: " + wallet + ", fee: " + (e.fee ? formatMoney(*e.fee) : std::string("auto")));
}

// Adds "Configure extras?" and the questions behind it to the wizard.
void addExtraSteps(Context& ctx, std::vector<Step>& steps, EntryExtras& e, bool& extras) {
    auto& io = ctx.io;
    steps.push_back({[&ctx, &e, &extras] { extras = askExtras(ctx.io, summaryOf(ctx, e)); }});
    const auto wanted = [&extras] { return extras; };
    const auto fromWallet = [&extras, &e] { return extras && e.fund == pesa::FundedFrom::Earned; };
    steps.push_back({[&io, &e] { e.date = io.askDate("Date", e.date); }, wanted});
    steps.push_back({[&io, &e] {
        e.fund = io.askChoice("Paid from", {"Earned money", "Savings"}, e.fund == pesa::FundedFrom::Savings ? 1 : 0) == 1
                     ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned;
    }, wanted});
    steps.push_back({[&ctx, &e] { e.wallet = pickWallet(ctx, "Which wallet", e.wallet); }, fromWallet});
    steps.push_back({[&io, &e] {
        while (true) {
            const std::string text = io.askText("Fee (0 for none, or auto)", e.fee ? std::to_string(*e.fee) : std::string("auto"));
            try {
                e.fee = toLower(text) == "auto" ? std::nullopt : std::optional(parseAmount(text));
                return;
            } catch (const pesa::Error& error) {
                io.out() << "  " << error.what() << "\n";
            }
        }
    }, fromWallet});
}

pesa::Entry requireEntry(Context& ctx, pesa::EntryId id) {
    const auto entry = ctx.app.entries().find(id);
    if (!entry) throw pesa::Error("No entry with id " + std::to_string(id) + ".");
    return *entry;
}

} // namespace

int runEntry(Context& ctx, const Args& args) {
    auto& entries = ctx.app.entries();
    auto& io = ctx.io;

    Args rest = args;
    const bool savingsFlag = takeFlag(rest, "--savings");
    // The wallet is never asked about. No --wallet means the default wallet and ITS tariff, automatically.
    // --pot is the older spelling of --wallet. --fee <n> replaces the tariff's fee for this one entry (0 = none).
    const auto walletOpt = takeOption(rest, "--wallet");
    const auto potOpt = takeOption(rest, "--pot");
    if (walletOpt && potOpt) throw pesa::Error("Use either --wallet or --pot, not both.");
    const auto potText = walletOpt ? walletOpt : potOpt;
    const auto feeText = takeOption(rest, "--fee");
    const auto dayText = takeOption(rest, "--day");   // entry amount/delete: skip "Which day"
    if (potText && savingsFlag) throw pesa::Error("--wallet is for money paid from earned. Leave out --savings, or leave out --wallet.");
    if (feeText && savingsFlag) throw pesa::Error("--fee is for money paid from a wallet. Leave out --savings, or leave out --fee.");
    std::optional<pesa::PotId> wallet;
    if (potText) wallet = walletRef(ctx, *potText);
    std::optional<pesa::Money> feeOverride;
    if (feeText) feeOverride = parseAmount(*feeText);
    const std::string sub = rest.size() >= 2
        ? rest[1]
        : chooseSubcommand(io, "Entries", {{"Add an entry from the catalog", "add"}, {"Add a one-off", "oneoff"},
                                           {"Change an amount", "amount"}, {"Change earned/savings", "fund"},
                                           {"Change the wallet it is paid from", "pot"},
                                           {"Change an entry's fee", "fee"},
                                           {"Delete an entry", "delete"}});
    ArgReader reader(rest, 2);
    // Where the money comes from, as typed on the command line.
    EntryExtras given{.date = pesa::Date::today(),
                      .fund = savingsFlag ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned,
                      .wallet = wallet, .fee = feeOverride};

    const auto saved = [&](const EntryExtras& used) {
        ctx.focus.date = used.date;
        printDay(io, ctx.app.days().view(used.date));
        autoCoverAfterChange(ctx);
    };
    const auto walletOf = [](const EntryExtras& e) {   // savings has no wallet and no fee
        return e.fund == pesa::FundedFrom::Savings ? std::optional<pesa::PotId>{} : e.wallet;
    };
    const auto feeOf = [](const EntryExtras& e) {
        return e.fund == pesa::FundedFrom::Savings ? std::optional<pesa::Money>{} : e.fee;
    };

    if (sub == "add") {
        const auto dateText = reader.next();
        const auto itemText = reader.next();
        const auto amountText = reader.next();
        if (dateText) given.date = parseDate(*dateText);

        const auto save = [&](const EntryExtras& e, pesa::ItemId item, std::optional<pesa::Money> amount) {
            const auto id = entries.addFromItem(e.date, item, amount, e.fund, walletOf(e), feeOf(e));
            io.out() << "Added entry #" << id << ".\n\n";
            saved(e);
        };

        if (dateText && itemText) {
            save(given, parseId(*itemText, "item"), amountText ? std::optional(parseAmount(*amountText)) : std::nullopt);
            return 0;
        }

        EntryExtras next = given;   // date and wallet stick from one entry to the next
        repeatAdding(io, [&](bool first) {
            EntryExtras e = next;
            std::optional<pesa::CategoryId> category;
            pesa::ItemId itemId = first && itemText ? parseId(*itemText, "item") : 0;
            std::optional<pesa::Money> amount = first && amountText ? std::optional(parseAmount(*amountText)) : std::nullopt;
            bool extras = false;
            std::vector<Step> steps;
            if (first && !dateText) steps.push_back({[&] { e.date = io.askDate("Date", e.date); }});
            if (!first || !itemText) {
                steps.push_back({[&] { category = pickCategory(ctx, pesa::Visibility::ActiveOnly, "Which category", {}, category); }});
                steps.push_back({[&] {
                    itemId = pickItem(ctx, category, pesa::Visibility::ActiveOnly, "Which item");
                    amount.reset();                       // a different item: its own default amount
                }});
            }
            if (!first || !amountText) {
                steps.push_back({[&] {
                    const auto item = ctx.app.items().find(itemId);
                    amount = io.askAmount("Amount", amount ? amount : item ? std::optional(item->defaultAmount) : std::nullopt);
                }});
            }
            addExtraSteps(ctx, steps, e, extras);
            runSteps(steps);
            save(e, itemId, amount);
            next = given;
            next.date = e.date;
            next.wallet = e.wallet;
        });
        return 0;
    }

    if (sub == "oneoff") {
        const auto dateText = reader.next();
        const auto amountText = reader.next();
        const auto nameText = reader.rest();
        if (dateText) given.date = parseDate(*dateText);

        const auto save = [&](const EntryExtras& e, const std::string& name, pesa::Money amount) {
            const auto id = entries.addOneOff(e.date, name, amount, e.fund, walletOf(e), feeOf(e));
            io.out() << "Added one-off #" << id << " (for this day only; the catalog is unchanged).\n\n";
            saved(e);
        };

        if (dateText && amountText && nameText) {
            save(given, *nameText, parseAmount(*amountText));
            return 0;
        }

        EntryExtras next = given;
        repeatAdding(io, [&](bool first) {
            EntryExtras e = next;
            std::string name = first && nameText ? *nameText : std::string();
            std::optional<pesa::Money> amount = first && amountText ? std::optional(parseAmount(*amountText)) : std::nullopt;
            bool extras = false;
            std::vector<Step> steps;
            if (first && !dateText) steps.push_back({[&] { e.date = io.askDate("Date", e.date); }});
            if (!first || !nameText) steps.push_back({[&] { name = io.askText("What was it for", name.empty() ? std::nullopt : std::optional(name)); }});
            if (!first || !amountText) steps.push_back({[&] { amount = io.askAmount("Amount", amount); }});
            addExtraSteps(ctx, steps, e, extras);
            runSteps(steps);
            save(e, name, *amount);
            next = given;
            next.date = e.date;
            next.wallet = e.wallet;
        });
        return 0;
    }

    if (sub == "amount" || sub == "fund" || sub == "pot" || sub == "fee" || sub == "delete") {
        bool guided = false;
        std::optional<pesa::Date> day;
        if (dayText) day = parseDate(*dayText);
        const auto id = entryIdArg(ctx, reader, guided, day);
        const auto before = requireEntry(ctx, id);

        if (sub == "amount") {
            const auto text = reader.next();
            entries.setAmount(id, text ? parseAmount(*text) : io.askAmount("New amount", before.amount));
            io.out() << "Amount updated.\n\n";
        } else if (sub == "fee") {
            // entry fee <id> <amount>   a fee you typed (0 = none)   |   entry fee <id> auto   back to the wallet's tariff
            const auto text = reader.next();
            const std::string answer = text ? *text : io.askText("Fee in KES (0 for none, or 'auto' for the wallet's tariff)", std::string("auto"));
            entries.setFeeOverride(id, toLower(answer) == "auto" ? std::nullopt : std::optional(parseAmount(answer)));
            io.out() << "Updated.\n\n";
        } else if (sub == "pot") {
            const auto text = reader.rest();
            entries.setWallet(id, text ? walletRef(ctx, *text) : pickWallet(ctx, "Paid from which wallet", before.potId));
            io.out() << "Updated.\n\n";
        } else if (sub == "fund") {
            std::string choice;
            if (const auto text = reader.next()) choice = toLower(*text);
            else choice = io.askChoice("Paid from", {"Earned money", "Savings"},
                                       before.fund == pesa::FundedFrom::Savings ? 1 : 0) == 1 ? "savings" : "earned";
            if (choice != "earned" && choice != "savings") throw pesa::Error("Use 'earned' or 'savings'.");
            entries.setFundedFrom(id, choice == "savings" ? pesa::FundedFrom::Savings : pesa::FundedFrom::Earned);
            io.out() << "Updated.\n\n";
        } else {
            if (guided && !io.askYesNo("Delete '" + before.name + "' (" + formatMoney(before.amount) + ")?", false)) {
                io.out() << "Kept it.\n";
                return 0;
            }
            entries.remove(id);
            io.out() << "Deleted.\n\n";
        }
        ctx.focus.date = before.date;
        printDay(io, ctx.app.days().view(before.date));
        autoCoverAfterChange(ctx);
        return 0;
    }
    printUsage(io);
    return 2;
}

} // namespace cli