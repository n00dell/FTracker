//
// Created by lee on 12/18/26.
//
// FTracker/cli/follow_ups.cpp
// All the "these belong together" knowledge is here, in one place. To link two actions, add one line.
#include <cli/follow_ups.h>

namespace cli {
    namespace {
        using List = std::vector<FollowUp>;

        std::string str(std::int64_t id) { return std::to_string(id); }

        List dayActions(const pesa::Date &date) {
            const std::string day = date.toString();
            return {
                {"Add an entry on " + day, {"entry", "add", day}},
                {"Add a one-off on " + day, {"entry", "oneoff", day}},
                {"Change an amount on " + day, {"entry", "amount", "--day", day}},
                {"Delete an entry on " + day, {"entry", "delete", "--day", day}},
                {"Previous day", {"day", date.previousDay().toString()}},
                {"Next day", {"day", date.nextDay().toString()}},
                {"Pick another date", {"day"}, true},
            };
        }

        List potActions(pesa::PotId pot) {
            const std::string id = str(pot);
            return {
                {"Add a goal in this pot", {"goal", "add", "--pot", id}},
                {"Set money aside into it", {"savings", "aside", "--pot", id}},
                {"Track a target (fund) on it", {"fund", "add", "--pot", id}},
                {"Who gets what in this pot", {"goal", "waterfall", id}},
            };
        }

        List walletActions(pesa::PotId wallet) {
            const std::string id = str(wallet);
            return {
                {"Make it the default wallet", {"wallet", "default", id}},
                {"Edit its tariff", {"wallet", "tariff", "edit", id}},
                {"Set a transfer tariff from it", {"wallet", "link", id}},
                {"Move money into it", {"wallet", "transfer", "--to", id}},
                {"Keep a new savings pot in it", {"savings", "newpot", "--wallet", id}},
                {"Wallet balances", {"wallet", "list"}},
            };
        }

        List goalActions(Context &ctx, pesa::GoalId goal) {
            const std::string id = str(goal);
            const auto found = ctx.app.goals().find(goal);
            List out;
            if (found && found->potId && !found->isBought()) {
                out.push_back({"Set money aside for it", {"goal", "fund", id}});
                out.push_back({"Waterfall and deadlines", {"goal", "waterfall", str(*found->potId)}});
            }
            if (found && !found->isBought()) {
                out.push_back({"How long until I can afford it", {"report", "target", "goal", id}});
                out.push_back({"Edit, buy or delete it", {"goal", "manage", id}});
            }
            out.push_back({"Add another goal", {"goal", "add"}});
            out.push_back({"All my goals", {"goal", "list"}});
            return out;
        }
    } // namespace

    List followUps(Context &ctx, const Args &words) {
        if (words.empty()) return {};
        const Focus &f = ctx.focus;
        const std::string &command = words[0];
        const std::string sub = words.size() > 1 ? words[1] : std::string();

        if (command == "day" || command == "entry") return f.date ? dayActions(*f.date) : List{};

        // Things that were just created or picked, most specific first.
        if (f.goal) return goalActions(ctx, *f.goal);
        if (f.newWallet) return walletActions(*f.newWallet);
        if (f.pot) return potActions(*f.pot);
        if (f.fund) {
            return {{"How long until it is reached", {"report", "target", "fund", str(*f.fund)}},
                    {"All my funds", {"fund", "list"}}};
        }
        if (f.item) {
            return {{"Post it automatically (new rule)", {"rule", "add", "--item", str(*f.item)}},
                    {"Log it today", {"entry", "add", "today", str(*f.item)}},
                    {"See the catalog", {"catalog"}}};
        }
        if (f.category) {
            const std::string id = str(*f.category);
            return {{"Add items to this category", {"item", "add", id}},
                    {"Set its budget", {"category", "budget", id}},
                    {"Post the whole category (new rule)", {"rule", "add", "--category", id}}};
        }
        if (f.rule) {
            return {{"See when it will post", {"rule", "preview", str(*f.rule)}},
                    {"Add another rule", {"rule", "add"}},
                    {"All rules", {"rule", "list"}}};
        }

        if (command == "status") {
            return {{"Add a one-off today", {"entry", "oneoff", "today"}},
                    {"Set money aside", {"savings", "aside"}},
                    {"Full report", {"report"}}};
        }
        if (command == "paid" || command == "income") {
            return {{"Where I stand", {"status"}},
                    {"Set money aside", {"savings", "aside"}},
                    {"Goal pots: who gets what", {"goal", "waterfall"}}};
        }
        if (command == "savings") {
            return {{"Set money aside", {"savings", "aside"}},
                    {"What was set aside", {"savings", "asides"}},
                    {"Pot balances", {"savings"}},
                    {"Goal pots: who gets what", {"goal", "waterfall"}}};
        }
        if (command == "wallet") {
            return {{"Wallet balances", {"wallet", "list"}},
                    {"Move money between wallets", {"wallet", "transfer"}},
                    {"Wallet-pair tariffs", {"wallet", "links"}}};
        }
        if (command == "goal") {
            return {{"Add a goal", {"goal", "add"}},
                    {"Set money aside for a goal", {"goal", "fund"}},
                    {"Edit, buy or delete a goal", {"goal", "manage"}},
                    {"Waterfall and deadlines", {"goal", "waterfall"}}};
        }
        if (command == "debt") {
            return {{"Record money paid back to me", {"debt", "got"}},
                    {"Record a payment I made", {"debt", "pay"}},
                    {"Debts and net position", {"debt", "list"}}};
        }
        if (command == "backup") return {{"List backups", {"backup", "list"}}, {"Export to CSV", {"backup", "export"}}};
        return {};
    }
} // namespace cli
