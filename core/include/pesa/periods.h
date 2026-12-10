// FTracker/core/include/pesa/periods.h
#pragma once

#include <pesa/common.h>
#include <pesa/corrections.h>   // Mode: preview first, then apply
#include <pesa/date.h>
#include <pesa/settings.h>
#include <pesa/income.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {
    // A period runs from one "I got paid" to the next: start <= date < end.
    // An entry dated on the pay day belongs to the NEW period, so the leftover of the old
    // one is exactly "income minus earned spending before that day".
    struct Period {
        PeriodId id = 0;
        Date start;
        std::optional<Date> end; // empty = the open period
        std::optional<Date> expectedPayday; // an estimate; empty for irregular income
        std::optional<Money> remainder; // set when it closed (can be negative)

        [[nodiscard]] bool isOpen() const { return !end.has_value(); }
    };

    struct IncomeLine {
        IncomeId id = 0;
        PeriodId periodId = 0;
        Date date;
        std::string label;
        Money amount = 0;
    };

    struct PeriodSummary {
        Period period;
        Money income = 0;
        Money spentFromEarned = 0; // entries paid from earned, up to today
        Money spentFromSavings = 0;
        std::optional<int> daysLate; // payday has passed and no pay was recorded

        // Earned remaining = income entries minus entries funded from earned (can be negative).
        [[nodiscard]] Money earnedRemaining() const { return income - spentFromEarned; }
    };

    struct PaidOptions {
        Date paidOn; // the day pay arrived (an earlier day is fine)
        std::optional<Money> amount; // what arrived; empty = the expected pay
        std::optional<Date> nextPayday; // empty = same day next month (regular only)
        std::optional<PotId> leftoverPot; // empty = Main savings
        bool automatic = false;
        std::optional<PotId> wallet; // the wallet the pay goes into; empty = the default wallet
    };

    struct PaidResult {
        Date paidOn;
        Date periodStart; // the period that was closed
        Money pay = 0; // added to the new period
        Money remainder = 0; // income minus earned spending (can be negative)
        Money movedToSavings = 0; // the remainder when it is above 0
        Money shortfall = 0; // how far below 0 it ended (nothing is taken from savings)
        Money               settledFromSavings = 0;   // the shortfall, when it was taken from Main savings
        Money               carriedForward = 0;       // the shortfall, when it became the new period's first expense
        std::string leftoverPot; // the pot's name when something was moved
        std::optional<Date> nextPayday;
        std::vector<PaidExtra> withPay;           // "with my pay" income added to the new period
        int incomeMoved = 0;                      // income lines dated on or after the pay day that moved into the new period
    };

    // What moving a period's start date did (or, in a preview, would do).
    struct PeriodMove {
        Date oldStart;
        Date newStart;
        int entries = 0;                          // earned-funded entries that now belong to the other period
        Money entriesTotal = 0;                   // their sum
        int incomeLines = 0;                      // income lines that changed period
        std::optional<Money> earlierBefore;       // the earlier period's leftover before ...
        std::optional<Money> earlierAfter;        // ... and after (empty when there is no earlier period)
    };

    struct AutoCoverResult {
        int   entries = 0;        // entries switched to Main savings
        Money total = 0;
        Money savingsAfter = 0;   // Main savings afterwards: below 0 is a warning
    };

    // What undoing "I got paid" reversed (or would reverse, in a preview).
    struct UndoPaidResult {
        Date paidOn;                    // the pay day that was undone
        Date periodStart;               // the period that is open again
        Money payRemoved = 0;           // pay and "with my pay" income taken out of the new period
        Money remainderReversed = 0;    // + was taken back out of savings, - was put back into savings
        int potLinesRemoved = 0;        // "with my pay" money that had gone into a pot
        bool carriedForwardRemoved = false;   // the "Overspent last period" entry
        int addedSinceKept = 0;         // income or savings moves you made since, now counted in the old period
    };

    // Created and owned by Pesa. Use it through app.periods().
    class Periods {
    public:
        Periods(detail::Database &db, const Settings &settings) noexcept : db_(db), settings_(settings) {
        }

        // Opens the first period if there is none (returns true if it did). A starting
        // balance becomes the first income line ("Starting balance").
        bool ensureOpen(const Date &today, Money startingBalance = 0);

        void setExpectedPayday(std::optional<Date> payday);

        [[nodiscard]] std::optional<Period> current() const;

        [[nodiscard]] std::vector<Period> history() const; // closed periods, newest first
        [[nodiscard]] PeriodSummary summary(const Date &today) const;

        // Money that arrived outside pay (a gift, a project payment).
        // `wallet` empty = the default wallet.
        IncomeId addIncome(const Date &date, std::string_view label, Money amount,
                           std::optional<PotId> wallet = std::nullopt);

        [[nodiscard]] std::vector<IncomeLine> income() const; // the open period's income

        // "I got paid". Closes the period, moves a positive leftover into a pot at once,
        // and opens the next period with the pay as its first income.
        PaidResult markPaid(const PaidOptions &options);

        // On launch: closes every period whose expected payday has passed (regular income
        // with auto-pay on). Each is closed on its expected payday, even if you open the
        // app days later. Nothing happens otherwise.
        std::vector<PaidResult> autoPayIfDue(const Date &today);

        // When auto-cover is on and earned is below zero, pays the NEWEST spending of this period
        // from Main savings until earned is back at 0 or above. Does nothing otherwise.
        AutoCoverResult autoCoverIfNeeded(const Date& today);

        // Moves the START of the open period to another day (you pressed "I got paid" late, or on the wrong day).
        // The earlier period's end moves with it, so the days in between change owner: entries follow their dates,
        // income lines are re-sorted by date, and the earlier period's leftover is worked out again (a leftover that
        // already went to savings is corrected). The first period has nothing before it, so it can only start earlier.
        // Call it with Mode::Preview first to see the effect.
        PeriodMove movePeriodStart(const Date &newStart, const Date &today, Mode mode = Mode::Apply);

        // Reverses the LATEST "I got paid" (by hand or by auto-pay): the new period is removed, the old one
        // is open again, the leftover goes back out of savings. Money you added since stays and counts in the
        // reopened period. Refused when there is nothing Pesa can safely undo. Call with Mode::Preview first.
        UndoPaidResult undoLastPaid(Mode mode = Mode::Apply);

        // "Salary delayed": moves the expected payday. Must be after today.
        void delayPayday(const Date &newPayday, const Date &today);

        // The same day next month, based on the payday that was expected.
        [[nodiscard]] Date estimateNextPayday(const Date &paidOn) const;

    private:
        [[nodiscard]] Period requireCurrent() const;

        detail::Database &db_;
        const Settings &settings_;
    };
} // namespace pesa