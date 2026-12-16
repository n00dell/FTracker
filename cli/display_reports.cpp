//
// Created by lee on 12/16/26.
//
// FTracker/cli/display_reports.cpp
// Turning reports, the target calculator, pot waterfalls and set-asides into readable text.
#include <cli/display.h>

#include <cli/text.h>

#include <cmath>
#include <cstdio>

namespace cli {
    namespace {
        std::string money(double amount) { return formatMoney(static_cast<pesa::Money>(std::llround(amount))); }

        std::string number(double value, const char *format = "%.1f") {
            char buf[48];
            std::snprintf(buf, sizeof buf, format, value);
            return buf;
        }

        std::string months(const std::optional<double> &m) {
            if (!m) return "never at this pace";
            return number(*m) + (*m == 1.0 ? " month" : " months");
        }

        void line(Console &io, const char *label, const std::string &value, const std::string &note = {}) {
            io.out() << "  " << std::left;
            char buf[64];
            std::snprintf(buf, sizeof buf, "%-18s %14s", label, value.c_str());
            io.out() << buf << (note.empty() ? "" : "   " + note) << "\n";
        }

        Style urgencyStyle(pesa::Urgency u) {
            switch (u) {
                case pesa::Urgency::Overdue: return Style::Red;
                case pesa::Urgency::Soon: return Style::Yellow;
                case pesa::Urgency::Watch: return Style::Cyan;
                case pesa::Urgency::None: return Style::Normal;
            }
            return Style::Normal;
        }
    } // namespace

    void printSetAsideResult(Console &io, const pesa::SetAsideResult &r) {
        io.out() << "Set aside KES " << formatMoney(r.amount) << " into " << r.potName << " from " << r.sourceName << ".\n";
        if (r.sameWallet) {
            io.out() << "  " << r.sourceName << " is also where the pot lives, so it is only earmarked: no fee.\n";
        } else if (r.fee > 0) {
            const char *why = r.feeSource == pesa::FeeSource::Override ? "the fee you typed"
                              : r.feeSource == pesa::FeeSource::Link ? "the transfer tariff between these wallets"
                                                                     : "the sending wallet's own tariff";
            io.out() << "  Moved to " << r.potWalletName << ". Fee KES " << formatMoney(r.fee) << ", from " << why
                     << ", posted once as an expense.\n";
        } else {
            io.out() << "  Moved to " << r.potWalletName << ". No fee.\n";
        }
    }

    void printSetAsides(Console &io, const std::vector<pesa::SetAside> &asides) {
        if (asides.empty()) {
            io.out() << "  Nothing has been set aside yet. Try: savings aside 5,000 --pot <pot>\n";
            return;
        }
        Table table({{"ID", Table::Align::Right}, {"Date"}, {"Pot"}, {"From"}, {"Amount", Table::Align::Right},
                     {"Fee", Table::Align::Right}, {"How"}});
        for (const pesa::SetAside &a: asides) {
            table.addRow({std::to_string(a.id), a.date.toString(), a.potName, a.sourceWalletName, formatMoney(a.amount),
                          formatMoney(a.fee), a.sameWallet ? "earmark (same wallet)" : "moved (" + pesa::feeSourceName(a.feeSource) + ")"});
        }
        table.print(io);
    }

