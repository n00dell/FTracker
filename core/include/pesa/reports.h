// FTracker/core/include/pesa/reports.h
// Reports: what you spent over a window, what is normal for you, and how long a target will take.
//
// The engine looks at how much history exists (its "stage") and only claims what that history can support:
//   Stage 1  Early Pace      < 14 days of data, or no closed period yet. A blend of your run-rate and priors; no habit claims.
//   Stage 2  Habit Signals   2-8 weeks / 1-2 periods. Shrinkage w = n / (n + 3); payday-window and weekend ratios.
//   Stage 3  Baselines       3+ periods. EWMA (lambda 0.25) category baselines and Median/MAD outlier detection.
//   Stage 4  Seasonal        12+ months. Seasonal EWMA against the recent baseline and the same period last year.
// Everything is plain arithmetic on your own data: no network, no models.
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/goals.h>
#include <pesa/settings.h>

#include <optional>
#include <string>
#include <vector>

namespace pesa {
    // ---------------- small statistics, public so they can be tested on their own ----------------
    namespace stats {
        inline constexpr double kEwmaLambda = 0.25;
        inline constexpr double kRobustZLimit = 2.5;
        inline constexpr double kMadScale = 1.4826;     // makes MAD comparable to a standard deviation
        inline constexpr double kShrinkageK = 3.0;
        inline constexpr double kDaysPerMonth = 30.4375;

        [[nodiscard]] double median(std::vector<double> values);                 // 0 for an empty list
        [[nodiscard]] double mad(const std::vector<double> &values);             // median(|x - median|), unscaled
        // |x - median| / (1.4826 * MAD). 0 when there are fewer than 3 points or no spread (MAD = 0): nothing to compare to.
        [[nodiscard]] double robustZ(double x, const std::vector<double> &history);
        [[nodiscard]] bool isOutlier(double robustZValue);                        // > 2.5
        // oldest first: e = x0; e = lambda * x + (1 - lambda) * e
        [[nodiscard]] double ewma(const std::vector<double> &oldestFirst, double lambda = kEwmaLambda);
        [[nodiscard]] double shrinkageWeight(double n, double k = kShrinkageK);  // n / (n + k)
        [[nodiscard]] double blend(double weight, double observed, double prior); // w * observed + (1 - w) * prior
    } // namespace stats

    // ---------------- stages ----------------
    enum class Stage : int { Early = 1, Habits = 2, Baselines = 3, Seasonal = 4 };

    struct DataMaturity {
        int daysOfData = 0;      // from the first period or entry to today, both included
        int closedPeriods = 0;
    };
    [[nodiscard]] Stage stageFor(const DataMaturity &maturity);
    [[nodiscard]] std::string stageLabel(Stage stage); // "Early Pace", "Habit Signals", "Baselines", "Seasonal"

    // ---------------- windows ----------------
    enum class ReportKind { Daily, Weekly, PayPeriod, Monthly, Custom };

    struct Period; // periods.h

    struct ReportWindow {
        ReportKind kind = ReportKind::Custom;
        Date from;
        Date to; // both included

        [[nodiscard]] int days() const { return from.daysUntil(to) + 1; }
        [[nodiscard]] static ReportWindow daily(const Date &today);
        [[nodiscard]] static ReportWindow weekly(const Date &today);    // Monday to Sunday of that week
        [[nodiscard]] static ReportWindow monthly(const Date &today);   // the calendar month
        [[nodiscard]] static ReportWindow payPeriod(const Date &start, const std::optional<Date> &expectedPayday,
                                                    const Date &today); // start to the day before payday (30 days if none)
        [[nodiscard]] static ReportWindow custom(const Date &from, const Date &to); // throws if to < from
        [[nodiscard]] std::string title() const;                        // "Weekly 2026-12-14 to 2026-12-20"
    };

    // ---------------- metrics ----------------
    // One day, with the money kept apart by what it is:
    //   spent     real spending (skipped rows, fee lines, set-aside principal and carried-over overspend left out)
    //   fees      what moving or spending money cost: wallet fee lines, transfer fees, goal-pot fees ("fee drag")
    //   earmarked the principal of set-asides (same-wallet earmarks and cross-wallet moves): savings, not spending
    struct DayCategory {
        CategoryId  id = 0;     // 0 = one-off
        std::string name;
        Money       amount = 0;
    };
    struct DailyMetrics {
        Date date;
        Money income = 0;
        Money spent = 0;
        Money fees = 0;
        Money earmarked = 0;
        Money goalPurchases = 0;   // goals bought from savings (not an entry, so kept apart)
        std::vector<DayCategory> byCategory;
    };

    struct CategoryRow {
        CategoryId  id = 0;
        std::string name;
        Money       spent = 0;
        double      dailyRate = 0;                // spent per elapsed day of the window
        std::optional<double> baselineDaily;      // stage 3+: EWMA of past periods' daily rates
        std::optional<double> robustZ;            // stage 3+: |rate - median| / (1.4826 * MAD) against past periods
        bool        unusual = false;              // robustZ > 2.5
        bool        above = false;                // unusual in the high direction
    };

