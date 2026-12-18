// FTracker/cli/pot_cmd.cpp
// Pots and wallets: earned wallets (M-Pesa, Cash, Bank) with their transaction fees, and savings pots.
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

namespace cli {
    namespace {
        // "101-500:7" -> {101, 500, 7}.  "50001-:108" -> {50001, open, 108}.  "0-100:0" is a free band.
        pesa::FeeTier parseTier(const std::string &text) {
            const auto bad = [&] {
                return pesa::Error("A band looks like 101-500:7 (from-to:fee), or 50001-:108 for 'and up'. Got '" +
                                   text + "'.");
            };
            const auto colon = text.find(':');
            const auto dash = text.find('-');
            if (colon == std::string::npos || dash == std::string::npos || dash > colon) throw bad();

            pesa::FeeTier tier;
            tier.from = parseAmount(text.substr(0, dash));
            if (const std::string to = text.substr(dash + 1, colon - dash - 1); !to.empty()) tier.to = parseAmount(to);
            tier.fee = parseAmount(text.substr(colon + 1));
            return tier;
        }

        // What the person asked for with --flat / --percent / --tier / --preset / --clear. Empty = nothing asked.
        std::optional<pesa::FeeSchedule> feeFromFlags(Context &ctx, Args &args) {
            const auto flat = takeOption(args, "--flat");
            const auto percent = takeOption(args, "--percent");
            const auto preset = takeOption(args, "--preset");
            std::vector<pesa::FeeTier> tiers;
            while (const auto text = takeOption(args, "--tier")) tiers.push_back(parseTier(*text));
            const bool clear = takeFlag(args, "--clear");

            const int asked = (flat ? 1 : 0) + (percent ? 1 : 0) + (preset ? 1 : 0) + (tiers.empty() ? 0 : 1) + (clear ? 1 : 0);
            if (asked > 1) throw pesa::Error("Choose one of --flat, --percent, --tier, --preset or --clear.");

            if (flat) return pesa::FeeSchedule::flat(parseAmount(*flat));
            if (percent) return pesa::FeeSchedule::percent(parsePercentBasisPoints(*percent));
            if (!tiers.empty()) return pesa::FeeSchedule::tiered(std::move(tiers));
            if (preset) {
                // The presets live in tariff_presets.csv next to the database. See 'wallet preset list'.
                if (const auto found = ctx.app.tariffPresets().find(*preset)) return found->fee;
                throw pesa::Error("No preset called '" + *preset + "'. See 'wallet preset list'.");
            }
            if (clear) return pesa::FeeSchedule::none();
            return std::nullopt;
        }

        void showFee(Console &io, const pesa::Wallet &wallet) {
            io.out() << wallet.name << ": " << wallet.fee.describe() << ".\n";
            printFeeTiers(io, wallet.fee);
        }
    } // namespace

    int runPot(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &wallets = ctx.app.wallets();
        const pesa::Date today = pesa::Date::today();

        Args rest = args;
        const bool makeDefault = takeFlag(rest, "--default");
        const bool earnedFlag = takeFlag(rest, "--earned");
        const bool savingsFlag = takeFlag(rest, "--savings");
        const bool locked = takeFlag(rest, "--locked");
        const bool tied = takeFlag(rest, "--tied");
        const auto fee = feeFromFlags(ctx, rest); // taken out now, so the rest is just words
        if (earnedFlag && savingsFlag) throw pesa::Error("Use either --earned or --savings, not both.");

        const std::string sub = rest.size() >= 2
                                    ? rest[1]
                                    : chooseSubcommand(io, "Pots and wallets", {
                                                           {"List wallets and savings pots", "list"},
                                                           {"Add a wallet or a savings pot", "add"},
                                                           {"Set a wallet's transaction fee", "fee"},
                                                           {"Change the default wallet", "default"}
                                                       });
        ArgReader reader(rest, 2);

        if (sub == "list") {
            io.out() << "Earned wallets (what you spend from):\n";
            printWallets(io, wallets.list(today));
            io.out() << "\nSavings pots:\n";
            printPots(io, ctx.app.savings().pots());
            return 0;
        }

        if (sub == "add") {
            const auto typed = reader.rest();
            std::string name = typed ? *typed : std::string();
            bool savings = savingsFlag;
            std::optional<pesa::FeeSchedule> chosenFee = fee;
            bool asDefault = makeDefault;

            const bool guided = !typed;
            std::vector<Step> steps;
            if (guided && !earnedFlag && !savingsFlag) {
                steps.push_back({[&] { savings = io.askChoice("What are you adding", {"An earned wallet (M-Pesa, Cash, Bank)", "A savings pot"}, savings ? 1 : 0) == 1; }});
            }
            if (!typed) steps.push_back({[&] { name = io.askText(savings ? "Pot name" : "Wallet name", name.empty() ? std::nullopt : std::optional(name)); }});
            if (guided && !chosenFee) {
                steps.push_back({[&] {
                    const auto pick = io.askChoice("Does it charge a fee when you spend from it",
                                                   {"No fee", "M-Pesa send-money tariff", "A flat fee", "A percentage"}, 0);
                    if (pick == 0) chosenFee = pesa::FeeSchedule::none();
                    else if (pick == 1) chosenFee = pesa::FeeSchedule::mpesaSendMoney();
                    else if (pick == 2) chosenFee = pesa::FeeSchedule::flat(io.askAmount("Fee for each payment (KES)"));
                    else chosenFee = pesa::FeeSchedule::percent(parsePercentBasisPoints(io.askText("Percentage of each payment (e.g. 1.5)")));
                }, [&] { return !savings; }});
            }
            runSteps(steps);

            if (savings) {
                if (fee || makeDefault) throw pesa::Error("Fees and a default apply to earned wallets. A savings pot has neither.");
                const auto kind = locked ? pesa::PotKind::Locked : tied ? pesa::PotKind::Tied : pesa::PotKind::Open;
                ctx.focus.pot = ctx.app.savings().addPot(name, kind);
                io.out() << "Added savings pot '" << name << "'.\n\n";
                printPots(io, ctx.app.savings().pots());
                return 0;
            }
            if (locked || tied) throw pesa::Error("--locked and --tied are for savings pots. Add --savings.");
            const auto id = wallets.add(name, chosenFee.value_or(pesa::FeeSchedule{}), asDefault);
            ctx.focus.newWallet = id;
            io.out() << "Added wallet '" << name << "' (#" << id << ").\n\n";
            printWallets(io, wallets.list(today));
            return 0;
        }

        if (sub == "default") {
            const auto text = reader.rest();
            const auto id = text ? walletRef(ctx, *text) : pickWallet(ctx, "Which wallet is the default");
            wallets.setDefault(id);
            io.out() << "Entries, income and \"I got paid\" now use " << wallets.find(id, today)->name
                     << " unless you name another wallet.\n";
            return 0;
        }

        if (sub == "fee") {
            const auto text = reader.rest();
            const auto id = text ? walletRef(ctx, *text) : pickWallet(ctx, "Set the fee of which wallet");
            if (!fee) { // nothing to change: show what it is now
                showFee(io, *wallets.find(id, today));
                return 0;
            }
            wallets.setFee(id, *fee);
            io.out() << "Saved. It applies to payments you record from now on; fees already posted stay as they were.\n";
            showFee(io, *wallets.find(id, today));
            return 0;
        }

        printUsage(io);
        return 2;
    }
} // namespace cli