    void printWaterfalls(Console &io, const std::vector<pesa::PotWaterfall> &pots) {
        if (pots.empty()) {
            io.out() << "  No goal pots. A pot with goals in it shows up here. Try: goal add 150,000 \"PC build\" --pot <pot>\n";
            return;
        }
        for (const pesa::PotWaterfall &w: pots) {
            std::string badge;
            if (w.urgency != pesa::Urgency::None && w.earliestExpiry) {
                const int days = pesa::Date::today().daysUntil(*w.earliestExpiry);
                badge = "  [" + pesa::urgencyName(w.urgency) + ": " +
                        (days < 0 ? "expired " + std::to_string(-days) + " days ago" : "expires in " + std::to_string(days) + " days") + "]";
            }
            io.out() << paintText(w.pot.name, Style::Bold, io.color()) << "   in " << w.pot.walletName << ", balance "
                     << formatMoney(w.pot.balance) << paintText(badge, urgencyStyle(w.urgency), io.color()) << "\n";

            Table table({{"#", Table::Align::Right}, {"Goal"}, {"Priority", Table::Align::Right}, {"Expires"},
                         {"Price", Table::Align::Right}, {"Funded", Table::Align::Right}, {"Status"}});
            int n = 0;
            for (const pesa::WaterfallEntry &e: w.goals) {
                table.addRow({std::to_string(++n), e.goal.name, std::to_string(e.goal.priority),
                              e.goal.expiryDate ? e.goal.expiryDate->toString() : "-", formatMoney(e.goal.amount),
                              formatMoney(e.allocated), e.covered ? "covered" : "short by " + formatMoney(e.shortBy)},
                             e.covered ? Style::Green : e.allocated > 0 ? Style::Yellow : Style::Normal);
            }
            table.print(io);
            if (w.unallocated > 0) io.out() << "  Left over after every goal: " << formatMoney(w.unallocated) << "\n";
            for (const std::string &warning: w.warnings) {
                io.out() << paintText("  ! " + warning, Style::Yellow, io.color()) << "\n";
            }
            io.out() << "\n";
        }
        io.out() << "  Money goes to goals by priority (lower first), then by expiry date (sooner first). Warnings never block anything.\n";
    }

    void printReport(Console &io, const pesa::ReportSummary &s) {
        io.out() << paintText(s.window.title(), Style::Bold, io.color()) << "   "
                 << paintText("[stage " + std::to_string(static_cast<int>(s.stage)) + ": " + s.stageName + "]", Style::Cyan,
                              io.color()) << "\n";
        io.out() << "  " << s.stageNote << "\n\n";

        line(io, "Income", formatMoney(s.income));
        line(io, "Spent", formatMoney(s.spent), "real spending");
        line(io, "Fees", formatMoney(s.fees), "what moving and spending money cost");
        if (s.earmarked > 0) line(io, "Set aside", formatMoney(s.earmarked), "savings, not counted as spending");
        if (s.goalPurchases > 0) line(io, "Goals bought", formatMoney(s.goalPurchases), "paid from savings");
        line(io, "Net", formatMoney(s.net), "income - spent - fees");

        io.out() << "\n  Pace: ";
        if (s.elapsedDays == 0) io.out() << "this window has not started; ";
        io.out() << money(s.observedDaily) << "/day so far";
        if (s.priorDaily > 0) io.out() << ", " << money(s.priorDaily) << "/day from your rules and budgets";
        if (s.stage <= pesa::Stage::Habits && s.priorDaily > 0) {
            io.out() << " (weight on what you actually spent: " << number(s.shrinkageWeight * 100, "%.0f") << "%)";
        }
        io.out() << "\n  Expected from here: " << money(s.expectedDaily) << "/day, so about " << formatMoney(s.projectedSpend)
                 << " spent by " << s.window.to.toString() << ".\n";

        if (!s.categories.empty()) {
            const bool baselines = s.stage >= pesa::Stage::Baselines;
            std::vector<Table::Column> columns{{"Category"}, {"Spent", Table::Align::Right}, {"Per day", Table::Align::Right}};
            if (baselines) {
                columns.push_back({"Usual/day", Table::Align::Right});
                columns.push_back({"Check"});
            }
            io.out() << "\n";
            Table table(columns);
            for (const pesa::CategoryRow &c: s.categories) {
                std::vector<std::string> cells{c.name, formatMoney(c.spent), money(c.dailyRate)};
                if (baselines) {
                    cells.push_back(c.baselineDaily ? money(*c.baselineDaily) : "-");
                    cells.push_back(c.unusual ? (c.above ? "unusually high" : "unusually low") : "");
                }
                table.addRow(std::move(cells), c.unusual ? (c.above ? Style::Red : Style::Cyan) : Style::Normal);
            }
            table.print(io);
        }

        if (s.habits) {
            const pesa::HabitSignals &h = *s.habits;
            io.out() << "\n  Habit signals (early patterns in your own data):\n";
            if (h.paydayWindowShare > 0) {
                io.out() << "    First 5 days after payday: " << number(h.paydayWindowShare * 100, "%.0f") << "% of spending ("
                         << number(h.paydayWindowRatio, "%.1f") << "x an even spread)\n";
            }
            if (h.weekdayDaily > 0 || h.weekendDaily > 0) {
                io.out() << "    Weekend days " << money(h.weekendDaily) << " vs weekdays " << money(h.weekdayDaily) << " a day";
                if (h.weekendRatio > 0) io.out() << " (" << number(h.weekendRatio, "%.1f") << "x)";
                io.out() << "\n";
            }
            io.out() << "    Rule entries you edited: " << h.editedEntries << " (" << formatMoney(h.editedDelta)
                     << "), skipped: " << h.skippedEntries << " (" << formatMoney(h.skippedAmount) << "), "
                     << number(h.ruleVariancePct, "%.0f") << "% away from what the rules posted\n";
        }
        if (s.seasonal) {
            const pesa::SeasonalView &v = *s.seasonal;
            io.out() << "\n  Seasonal: recent baseline " << money(v.recentBaselineDaily) << "/day, pace "
                     << number(v.vsBaselinePct, "%+.0f") << "% against it";
            if (v.priorYearAvailable) {
                io.out() << "; same dates last year " << money(v.priorYearDaily) << "/day, pace "
                         << number(v.vsPriorYearPct, "%+.0f") << "% against that (season index " << number(v.seasonalIndex, "%.2f") << ")";
            } else {
                io.out() << "; there is no data for these dates last year";
            }
            io.out() << "\n";
        }
        for (const std::string &n: s.notes) io.out() << "  * " << n << "\n";
    }

