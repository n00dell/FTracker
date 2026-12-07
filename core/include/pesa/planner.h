// FTracker/core/include/pesa/planner.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/settings.h>

namespace pesa {
    // How much of your earned money you can spend without running short before payday.
    //
    //   free pool = earned remaining - what is already committed up to the end of the window
    //
    // The window is "today up to the day before payday" (an entry dated ON payday belongs to the next
    // period). With irregular income, or when the payday has already passed, there is no countdown,
    // so the window is a fixed 30 days instead (`fixedWindow` is true).
    //
    // Per day is a fair share of the pool (pool / days). Per week is 7 of those days (fewer if the
    // window is shorter). "Whole period" is the pool itself. Nothing is ever negative: if what is
    // committed is more than you have, the pool is 0 and `overBy` says by how much.
    struct SafeToSpend {
        Money earnedRemaining = 0;   // what is left now (can be negative)
        Money committed = 0;         // everything below added up
        Money committedRules = 0;    //   rule postings that have not posted yet (skips respected)
        Money committedEntries = 0;  //   entries you dated later in the window, paid from earned
        Money committedGoals = 0;    //   goals due in the window, paid from earned
        Money spentToday = 0;        // earned spending dated today so far (already out of earned remaining)
        Date windowEnd;              // the last day the window covers
        int days = 0;                // days in the window, today included
        bool fixedWindow = false;    // no payday countdown: a fixed 30 days
        bool late = false;           // fixedWindow because the payday has passed
        Money overBy = 0;            // how far committed spending exceeds what is left (0 when fine)
        Money perDay = 0;
        Money perWeek = 0;
        Money perPeriod = 0;         // the whole free pool

        [[nodiscard]] Money pick(Horizon horizon) const;
    };

    // Created and owned by Pesa. Use it through app.planner(). It only reads: it never changes data.
    class Planner {
    public:
        Planner(detail::Database &db, const Settings &settings) noexcept : db_(db), settings_(settings) {
        }

        // Throws if there is no open period (run setup first).
        // Run the daily job first (Pesa does this on launch) so days that are due are already posted.
        [[nodiscard]] SafeToSpend safeToSpend(const Date &today) const;

    private:
        detail::Database &db_;
        const Settings &settings_;
    };
} // namespace pesa