    struct HabitSignals { // stage 2+
        double paydayWindowShare = 0;   // share of spending in days 1-5 of each period
        double paydayWindowRatio = 0;   // that share over what an even spread would give (1 = even, 2 = twice as much)
        double weekendDaily = 0;        // average spent on a Saturday or Sunday
        double weekdayDaily = 0;
        double weekendRatio = 0;        // weekend over weekday (0 when there is no weekday spending)
        int    editedEntries = 0;       // rule entries you changed
        Money  editedDelta = 0;         // how much more (or less) you paid than the rule posted
        int    skippedEntries = 0;      // rule entries a skip turned off
        Money  skippedAmount = 0;
        double ruleVariancePct = 0;     // (|editedDelta| + skippedAmount) / what the rules posted, in percent
    };

    struct SeasonalView { // stage 4
        bool   priorYearAvailable = false;
        double recentBaselineDaily = 0;
        double priorYearDaily = 0;      // the same dates one year earlier
        double seasonalIndex = 1;       // last year's rate for these dates over last year's average (clamped 0.5-2)
        double vsBaselinePct = 0;       // this window's pace vs the recent baseline
        double vsPriorYearPct = 0;      // this window's pace vs the same dates last year
    };

    struct ReportSummary {
        ReportWindow window;
        Date         today;
        Stage        stage = Stage::Early;
        std::string  stageName;
        std::string  stageNote;                   // what this stage can and cannot say
        DataMaturity maturity;

        Money income = 0, spent = 0, fees = 0, earmarked = 0, goalPurchases = 0;
        Money net = 0;                            // income - spent - fees (earmarks are kept, not lost)
        int   elapsedDays = 0;                    // days of the window up to today
        double observedDaily = 0;
        double priorDaily = 0;                    // recurring rules / category budgets
        double shrinkageWeight = 1;               // stages 1-2: weight on what you actually spent
        double expectedDaily = 0;                 // what the stage's model expects from here on
        Money projectedSpend = 0;                 // spent so far + expectedDaily over the days still to come

        std::vector<DailyMetrics> days;
        std::vector<CategoryRow>  categories;
        std::optional<HabitSignals> habits;       // empty at stage 1: no habit claims yet
        std::optional<SeasonalView> seasonal;     // stage 4 only
        std::vector<std::string>    notes;        // short, plain observations
    };

    // ---------------- target calculator ----------------
    struct TargetInput {
        std::string label;
        Money       target = 0;
        Money       saved = 0;
        std::optional<Date>  deadline;
        std::optional<Money> essentialsFloorMonthly; // override of the default floor
    };

    struct TargetPlan {
        std::string label;
        Money target = 0, saved = 0, remaining = 0;
        std::optional<Date> deadline;
        Stage stage = Stage::Early;

        // per month
        Money income = 0;
        Money committedRules = 0;
        Money expectedVariable = 0;
        Money essentialsFloor = 0;
        Money velocityExpected = 0, velocityOptimistic = 0, velocityConservative = 0;   // V = income - committed - variable

        // months to get there; empty = never at that pace
        std::optional<double> etaMonthsExpected, etaMonthsOptimistic, etaMonthsConservative;
        std::optional<Date>   etaDateExpected;

        std::optional<Money> requiredPerMonth;   // to meet the deadline
        bool meetsDeadline = true;               // true when there is no deadline
        bool breachesFloor = false;              // meeting the deadline would push living money below the floor
        Money floorBreachBy = 0;
        std::vector<std::string> warnings;
    };

    // Created and owned by Pesa. Use it through app.reports(). It only reads.
    class Reports {
    public:
        Reports(detail::Database &db, const Settings &settings) noexcept : db_(db), settings_(settings) {
        }

        [[nodiscard]] DataMaturity maturity(const Date &today) const;
        [[nodiscard]] Stage stage(const Date &today) const;

        // One entry per day of the range (days with nothing are zero), oldest first.
        [[nodiscard]] std::vector<DailyMetrics> dailyMetrics(const Date &from, const Date &to) const;

        // `today` decides what has already happened. Throws for a pay-period window with no open period.
        [[nodiscard]] ReportSummary summarize(const ReportWindow &window, const Date &today) const;
        [[nodiscard]] ReportWindow currentPayPeriod(const Date &today) const;

        // Monthly picture used by the calculator (also handy for a dashboard).
        [[nodiscard]] TargetPlan planTarget(const TargetInput &input, const Date &today) const;
        // A goal (remaining = what it still needs), a fund (a pot target) or any amount. `deadline` and `essentialsFloor`
        // override what the goal or fund has (a goal uses its expiry date, else its date).
        [[nodiscard]] TargetPlan planGoal(GoalId goal, const Date &today, std::optional<Date> deadline = std::nullopt,
                                          std::optional<Money> essentialsFloor = std::nullopt) const;
        [[nodiscard]] TargetPlan planFund(FundId fund, const Date &today, std::optional<Date> deadline = std::nullopt,
                                          std::optional<Money> essentialsFloor = std::nullopt) const;
        [[nodiscard]] TargetPlan planCustom(Money amount, std::optional<Date> deadline, const Date &today,
                                            std::optional<Money> essentialsFloor = std::nullopt) const;

    private:
        struct Outlook;                                   // the monthly picture behind the calculator
        [[nodiscard]] Outlook outlook(const Date &today) const;

        detail::Database &db_;
        const Settings &settings_;
    };

    // Plain JSON, no libraries: small enough to hand to a local model such as Ollama.
    [[nodiscard]] std::string toJson(const ReportSummary &summary);
    [[nodiscard]] std::string toJson(const TargetPlan &plan);
} // namespace pesa