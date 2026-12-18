//
// Created by lee on 12/16/26.
//
// FTracker/cli/report_cmd.cpp
// Reports and the target calculator.
#include <cli/commands.h>

#include <cli/display.h>

#include <algorithm>

namespace cli {
    int runReport(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &reports = ctx.app.reports();

        Args rest = args;
        const bool json = takeFlag(rest, "--json");
        const auto fromText = takeOption(rest, "--from");
        const auto toText = takeOption(rest, "--to");
        const auto deadlineText = takeOption(rest, "--deadline");
        const auto floorText = takeOption(rest, "--floor");
        const pesa::Date today = pesa::Date::today();
        const std::string sub = rest.size() >= 2 ? toLower(rest[1]) : "period";

        if (sub == "target") {
            ArgReader reader(rest, 2);
            const auto what = reader.next();
            if (!what) {
                throw pesa::Error("Say what to plan: 'goal <id>', 'fund <id>' or an amount, for example: "
                                  "report target 150,000 --deadline 2027-06-01");
            }
            std::optional<pesa::Date> deadline;
            if (deadlineText) deadline = parseDate(*deadlineText);
            std::optional<pesa::Money> floor;
            if (floorText) floor = parseAmount(*floorText);

            pesa::TargetPlan plan;
            const std::string word = toLower(*what);
            if (word == "goal") {
                plan = reports.planGoal(parseId(reader.next().value_or(""), "goal"), today, deadline, floor);
            } else if (word == "pot") {
                // Everything the open goals in this pot cost, against what the pot already holds.
                const auto name = reader.rest();
                if (!name) throw pesa::Error("Say which pot, for example: report target pot Trip");
                std::optional<pesa::PotId> id = parseInt(*name);
                for (const auto &p: ctx.app.savings().pots()) {
                    if (toLower(p.name) == toLower(*name)) id = p.id;
                }
                if (!id) throw pesa::Error("No pot named '" + *name + "'.");
                const auto view = ctx.app.goals().waterfall(*id, today);
                if (view.goals.empty()) throw pesa::Error("'" + view.pot.name + "' has no open goals to add up.");
                pesa::TargetInput input{.label = view.pot.name, .target = 0,
                                        .saved = std::max<pesa::Money>(view.pot.balance, 0),
                                        .deadline = deadline ? deadline : view.earliestExpiry,
                                        .essentialsFloorMonthly = floor};
                for (const auto &entry: view.goals) input.target += entry.goal.amount;
                plan = reports.planTarget(input, today);
            } else if (word == "fund") {
                plan = reports.planFund(parseId(reader.next().value_or(""), "fund"), today, deadline, floor);
            } else {
                plan = reports.planCustom(parseAmount(*what), deadline, today, floor);
            }
            if (json) io.out() << pesa::toJson(plan) << "\n";
            else printTargetPlan(io, plan);
            return 0;
        }

        if (rest.size() > 2) {
            printUsage(io);
            return 2;
        }

        pesa::ReportWindow window;
        if (fromText) {
            window = pesa::ReportWindow::custom(parseDate(*fromText), toText ? parseDate(*toText) : today);
        } else if (toText) {
            throw pesa::Error("--to needs --from.");
        } else if (sub == "daily") {
            window = pesa::ReportWindow::daily(today);
        } else if (sub == "weekly") {
            window = pesa::ReportWindow::weekly(today);
        } else if (sub == "monthly") {
            window = pesa::ReportWindow::monthly(today);
        } else if (sub == "period" || sub == "pay") {
            try {
                window = reports.currentPayPeriod(today);
            } catch (const pesa::Error &) {
                window = pesa::ReportWindow::monthly(today); // no open period yet: the calendar month is the next best thing
            }
        } else {
            throw pesa::Error("Use daily, weekly, period, monthly or target, or --from <date> [--to <date>].");
        }

        const auto summary = reports.summarize(window, today);
        if (json) io.out() << pesa::toJson(summary) << "\n";
        else printReport(io, summary);
        return 0;
    }
} // namespace cli