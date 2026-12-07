//
// Created by lee on 12/4/26.
//
// FTracker/cli/period_cmd.cpp
// Periods: see them, and move the start of the open one (for a late or wrongly dated "I got paid").
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

namespace cli {
    int runPeriod(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &periods = ctx.app.periods();
        const pesa::Date today = pesa::Date::today();

        Args rest = args;
        const bool yes = takeFlag(rest, "--yes");
        const auto startText = takeOption(rest, "--start");
        const std::string sub = rest.size() >= 2
                                    ? rest[1]
                                    : chooseSubcommand(io, "Periods", {
                                                           {"List periods", "list"},
                                                           {"Move the start of the current period", "move"}
                                                       });
        ArgReader reader(rest, 2);

        if (sub == "list") {
            printPeriods(io, periods.current(), periods.history());
            return 0;
        }

        if (sub == "move") {
            const auto current = periods.current();
            if (!current) throw pesa::Error("There is no open period. Run 'setup' first.");

            // The id is typed, or left out (then it is the open period: the only one that can move for now).
            const pesa::PeriodId id = [&] {
                if (const auto text = reader.next()) return parseId(*text, "period");
                return current->id;
            }();
            if (id != current->id) {
                throw pesa::Error("Only the open period (#" + std::to_string(current->id) +
                                  ") can be moved. See 'period list'.");
            }

            const pesa::Date start = startText
                                         ? parseDate(*startText)
                                         : io.askDate("New start day (the day pay really arrived)", current->start);

            const auto preview = periods.movePeriodStart(start, today, pesa::Mode::Preview);
            printPeriodMove(io.out(), preview, "This would change");
            if (!yes && !io.askYesNo("Go ahead?", false)) {
                io.out() << "Nothing was changed.\n";
                return 0;
            }
            printPeriodMove(io.out(), periods.movePeriodStart(start, today), "Done");
            autoCoverAfterChange(ctx);
            return 0;
        }

        printUsage(io);
        return 2;
    }
} // namespace cli