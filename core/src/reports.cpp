//
// Created by lee on 12/16/26.
//
// FTracker/core/src/reports.cpp
#include <pesa/reports.h>

#include <pesa/categories.h>
#include <pesa/income.h>
#include <pesa/items.h>
#include <pesa/periods.h>
#include <pesa/rules.h>
#include <pesa/savings.h>

#include "db.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace pesa {
    // ======================================================================================
    // statistics
    // ======================================================================================
    namespace stats {
        double median(std::vector<double> values) {
            if (values.empty()) return 0;
            std::ranges::sort(values);
            const std::size_t mid = values.size() / 2;
            return values.size() % 2 == 1 ? values[mid] : (values[mid - 1] + values[mid]) / 2;
        }

        double mad(const std::vector<double> &values) {
            const double m = median(values);
            std::vector<double> deviations;
            deviations.reserve(values.size());
            for (const double v: values) deviations.push_back(std::abs(v - m));
            return median(std::move(deviations));
        }

        double robustZ(double x, const std::vector<double> &history) {
            if (history.size() < 3) return 0;
            const double spread = kMadScale * mad(history);
            if (spread <= 0) return 0; // no variation in the past: nothing to measure a deviation against
            return std::abs(x - median(history)) / spread;
        }

        bool isOutlier(double z) { return z > kRobustZLimit; }

        double ewma(const std::vector<double> &oldestFirst, double lambda) {
            if (oldestFirst.empty()) return 0;
            double e = oldestFirst.front();
            for (std::size_t i = 1; i < oldestFirst.size(); ++i) e = lambda * oldestFirst[i] + (1 - lambda) * e;
            return e;
        }

        double shrinkageWeight(double n, double k) { return n <= 0 ? 0 : n / (n + k); }

        double blend(double weight, double observed, double prior) { return weight * observed + (1 - weight) * prior; }
    } // namespace stats

    // ======================================================================================
    // stages and windows
    // ======================================================================================
    Stage stageFor(const DataMaturity &m) {
        if (m.daysOfData < 14 || m.closedPeriods == 0) return Stage::Early;
        if (m.daysOfData >= 365 && m.closedPeriods >= 3) return Stage::Seasonal;
        if (m.closedPeriods >= 3) return Stage::Baselines;
        return Stage::Habits;
    }

    std::string stageLabel(Stage stage) {
        switch (stage) {
            case Stage::Early: return "Early Pace";
            case Stage::Habits: return "Habit Signals";
            case Stage::Baselines: return "Baselines";
            case Stage::Seasonal: return "Seasonal";
        }
        return "";
    }

    ReportWindow ReportWindow::daily(const Date &today) { return {ReportKind::Daily, today, today}; }

    ReportWindow ReportWindow::weekly(const Date &today) {
        const Date monday = today.addDays(-static_cast<int>(today.weekday()));
        return {ReportKind::Weekly, monday, monday.addDays(6)};
    }

    ReportWindow ReportWindow::monthly(const Date &today) {
        return {ReportKind::Monthly, Date::from(today.year(), today.month(), 1),
                Date::from(today.year(), today.month(), today.daysInMonth())};
    }

    ReportWindow ReportWindow::payPeriod(const Date &start, const std::optional<Date> &payday, const Date &today) {
        Date to = payday && *payday > start ? payday->previousDay() : start.addDays(29);
        if (to < today) to = today; // a late payday: the period is still running
        return {ReportKind::PayPeriod, start, to};
    }

    ReportWindow ReportWindow::custom(const Date &from, const Date &to) {
        if (to < from) throw Error("The last day is before the first day.");
        return {ReportKind::Custom, from, to};
    }

    std::string ReportWindow::title() const {
        const char *name = kind == ReportKind::Daily ? "Daily" : kind == ReportKind::Weekly ? "Weekly"
                           : kind == ReportKind::PayPeriod ? "Pay period" : kind == ReportKind::Monthly ? "Monthly" : "Custom";
        return std::string(name) + " " + from.toString() + (from == to ? "" : " to " + to.toString());
    }

    // ======================================================================================
    // reading the data
    // ======================================================================================
    namespace {
        // What counts as real spending. Left out: skipped rows, fee lines (counted as fees), the principal of a
        // set-aside (savings, not spending), transfer fees (fees) and the carried-over overspend (already counted once).
        constexpr const char *kCounted =
                "e.kind != 3 AND e.fee_for IS NULL "
                "AND e.id NOT IN (SELECT entry_id FROM set_asides WHERE entry_id IS NOT NULL) "
                "AND e.id NOT IN (SELECT fee_entry_id FROM wallet_transfers WHERE fee_entry_id IS NOT NULL) "
                "AND NOT (e.item_id IS NULL AND e.name = 'Overspent last period')";

        template<class F>
        void eachRow(detail::Database &db, const std::string &sql, const Date &from, const Date &to, F &&f) {
            auto st = db.prepare(sql);
            st.bind(1, from.toString()).bind(2, to.toString());
            while (st.step()) f(st);
        }

        std::optional<Date> firstDataDate(detail::Database &db) {
            std::optional<Date> first;
            for (const char *sql: {"SELECT MIN(start_date) FROM periods", "SELECT MIN(date) FROM entries"}) {
                auto st = db.prepare(sql);
                if (st.step() && !st.isNull(0)) {
                    const Date d = Date::parse(st.text(0));
                    if (!first || d < *first) first = d;
                }
            }
            return first;
        }

        struct CategoryTotal {
            std::string name;
            Money amount = 0;
        };

        std::map<CategoryId, CategoryTotal> categoryTotals(detail::Database &db, const Date &from, const Date &to) {
            std::map<CategoryId, CategoryTotal> out;
            eachRow(db,
                    std::string("SELECT COALESCE(e.category_id, 0), COALESCE(c.name, 'One-off'), SUM(e.amount) "
                                "FROM entries e LEFT JOIN categories c ON c.id = e.category_id "
                                "WHERE e.date BETWEEN ?1 AND ?2 AND ") + kCounted +
                    " GROUP BY COALESCE(e.category_id, 0), COALESCE(c.name, 'One-off')",
                    from, to, [&](detail::Statement &st) {
                        out[st.integer(0)] = CategoryTotal{st.text(1), st.integer(2)};
                    });
            return out;
        }

        Money spentBetween(detail::Database &db, const Date &from, const Date &to) {
            Money total = 0;
            for (const auto &[id, c]: categoryTotals(db, from, to)) total += c.amount;
            return total;
        }

        struct Past {
            Date from, to; // both included
            int days = 0;
        };

        // The last `limit` closed periods, oldest first.
        std::vector<Past> closedPeriods(const Periods &periods, std::size_t limit) {
            auto history = periods.history(); // newest first
            if (history.size() > limit) history.resize(limit);
            std::vector<Past> out;
            for (auto it = history.rbegin(); it != history.rend(); ++it) {
                if (!it->end) continue;
                out.push_back(Past{it->start, it->end->previousDay(), it->start.daysUntil(*it->end)});
            }
            return out;
        }

        struct Series {
            std::string name;
            std::vector<double> rates; // daily rate in each past period, oldest first
        };

        std::map<CategoryId, Series> categorySeries(detail::Database &db, const std::vector<Past> &past) {
            std::map<CategoryId, Series> out;
            for (std::size_t i = 0; i < past.size(); ++i) {
                for (const auto &[id, c]: categoryTotals(db, past[i].from, past[i].to)) {
                    Series &s = out[id];
                    s.name = c.name;
                    s.rates.resize(past.size(), 0.0);
                    s.rates[i] = static_cast<double>(c.amount) / std::max(1, past[i].days);
                }
            }
            for (auto &[id, s]: out) s.rates.resize(past.size(), 0.0);
            return out;
        }

        double uncertainty(Stage stage) {
            switch (stage) {
                case Stage::Early: return 0.30;
                case Stage::Habits: return 0.20;
                case Stage::Baselines: return 0.12;
                case Stage::Seasonal: return 0.10;
            }
            return 0.30;
        }

        // What the active charge rules post per day over a stretch of days, at the items' default amounts.
        double rulesDaily(detail::Database &db, const Date &from, const Date &to) {
            if (to < from) return 0;
            const Rules rules(db);
            const Items items(db);
            struct R { Rule rule; Money perPosting = 0; };
            std::vector<R> active;
            for (Rule &r: rules.list(Visibility::ActiveOnly)) {
                if (r.kind != RuleKind::Charge) continue;
                Money per = 0;
                for (const RuleItem &ri: r.items) {
                    if (const auto item = items.find(ri.id)) per += item->defaultAmount;
                }
                active.push_back(R{std::move(r), per});
            }
            Money total = 0;
            for (Date d = from; d <= to; d = d.nextDay()) {
                for (const R &r: active) {
                    if (r.rule.appliesOn(d)) total += r.perPosting;
                }
            }
            return static_cast<double>(total) / (from.daysUntil(to) + 1);
        }

        double pct(double now, double then) { return then > 0 ? (now / then - 1.0) * 100.0 : 0.0; }
    } // namespace

    // ======================================================================================
    // Reports
    // ======================================================================================
    DataMaturity Reports::maturity(const Date &today) const {
        DataMaturity m;
        if (const auto first = firstDataDate(db_); first && *first <= today) m.daysOfData = first->daysUntil(today) + 1;
        auto st = db_.prepare("SELECT COUNT(*) FROM periods WHERE end_date IS NOT NULL");
        st.step();
        m.closedPeriods = static_cast<int>(st.integer(0));
        return m;
    }

    Stage Reports::stage(const Date &today) const { return stageFor(maturity(today)); }

    std::vector<DailyMetrics> Reports::dailyMetrics(const Date &from, const Date &to) const {
        std::vector<DailyMetrics> days;
        if (to < from) return days;
        for (Date d = from; d <= to; d = d.nextDay()) {
            DailyMetrics m;
            m.date = d;
            days.push_back(std::move(m));
        }
        const auto at = [&](const std::string &text) -> DailyMetrics & {
            return days[static_cast<std::size_t>(from.daysUntil(Date::parse(text)))];
        };

        eachRow(db_,
                std::string("SELECT e.date, COALESCE(e.category_id, 0), COALESCE(c.name, 'One-off'), SUM(e.amount) "
                            "FROM entries e LEFT JOIN categories c ON c.id = e.category_id "
                            "WHERE e.date BETWEEN ?1 AND ?2 AND ") + kCounted +
                " GROUP BY e.date, COALESCE(e.category_id, 0), COALESCE(c.name, 'One-off')",
                from, to, [&](detail::Statement &st) {
                    DailyMetrics &m = at(st.text(0));
                    m.spent += st.integer(3);
                    m.byCategory.push_back(DayCategory{st.integer(1), st.text(2), st.integer(3)});
                });
        // fee drag: a wallet's fee lines, the fee of a wallet-to-wallet transfer, and the fee of buying from a goal pot
        eachRow(db_,
                "SELECT e.date, SUM(e.amount) FROM entries e WHERE e.date BETWEEN ?1 AND ?2 AND e.kind != 3 AND "
                "(e.fee_for IS NOT NULL OR e.id IN (SELECT fee_entry_id FROM wallet_transfers WHERE fee_entry_id IS NOT NULL)) "
                "GROUP BY e.date",
                from, to, [&](detail::Statement &st) { at(st.text(0)).fees += st.integer(1); });
        eachRow(db_,
                "SELECT date, -SUM(amount) FROM ledger WHERE kind = 9 AND date BETWEEN ?1 AND ?2 GROUP BY date",
                from, to, [&](detail::Statement &st) { at(st.text(0)).fees += st.integer(1); });
        eachRow(db_, "SELECT date, SUM(amount) FROM set_asides WHERE date BETWEEN ?1 AND ?2 GROUP BY date",
                from, to, [&](detail::Statement &st) { at(st.text(0)).earmarked += st.integer(1); });
        eachRow(db_,
                "SELECT date, -SUM(amount) FROM ledger WHERE kind = 5 AND date BETWEEN ?1 AND ?2 GROUP BY date",
                from, to, [&](detail::Statement &st) { at(st.text(0)).goalPurchases += st.integer(1); });
        // real income: not the starting balance, and not savings moved back into earned
        eachRow(db_,
                "SELECT date, SUM(amount) FROM income WHERE date BETWEEN ?1 AND ?2 AND label != 'Starting balance' "
                "AND label NOT LIKE 'From %' GROUP BY date",
                from, to, [&](detail::Statement &st) { at(st.text(0)).income += st.integer(1); });
        return days;
    }

    ReportWindow Reports::currentPayPeriod(const Date &today) const {
        const Periods periods(db_, settings_);
        const auto current = periods.current();
        if (!current) throw Error("There is no open period. Run 'setup' first.");
        return ReportWindow::payPeriod(current->start, current->expectedPayday, today);
    }

    ReportSummary Reports::summarize(const ReportWindow &window, const Date &today) const {
        ReportSummary s;
        s.window = window;
        s.today = today;
        s.maturity = maturity(today);
        s.stage = stageFor(s.maturity);
        s.stageName = stageLabel(s.stage);
        s.days = dailyMetrics(window.from, window.to);

        const Periods periods(db_, settings_);

        // ---- totals, and what has already happened ----
        s.elapsedDays = today < window.from ? 0 : window.from.daysUntil(std::min(window.to, today)) + 1;
        Money spentSoFar = 0;
        std::map<CategoryId, DayCategory> windowCategories;
        std::map<CategoryId, Money> categorySoFar;
        for (std::size_t i = 0; i < s.days.size(); ++i) {
            const DailyMetrics &m = s.days[i];
            s.income += m.income;
            s.spent += m.spent;
            s.fees += m.fees;
            s.earmarked += m.earmarked;
            s.goalPurchases += m.goalPurchases;
            const bool past = static_cast<int>(i) < s.elapsedDays;
            if (past) spentSoFar += m.spent;
            for (const DayCategory &c: m.byCategory) {
                DayCategory &t = windowCategories[c.id];
                t.id = c.id;
                t.name = c.name;
                t.amount += c.amount;
                if (past) categorySoFar[c.id] += c.amount;
            }
        }
        s.net = s.income - s.spent - s.fees;

        // ---- the pace so far, and the priors ----
        const auto first = firstDataDate(db_);
        const double overallDaily = (first && *first <= today && s.maturity.daysOfData > 0)
                                        ? static_cast<double>(spentBetween(db_, *first, today)) / s.maturity.daysOfData
                                        : 0.0;
        s.observedDaily = s.elapsedDays > 0 ? static_cast<double>(spentSoFar) / s.elapsedDays : overallDaily;

        double budgetDaily = 0;
        {
            int periodDays = 30;
            if (const auto cur = periods.current(); cur && cur->expectedPayday && *cur->expectedPayday > cur->start) {
                periodDays = cur->start.daysUntil(*cur->expectedPayday);
            }
            const Categories categories(db_);
            Money budgets = 0;
            for (const Category &c: categories.list()) {
                if (c.budgetAmount) budgets += *c.budgetAmount;
            }
            budgetDaily = static_cast<double>(budgets) / periodDays;
        }
        const double ruleDaily = rulesDaily(db_, window.from, window.to);
        s.priorDaily = std::max(ruleDaily, budgetDaily);

        // ---- history for stages 3 and 4 ----
        std::map<CategoryId, Series> series;
        double baselineTotal = 0;
        if (s.stage >= Stage::Baselines) {
            series = categorySeries(db_, closedPeriods(periods, 12));
            for (const auto &[id, sr]: series) baselineTotal += stats::ewma(sr.rates);
        }

        // ---- the model of the stage ----
        switch (s.stage) {
            case Stage::Early:
            case Stage::Habits: {
                const double weeks = s.maturity.daysOfData / 7.0;
                s.shrinkageWeight = s.priorDaily > 0 ? stats::shrinkageWeight(weeks) : 1.0; // no prior: trust what you spent
                s.expectedDaily = stats::blend(s.shrinkageWeight, s.observedDaily, s.priorDaily);
                break;
            }
            case Stage::Baselines:
                s.expectedDaily = baselineTotal;
                break;
            case Stage::Seasonal: {
                SeasonalView v;
                v.recentBaselineDaily = baselineTotal;
                const Date priorFrom = window.from.addMonths(-12);
                const Date priorTo = window.to.addMonths(-12);
                const Date refFrom = priorTo.addDays(-364);
                if (first && *first <= priorFrom && priorFrom <= priorTo) {
                    const double windowRate = static_cast<double>(spentBetween(db_, priorFrom, priorTo)) /
                                              (priorFrom.daysUntil(priorTo) + 1);
                    const Date from = std::max(refFrom, *first);
                    const int refDays = from.daysUntil(priorTo) + 1;
                    if (refDays >= 60) {
                        const double refRate = static_cast<double>(spentBetween(db_, from, priorTo)) / refDays;
                        v.priorYearAvailable = windowRate > 0 || refRate > 0;
                        v.priorYearDaily = windowRate;
                        v.seasonalIndex = refRate > 0 ? std::clamp(windowRate / refRate, 0.5, 2.0) : 1.0;
                    }
                }
                s.expectedDaily = baselineTotal * v.seasonalIndex;
                v.vsBaselinePct = pct(s.observedDaily, baselineTotal);
                v.vsPriorYearPct = pct(s.observedDaily, v.priorYearDaily);
                s.seasonal = v;
                break;
            }
        }
        const int remainingDays = std::max(0, window.days() - s.elapsedDays);
        s.projectedSpend = spentSoFar + static_cast<Money>(std::llround(s.expectedDaily * remainingDays));

        // ---- categories ----
        for (const auto &[id, c]: windowCategories) {
            CategoryRow row;
            row.id = id;
            row.name = c.name;
            row.spent = c.amount;
            row.dailyRate = s.elapsedDays > 0 ? static_cast<double>(categorySoFar[id]) / s.elapsedDays : 0.0;
            s.categories.push_back(std::move(row));
        }
        if (s.stage >= Stage::Baselines) {
            for (const auto &[id, sr]: series) { // categories you used to spend on but have not in this window
                const bool present = std::ranges::any_of(s.categories, [&](const CategoryRow &r) { return r.id == id; });
                if (!present && stats::ewma(sr.rates) > 0) {
                    CategoryRow row;
                    row.id = id;
                    row.name = sr.name;
                    s.categories.push_back(std::move(row));
                }
            }
            for (CategoryRow &row: s.categories) {
                const auto found = series.find(row.id);
                if (found == series.end()) continue;
                row.baselineDaily = stats::ewma(found->second.rates);
                row.robustZ = stats::robustZ(row.dailyRate, found->second.rates);
                if (s.elapsedDays >= 3) { // fewer days in the window than that say little about a rate
                    row.unusual = stats::isOutlier(*row.robustZ);
                    row.above = row.dailyRate > stats::median(found->second.rates);
                }
            }
        }
        std::ranges::sort(s.categories, [](const CategoryRow &a, const CategoryRow &b) { return a.spent > b.spent; });

        // ---- habits (stage 2 and up) ----
        if (s.stage >= Stage::Habits && first && *first <= today) {
            HabitSignals h;
            const auto metrics = dailyMetrics(*first, today);
            const auto at = [&](const Date &d) -> const DailyMetrics & {
                return metrics[static_cast<std::size_t>(first->daysUntil(d))];
            };
            Money weekend = 0, weekday = 0;
            int weekendDays = 0, weekdayDays = 0;
            for (const DailyMetrics &m: metrics) {
                const bool isWeekend = m.date.weekday() == Weekday::Sat || m.date.weekday() == Weekday::Sun;
                (isWeekend ? weekend : weekday) += m.spent;
                ++(isWeekend ? weekendDays : weekdayDays);
            }
            h.weekendDaily = weekendDays ? static_cast<double>(weekend) / weekendDays : 0.0;
            h.weekdayDaily = weekdayDays ? static_cast<double>(weekday) / weekdayDays : 0.0;
            h.weekendRatio = h.weekdayDaily > 0 ? h.weekendDaily / h.weekdayDaily : 0.0;

            // days 1-5 of each pay period against the whole period
            std::vector<Past> all;
            for (const Past &p: closedPeriods(periods, 1000)) all.push_back(p);
            if (const auto cur = periods.current()) all.push_back(Past{cur->start, today, 0});
            Money early = 0, total = 0;
            int earlyDays = 0, totalDays = 0;
            for (const Past &p: all) {
                const Date lo = std::max(p.from, *first);
                const Date hi = std::min(p.to, today);
                for (Date d = lo; d <= hi; d = d.nextDay()) {
                    const bool inWindow = p.from.daysUntil(d) < 5;
                    total += at(d).spent;
                    ++totalDays;
                    if (inWindow) {
                        early += at(d).spent;
                        ++earlyDays;
                    }
                }
            }
            if (total > 0 && totalDays > 0 && earlyDays > 0) {
                h.paydayWindowShare = static_cast<double>(early) / total;
                const double even = static_cast<double>(earlyDays) / totalDays;
                h.paydayWindowRatio = even > 0 ? h.paydayWindowShare / even : 0.0;
            }

            // how far you were from what the rules posted: edits and skips
            {
                auto st = db_.prepare("SELECT COUNT(*), COALESCE(SUM(amount - original_amount), 0) FROM entries "
                                      "WHERE kind = 1 AND original_amount IS NOT NULL AND date BETWEEN ?1 AND ?2");
                st.bind(1, first->toString()).bind(2, today.toString());
                st.step();
                h.editedEntries = static_cast<int>(st.integer(0));
                h.editedDelta = st.integer(1);
            }
            {
                auto st = db_.prepare("SELECT COUNT(*), COALESCE(SUM(amount), 0) FROM entries "
                                      "WHERE kind = 3 AND date BETWEEN ?1 AND ?2");
                st.bind(1, first->toString()).bind(2, today.toString());
                st.step();
                h.skippedEntries = static_cast<int>(st.integer(0));
                h.skippedAmount = st.integer(1);
            }
            Money posted = 0;
            {
                auto st = db_.prepare("SELECT COALESCE(SUM(COALESCE(original_amount, amount)), 0) FROM entries "
                                      "WHERE rule_id IS NOT NULL AND kind IN (0, 1, 3) AND date BETWEEN ?1 AND ?2");
                st.bind(1, first->toString()).bind(2, today.toString());
                st.step();
                posted = st.integer(0);
            }
            h.ruleVariancePct = posted > 0 ? (std::abs(static_cast<double>(h.editedDelta)) + h.skippedAmount) * 100.0 / posted
                                           : 0.0;
            s.habits = h;
        }

        // ---- what this stage may say ----
        switch (s.stage) {
            case Stage::Early:
                s.stageNote = "Early Pace: under two weeks of data or no closed pay period yet, so this is your run-rate "
                              "blended with your rules and budgets. No habits are claimed until there is more to go on.";
                break;
            case Stage::Habits:
                s.stageNote = "Habit Signals: a few weeks of data. Your pace is blended with your rules and budgets, "
                              "and early habit patterns are shown, not yet treated as normal.";
                break;
            case Stage::Baselines:
                s.stageNote = "Baselines: three or more closed periods. Each category has a baseline (recent periods "
                              "count most) and unusual spending is flagged against your own history.";
                break;
            case Stage::Seasonal:
                s.stageNote = "Seasonal: a year or more of data. Baselines are adjusted for the time of year and compared "
                              "with the same dates last year.";
                break;
        }
        for (const CategoryRow &r: s.categories) {
            if (!r.unusual) continue;
            char buf[160];
            std::snprintf(buf, sizeof buf, "%s is unusually %s: %.0f a day against a usual %.0f (robust z %.1f).",
                          r.name.c_str(), r.above ? "high" : "low", r.dailyRate, r.baselineDaily.value_or(0), *r.robustZ);
            s.notes.emplace_back(buf);
        }
        if (s.fees > 0 && s.spent + s.fees > 0) {
            char buf[120];
            std::snprintf(buf, sizeof buf, "Fees cost %lld in this window (%.1f%% on top of spending).",
                          static_cast<long long>(s.fees), s.spent > 0 ? s.fees * 100.0 / s.spent : 0.0);
            s.notes.emplace_back(buf);
        }
        if (s.earmarked > 0) {
            s.notes.push_back("KES " + formatMoney(s.earmarked) + " was set aside for savings pots. It is not counted as spending.");
        }
        return s;
    }

    // ======================================================================================
    // target calculator
    // ======================================================================================
    struct Reports::Outlook {
        Money income = 0;          // per month
        Money committedRules = 0;
        Money variable = 0;
        Stage stage = Stage::Early;
    };

    Reports::Outlook Reports::outlook(const Date &today) const {
        Outlook o;
        const Periods periods(db_, settings_);
        const Income income(db_, settings_);
        constexpr double month = stats::kDaysPerMonth;

        o.committedRules = static_cast<Money>(std::llround(rulesDaily(db_, today, today.addDays(364)) * month));

        double periodDays = month;
        if (const auto cur = periods.current(); cur && cur->expectedPayday && *cur->expectedPayday > cur->start) {
            periodDays = cur->start.daysUntil(*cur->expectedPayday);
        }
        double monthly = 0;
        if (settings_.incomeMode() == IncomeMode::Regular) {
            if (const auto pay = income.payOn(today)) monthly += *pay * month / periodDays;
            for (const IncomeSource &src: income.sources()) {
                switch (src.frequency) {
                    case Frequency::WithPay: monthly += src.usualAmount * month / periodDays; break;
                    case Frequency::Monthly: monthly += static_cast<double>(src.usualAmount); break;
                    case Frequency::Quarterly: monthly += src.usualAmount / 3.0; break;
                    case Frequency::Yearly: monthly += src.usualAmount / 12.0; break;
                    case Frequency::OneOff: break;
                }
            }
        } else if (const auto first = firstDataDate(db_)) { // no payday: what actually arrived over the last 90 days
            const Date from = std::max(*first, today.addDays(-89));
            if (from <= today) {
                Money total = 0;
                for (const DailyMetrics &m: dailyMetrics(from, today)) total += m.income;
                monthly = static_cast<double>(total) / (from.daysUntil(today) + 1) * month;
            }
        }
        o.income = static_cast<Money>(std::llround(monthly));

        const ReportSummary look = summarize(ReportWindow::custom(today, today.addDays(29)), today);
        o.stage = look.stage;
        o.variable = std::max<Money>(0, static_cast<Money>(std::llround(look.expectedDaily * month)) - o.committedRules);
        return o;
    }

    TargetPlan Reports::planTarget(const TargetInput &in, const Date &today) const {
        constexpr double month = stats::kDaysPerMonth;
        const Outlook o = outlook(today);
        const double u = uncertainty(o.stage);

        TargetPlan p;
        p.label = in.label;
        p.target = in.target;
        p.saved = in.saved;
        p.remaining = std::max<Money>(0, in.target - in.saved);
        p.deadline = in.deadline;
        p.stage = o.stage;
        p.income = o.income;
        p.committedRules = o.committedRules;
        p.expectedVariable = o.variable;
        p.essentialsFloor = in.essentialsFloorMonthly.value_or(o.committedRules + o.variable / 2); // half of the variable spend counts as essential
        const auto velocity = [&](double variableFactor) {
            return o.income - o.committedRules - static_cast<Money>(std::llround(o.variable * variableFactor));
        };
        p.velocityExpected = velocity(1.0);
        p.velocityOptimistic = velocity(1.0 - u);
        p.velocityConservative = velocity(1.0 + u);

        const auto eta = [&](Money v) -> std::optional<double> {
            if (p.remaining == 0) return 0.0;
            if (v <= 0) return std::nullopt;
            return static_cast<double>(p.remaining) / static_cast<double>(v);
        };
        p.etaMonthsExpected = eta(p.velocityExpected);
        p.etaMonthsOptimistic = eta(p.velocityOptimistic);
        p.etaMonthsConservative = eta(p.velocityConservative);
        if (p.etaMonthsExpected) p.etaDateExpected = today.addDays(static_cast<int>(std::ceil(*p.etaMonthsExpected * month)));

        if (p.remaining == 0) {
            p.warnings.push_back("Nothing is left to save for this target.");
            return p;
        }
        if (p.velocityExpected <= 0) {
            p.warnings.push_back("At this pace nothing is left to save: income does not cover your rules and expected "
                                 "spending (KES " + formatMoney(p.velocityExpected) + " a month).");
        }
        if (in.deadline) {
            const int daysLeft = today.daysUntil(*in.deadline);
            if (daysLeft <= 0) {
                p.meetsDeadline = false;
                p.warnings.push_back("The deadline (" + in.deadline->toString() + ") has already passed.");
            } else {
                const double monthsLeft = daysLeft / month;
                const Money required = static_cast<Money>(std::ceil(static_cast<double>(p.remaining) / monthsLeft));
                p.requiredPerMonth = required;
                p.meetsDeadline = p.etaMonthsExpected && *p.etaMonthsExpected <= monthsLeft;
                if (!p.meetsDeadline) {
                    p.warnings.push_back("It needs KES " + formatMoney(required) + " a month to be ready by " +
                                         in.deadline->toString() + ", but you save about KES " +
                                         formatMoney(p.velocityExpected) + " a month" +
                                         (p.etaDateExpected ? ", which gets there around " + p.etaDateExpected->toString()
                                                            : std::string(", which never gets there")) + ".");
                } else if (!p.etaMonthsConservative || *p.etaMonthsConservative > monthsLeft) {
                    p.warnings.push_back("You are on track at the expected pace, but not if spending runs higher than expected.");
                }
                const Money living = p.income - required; // what is left for everything else if you save that much
                if (living < p.essentialsFloor) {
                    p.breachesFloor = true;
                    p.floorBreachBy = p.essentialsFloor - living;
                    p.warnings.push_back("Saving KES " + formatMoney(required) + " a month would leave KES " +
                                         formatMoney(living) + " for living, KES " + formatMoney(p.floorBreachBy) +
                                         " below your essentials floor of KES " + formatMoney(p.essentialsFloor) + ".");
                }
            }
        }
        return p;
    }

    TargetPlan Reports::planGoal(GoalId id, const Date &today, std::optional<Date> deadline,
                                 std::optional<Money> essentialsFloor) const {
        const Goals goals(db_, settings_);
        const auto goal = goals.find(id);
        if (!goal) throw Error("No goal with id " + std::to_string(id) + ".");
        TargetInput in;
        in.label = goal->name;
        in.target = goal->amount;
        in.saved = goal->amount;
        for (const GoalStatus &s: goals.statuses(today)) {
            if (s.goal.id == id) in.saved = goal->amount - s.shortBy; // what the goal already has (its pot, or its share)
        }
        in.deadline = deadline ? deadline : goal->expiryDate ? goal->expiryDate : goal->dueDate;
        in.essentialsFloorMonthly = essentialsFloor;
        return planTarget(in, today);
    }

    TargetPlan Reports::planFund(FundId id, const Date &today, std::optional<Date> deadline,
                                 std::optional<Money> essentialsFloor) const {
        const Goals goals(db_, settings_);
        for (const Fund &f: goals.funds()) {
            if (f.id != id) continue;
            return planTarget(TargetInput{f.name, f.target, std::max<Money>(f.balance, 0), deadline ? deadline : f.targetDate,
                                          essentialsFloor}, today);
        }
        throw Error("No fund with id " + std::to_string(id) + ".");
    }

    TargetPlan Reports::planCustom(Money amount, std::optional<Date> deadline, const Date &today,
                                   std::optional<Money> essentialsFloor) const {
        if (amount <= 0) throw Error("The amount must be more than 0.");
        return planTarget(TargetInput{"Custom target", amount, 0, deadline, essentialsFloor}, today);
    }

    // ======================================================================================
    // JSON (a tiny writer: no dependencies)
    // ======================================================================================
    namespace {
        class Json {
        public:
            void object() { open('{'); }
            void endObject() { close('}'); }
            void array() { open('['); }
            void endArray() { close(']'); }

            Json &key(std::string_view k) {
                sep();
                quote(k);
                out_ += ':';
                afterKey_ = true;
                return *this;
            }

            void value(std::string_view v) { sep(); quote(v); }
            void value(const char *v) { value(std::string_view(v)); }
            void value(bool v) { sep(); out_ += v ? "true" : "false"; }
            void value(long long v) { sep(); out_ += std::to_string(v); }
            void value(int v) { value(static_cast<long long>(v)); }
            void value(double v) {
                sep();
                char buf[48];
                std::snprintf(buf, sizeof buf, "%.4f", v);
                out_ += buf;
            }
            void null() { sep(); out_ += "null"; }

            template<class T>
            void optional(const std::optional<T> &v) {
                if (v) value(*v); else null();
            }

            [[nodiscard]] std::string str() const { return out_; }

        private:
            void sep() {
                if (afterKey_) { afterKey_ = false; return; }
                if (!first_.empty()) {
                    if (!first_.back()) out_ += ',';
                    first_.back() = false;
                }
            }
            void open(char c) { sep(); out_ += c; first_.push_back(true); }
            void close(char c) { out_ += c; first_.pop_back(); }
            void quote(std::string_view s) {
                out_ += '"';
                for (const char c: s) {
                    switch (c) {
                        case '"': out_ += "\\\""; break;
                        case '\\': out_ += "\\\\"; break;
                        case '\n': out_ += "\\n"; break;
                        case '\r': out_ += "\\r"; break;
                        case '\t': out_ += "\\t"; break;
                        default:
                            if (static_cast<unsigned char>(c) < 0x20) {
                                char buf[8];
                                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                                out_ += buf;
                            } else {
                                out_ += c;
                            }
                    }
                }
                out_ += '"';
            }

            std::string out_;
            std::vector<bool> first_;
            bool afterKey_ = false;
        };

        std::optional<std::string> dateText(const std::optional<Date> &d) {
            if (!d) return std::nullopt;
            return d->toString();
        }
    } // namespace

    std::string toJson(const ReportSummary &s) {
        Json j;
        j.object();
        j.key("window").object();
        j.key("kind").value(s.window.title());
        j.key("from").value(s.window.from.toString());
        j.key("to").value(s.window.to.toString());
        j.key("days").value(s.window.days());
        j.endObject();
        j.key("today").value(s.today.toString());
        j.key("stage").object();
        j.key("number").value(static_cast<int>(s.stage));
        j.key("name").value(s.stageName);
        j.key("note").value(s.stageNote);
        j.key("daysOfData").value(s.maturity.daysOfData);
        j.key("closedPeriods").value(s.maturity.closedPeriods);
        j.endObject();
        j.key("totals").object();
        j.key("income").value(static_cast<long long>(s.income));
        j.key("spent").value(static_cast<long long>(s.spent));
        j.key("fees").value(static_cast<long long>(s.fees));
        j.key("earmarked").value(static_cast<long long>(s.earmarked));
        j.key("goalPurchases").value(static_cast<long long>(s.goalPurchases));
        j.key("net").value(static_cast<long long>(s.net));
        j.endObject();
        j.key("pace").object();
        j.key("elapsedDays").value(s.elapsedDays);
        j.key("observedDaily").value(s.observedDaily);
        j.key("priorDaily").value(s.priorDaily);
        j.key("shrinkageWeight").value(s.shrinkageWeight);
        j.key("expectedDaily").value(s.expectedDaily);
        j.key("projectedSpend").value(static_cast<long long>(s.projectedSpend));
        j.endObject();
        j.key("categories").array();
        for (const CategoryRow &c: s.categories) {
            j.object();
            j.key("name").value(c.name);
            j.key("spent").value(static_cast<long long>(c.spent));
            j.key("dailyRate").value(c.dailyRate);
            j.key("baselineDaily"); j.optional(c.baselineDaily);
            j.key("robustZ"); j.optional(c.robustZ);
            j.key("unusual").value(c.unusual);
            j.endObject();
        }
        j.endArray();
        j.key("habits");
        if (s.habits) {
            const HabitSignals &h = *s.habits;
            j.object();
            j.key("paydayWindowShare").value(h.paydayWindowShare);
            j.key("paydayWindowRatio").value(h.paydayWindowRatio);
            j.key("weekendDaily").value(h.weekendDaily);
            j.key("weekdayDaily").value(h.weekdayDaily);
            j.key("weekendRatio").value(h.weekendRatio);
            j.key("editedEntries").value(h.editedEntries);
            j.key("editedDelta").value(static_cast<long long>(h.editedDelta));
            j.key("skippedEntries").value(h.skippedEntries);
            j.key("skippedAmount").value(static_cast<long long>(h.skippedAmount));
            j.key("ruleVariancePct").value(h.ruleVariancePct);
            j.endObject();
        } else {
            j.null();
        }
        j.key("seasonal");
        if (s.seasonal) {
            j.object();
            j.key("priorYearAvailable").value(s.seasonal->priorYearAvailable);
            j.key("recentBaselineDaily").value(s.seasonal->recentBaselineDaily);
            j.key("priorYearDaily").value(s.seasonal->priorYearDaily);
            j.key("seasonalIndex").value(s.seasonal->seasonalIndex);
            j.key("vsBaselinePct").value(s.seasonal->vsBaselinePct);
            j.key("vsPriorYearPct").value(s.seasonal->vsPriorYearPct);
            j.endObject();
        } else {
            j.null();
        }
        j.key("notes").array();
        for (const std::string &n: s.notes) j.value(n);
        j.endArray();
        j.endObject();
        return j.str();
    }

    std::string toJson(const TargetPlan &p) {
        Json j;
        j.object();
        j.key("label").value(p.label);
        j.key("target").value(static_cast<long long>(p.target));
        j.key("saved").value(static_cast<long long>(p.saved));
        j.key("remaining").value(static_cast<long long>(p.remaining));
        j.key("deadline"); j.optional(dateText(p.deadline));
        j.key("stage").value(static_cast<int>(p.stage));
        j.key("monthly").object();
        j.key("income").value(static_cast<long long>(p.income));
        j.key("committedRules").value(static_cast<long long>(p.committedRules));
        j.key("expectedVariable").value(static_cast<long long>(p.expectedVariable));
        j.key("essentialsFloor").value(static_cast<long long>(p.essentialsFloor));
        j.key("velocityExpected").value(static_cast<long long>(p.velocityExpected));
        j.key("velocityOptimistic").value(static_cast<long long>(p.velocityOptimistic));
        j.key("velocityConservative").value(static_cast<long long>(p.velocityConservative));
        j.endObject();
        j.key("etaMonths").object();
        j.key("expected"); j.optional(p.etaMonthsExpected);
        j.key("optimistic"); j.optional(p.etaMonthsOptimistic);
        j.key("conservative"); j.optional(p.etaMonthsConservative);
        j.endObject();
        j.key("etaDateExpected"); j.optional(dateText(p.etaDateExpected));
        j.key("requiredPerMonth");
        if (p.requiredPerMonth) j.value(static_cast<long long>(*p.requiredPerMonth)); else j.null();
        j.key("meetsDeadline").value(p.meetsDeadline);
        j.key("breachesFloor").value(p.breachesFloor);
        j.key("floorBreachBy").value(static_cast<long long>(p.floorBreachBy));
        j.key("warnings").array();
        for (const std::string &w: p.warnings) j.value(w);
        j.endArray();
        j.endObject();
        return j.str();
    }
} // namespace pesa