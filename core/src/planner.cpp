//
// Created by lee on 12/3/26.
//
// FTracker/core/src/planner.cpp
#include <pesa/planner.h>

#include <pesa/periods.h>
#include <pesa/rules.h>

#include "corrections_sql.h"
#include "db.h"

#include <algorithm>
#include <vector>

namespace pesa {
    namespace {
        constexpr int kFallbackDays = 30;

        // Same test the daily job uses before it posts an item: the item and its category are usable
        // and not past their last day, and nothing from that item is on that date yet.
        bool wouldPost(detail::Database &db, const Date &date, ItemId item) {
            auto st = db.prepare(
                "SELECT 1 FROM items i JOIN categories c ON c.id = i.category_id "
                "WHERE i.id = ?1 AND i.is_deleted = 0 AND i.is_active = 1 "
                "AND c.is_deleted = 0 AND c.is_active = 1 "
                "AND (i.expires_on IS NULL OR i.expires_on >= ?2) AND (c.expires_on IS NULL OR c.expires_on >= ?2) "
                "AND NOT EXISTS (SELECT 1 FROM entries e WHERE e.date = ?2 AND e.item_id = i.id)");
            st.bind(1, item).bind(2, date.toString());
            return st.step();
        }

        bool dayAlreadyPosted(detail::Database &db, const Date &date) {
            auto st = db.prepare("SELECT 1 FROM days WHERE date = ? AND calculated = 1");
            st.bind(1, date.toString());
            return st.step();
        }

        // What the daily job WILL post from `from` to `to`, worked out the way the job works it out.
        Money scheduledPostings(detail::Database &db, const Settings &settings, const Date &today, const Date &to) {
            if (!settings.autoPostEnabled()) return 0;   // nothing will post by itself
            const std::vector<Rule> rules = Rules(db).list(Visibility::ActiveOnly);
            const bool todayDone = dayAlreadyPosted(db, today);

            Money total = 0;
            for (Date day = today; day <= to; day = day.nextDay()) {
                if (day == today && todayDone) continue;   // already in earned remaining
                std::vector<ItemId> seen;                   // an item posts once a day, even in two rules
                for (const Rule &rule: rules) {
                    if (rule.kind != RuleKind::Charge || !rule.appliesOn(day)) continue;
                    for (const RuleItem &item: rule.items) {
                        if (std::ranges::find(seen, item.id) != seen.end()) continue;
                        seen.push_back(item.id);
                        if (!wouldPost(db, day, item.id)) continue;
                        if (detail::activeSkip(db, day, item.id)) continue;   // a skip leaves a grey row
                        total += detail::postAmount(db, day, item.id);
                    }
                }
            }
            return total;
        }

        // Entries you dated after today (and inside the window) that are paid from earned.
        Money plannedEntries(detail::Database &db, const Date &today, const Date &to) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM entries "
                                 "WHERE date > ?1 AND date <= ?2 AND funded_from = 0 AND kind != 3");
            st.bind(1, today.toString()).bind(2, to.toString());
            st.step();
            return st.integer(0);
        }

        // Goals still to buy whose date is inside the window (or already passed), paid from earned.
        Money goalsDue(detail::Database &db, const Date &to) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM goals "
                                 "WHERE is_deleted = 0 AND bought_on IS NULL AND donated = 0 AND funded_from = 0 "
                                 "AND due_date IS NOT NULL AND due_date <= ?1");
            st.bind(1, to.toString());
            st.step();
            return st.integer(0);
        }

        Money spentOnDay(detail::Database &db, const Date &day) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM entries "
                                 "WHERE date = ? AND funded_from = 0 AND kind != 3");
            st.bind(1, day.toString());
            st.step();
            return st.integer(0);
        }
    } // namespace

    Money SafeToSpend::pick(Horizon horizon) const {
        switch (horizon) {
            case Horizon::Day: return perDay;
            case Horizon::Week: return perWeek;
            case Horizon::Period: return perPeriod;
        }
        return perDay;
    }

    SafeToSpend Planner::safeToSpend(const Date &today) const {
        const Periods periods(db_, settings_);
        const PeriodSummary summary = periods.summary(today);   // throws when there is no open period

        SafeToSpend s;
        s.earnedRemaining = summary.earnedRemaining();
        s.spentToday = spentOnDay(db_, today);

        const bool regular = settings_.incomeMode() == IncomeMode::Regular;
        const std::optional<Date> payday = regular ? summary.period.expectedPayday : std::nullopt;
        if (payday && *payday > today) {
            s.windowEnd = payday->previousDay();       // an entry dated on payday is the next period's
            s.days = today.daysUntil(*payday);
        } else {
            s.fixedWindow = true;
            s.late = payday.has_value();               // there is a payday, and it has passed
            s.windowEnd = today.addDays(kFallbackDays - 1);
            s.days = kFallbackDays;
        }

        s.committedRules = scheduledPostings(db_, settings_, today, s.windowEnd);
        s.committedEntries = plannedEntries(db_, today, s.windowEnd);
        s.committedGoals = goalsDue(db_, s.windowEnd);
        s.committed = s.committedRules + s.committedEntries + s.committedGoals;

        const Money free = s.earnedRemaining - s.committed;
        const Money pool = std::max<Money>(free, 0);
        s.overBy = std::max<Money>(-free, 0);
        s.perPeriod = pool;
        s.perDay = pool / s.days;                      // whole KES, rounded down: never promise more than there is
        s.perWeek = s.perDay * std::min(7, s.days);
        return s;
    }
} // namespace pesa