    void printTargetPlan(Console &io, const pesa::TargetPlan &p) {
        io.out() << paintText("Target: " + p.label, Style::Bold, io.color()) << "   [stage " << static_cast<int>(p.stage)
                 << ": " << pesa::stageLabel(p.stage) << "]\n";
        line(io, "Target", formatMoney(p.target));
        line(io, "Already saved", formatMoney(p.saved));
        line(io, "Still needed", formatMoney(p.remaining));
        if (p.deadline) line(io, "Deadline", p.deadline->toString());

        io.out() << "\n  A month, roughly:\n";
        line(io, "Income", formatMoney(p.income));
        line(io, "Your rules", formatMoney(-p.committedRules));
        line(io, "Other spending", formatMoney(-p.expectedVariable), "expected");
        line(io, "Left to save", formatMoney(p.velocityExpected), "V = income - rules - expected spending");

        io.out() << "\n";
        Table table({{"Case"}, {"Saved a month", Table::Align::Right}, {"Time to get there"}});
        table.addRow({"Optimistic", formatMoney(p.velocityOptimistic), months(p.etaMonthsOptimistic)});
        table.addRow({"Expected", formatMoney(p.velocityExpected),
                      months(p.etaMonthsExpected) + (p.etaDateExpected ? " (about " + p.etaDateExpected->toString() + ")" : "")},
                     Style::Bold);
        table.addRow({"Conservative", formatMoney(p.velocityConservative), months(p.etaMonthsConservative)});
        table.print(io);

        if (p.requiredPerMonth) {
            io.out() << "\n  To be ready by " << p.deadline->toString() << " you need " << formatMoney(*p.requiredPerMonth)
                     << " a month: " << (p.meetsDeadline ? "on track at the expected pace." : "not reachable at the expected pace.")
                     << "\n";
        }
        for (const std::string &w: p.warnings) io.out() << paintText("  ! " + w, Style::Yellow, io.color()) << "\n";
    }
} // namespace cli