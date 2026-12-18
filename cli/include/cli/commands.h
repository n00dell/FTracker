// FTracker/cli/include/cli/commands.h
#pragma once

#include <cli/console.h>
#include <cli/text.h>

#include <pesa/pesa.h>

namespace cli {
    // What the last command touched, so the menu can suggest what to do next.
    struct Focus {
        std::optional<pesa::Date> date;
        std::optional<pesa::PotId> pot;       // a savings pot
        std::optional<pesa::PotId> newWallet;
        std::optional<pesa::GoalId> goal;
        std::optional<pesa::FundId> fund;
        std::optional<pesa::CategoryId> category;
        std::optional<pesa::ItemId> item;
        std::optional<pesa::RuleId> rule;
    };

    // What every command needs: the app to talk to and the console to talk through.
    struct Context {
        pesa::Pesa &app;
        Console &io;
        Focus focus{};
    };

    void printUsage(Console &io);

    // args[0] is the command word ("item", "day", ...). Returns an exit code.
    int dispatch(Context &ctx, const Args &args);

    // Same, but turns errors and cancelling into a message plus an exit code.
    int runGuarded(Context &ctx, const Args &args);

    // The interactive "pesa>" prompt.
    int runShell(Context &ctx);

    int runCatalog(Context &ctx, const Args &args);

    int runCategory(Context &ctx, const Args &args);

    int runItem(Context &ctx, const Args &args);

    int runEntry(Context &ctx, const Args &args);

    int runDay(Context &ctx, const Args &args);

    int runRule(Context &ctx, const Args &args);

    int runSetup(Context &ctx, const Args &args);

    int runSettings(Context &ctx, const Args &args);

    int runJob(Context &ctx, const Args &args);

    int runStatus(Context &ctx, const Args &args);

    int runPaid(Context &ctx, const Args &args);
    int runPeriod(Context &ctx, const Args &args);
    int runDelay(Context &ctx, const Args &args);

    int runIncome(Context &ctx, const Args &args);

    int runSavings(Context &ctx, const Args &args);

    int runLog(Context &ctx, const Args &args);
    int runBackup(Context &ctx, const Args &args);

    int runSkip(Context &ctx, const Args &args);

    int runWipe(Context &ctx, const Args &args);

    int runRestore(Context &ctx, const Args &args);

    int runGoal(Context& ctx, const Args& args);
    int runFund(Context& ctx, const Args& args);
    int runMenu(Context& ctx, const Args& args);
    int runDebt(Context& ctx, const Args& args);
    int runPot(Context& ctx, const Args& args);
    int runWallet(Context& ctx, const Args& args);
    int runReport(Context& ctx, const Args& args);
    void answerDueDebts(Context& ctx, bool interactive);
    // After a change that spends money: if auto-cover is on and earned went below zero, pays from savings and says so.
    void autoCoverAfterChange(Context& ctx);
    void answerDueIncome(Context& ctx, bool interactive);
    void runStartup(Context &ctx, bool interactive);
} // namespace cli