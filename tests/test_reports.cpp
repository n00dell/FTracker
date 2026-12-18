//
// Created by lee on 12/16/26.
//
//
// FTracker/tests/test_reports.cpp
// The reports engine: statistics, stage detection, the four stages' maths, what counts as spending (and what is kept
// apart), the Target Calculator, JSON and the `report` command.
#include <doctest/doctest.h>

#include <cli/commands.h>
#include <pesa/pesa.h>

#include <algorithm>
#include <cmath>
#include <sstream>

using doctest::Approx;
using pesa::Date;
using pesa::Error;
using pesa::FeeSchedule;
using pesa::FundedFrom;
using pesa::IncomeMode;
using pesa::Pesa;
using pesa::ReportWindow;
using pesa::Stage;
using pesa::TimeOfDay;

namespace {
    const TimeOfDay kEvening{21, 0};

    Date d(int y, int m, int day) { return Date::from(y, m, day); }

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

    bool balanced(const std::string &json) {
        const auto count = [&](char c) { return std::ranges::count(json, c); };
        return count('{') == count('}') && count('[') == count(']');
    }

    // Tea (100, Food) is posted every day from 1 Nov 2025 on, so its rule is a prior of 100 a day.
    struct Daily {
        pesa::CategoryId food = 0;
        pesa::ItemId tea = 0;
        explicit Daily(Pesa &app, const Date &from = Date::parse("2025-01-01"), pesa::Money amount = 100) {
            food = app.categories().add("Food");
            tea = app.items().add({.categoryId = food, .name = "Tea", .defaultAmount = amount});
            app.rules().add({.name = "Daily tea", .schedule = pesa::Schedule::weekly(pesa::WeekdaySet::everyDay()),
                             .effectiveFrom = from, .effectiveTo = std::nullopt, .itemIds = {tea}});
        }
    };

    void postDays(Pesa &app, const Date &from, const Date &to) {
        for (Date day = from; day <= to; day = day.nextDay()) app.dailyJob().run(day, kEvening);
    }
} // namespace

// ---------------- statistics ----------------

TEST_CASE("median and MAD") {
    CHECK(pesa::stats::median({}) == 0);
    CHECK(pesa::stats::median({5}) == 5);
    CHECK(pesa::stats::median({3, 1, 2}) == 2);
    CHECK(pesa::stats::median({4, 1, 3, 2}) == Approx(2.5));
    CHECK(pesa::stats::mad({1, 2, 3, 4, 100}) == Approx(1));          // deviations 2,1,0,1,97
    CHECK(pesa::stats::mad({7, 7, 7}) == 0);
    CHECK(pesa::stats::mad({}) == 0);
}

TEST_CASE("robust z: |x - median| / (1.4826 * MAD), flagged above 2.5, and silent without enough to compare") {
    const std::vector<double> history{10, 11, 12, 13, 14};            // median 12, MAD 1
    CHECK(pesa::stats::robustZ(12, history) == Approx(0));
    CHECK(pesa::stats::robustZ(20, history) == Approx(8 / 1.4826));
    CHECK(pesa::stats::robustZ(4, history) == Approx(8 / 1.4826));     // the sign does not matter
    CHECK(pesa::stats::isOutlier(pesa::stats::robustZ(20, history)));
    CHECK_FALSE(pesa::stats::isOutlier(pesa::stats::robustZ(15.5, history)));   // z = 2.36
    CHECK(pesa::stats::isOutlier(2.6));
    CHECK_FALSE(pesa::stats::isOutlier(2.5));                          // the limit itself is not flagged

    CHECK(pesa::stats::robustZ(99, {1, 2}) == 0);                      // fewer than three points
    CHECK(pesa::stats::robustZ(99, {5, 5, 5, 5}) == 0);                // no variation: nothing to measure against
}

TEST_CASE("EWMA with lambda 0.25 and the shrinkage weight n / (n + 3)") {
    CHECK(pesa::stats::ewma({}) == 0);
    CHECK(pesa::stats::ewma({80}) == 80);
    CHECK(pesa::stats::ewma({100, 200, 100}) == Approx(118.75));       // 100 -> 125 -> 118.75
    CHECK(pesa::stats::ewma({100, 200}, 0.5) == Approx(150));
    CHECK(pesa::stats::shrinkageWeight(0) == 0);
    CHECK(pesa::stats::shrinkageWeight(3) == Approx(0.5));
    CHECK(pesa::stats::shrinkageWeight(9) == Approx(0.75));
    CHECK(pesa::stats::blend(0.25, 200, 100) == Approx(125));
    CHECK(pesa::stats::blend(1.0, 200, 100) == Approx(200));
}

// ---------------- stages and windows ----------------

TEST_CASE("the stage follows how much history there is") {
    using pesa::DataMaturity;
    CHECK(pesa::stageFor({.daysOfData = 0, .closedPeriods = 0}) == Stage::Early);
    CHECK(pesa::stageFor({.daysOfData = 13, .closedPeriods = 2}) == Stage::Early);    // under 14 days
    CHECK(pesa::stageFor({.daysOfData = 100, .closedPeriods = 0}) == Stage::Early);   // no closed period yet
    CHECK(pesa::stageFor({.daysOfData = 14, .closedPeriods = 1}) == Stage::Habits);
    CHECK(pesa::stageFor({.daysOfData = 56, .closedPeriods = 2}) == Stage::Habits);
    CHECK(pesa::stageFor({.daysOfData = 30, .closedPeriods = 3}) == Stage::Baselines);
    CHECK(pesa::stageFor({.daysOfData = 364, .closedPeriods = 12}) == Stage::Baselines);
    CHECK(pesa::stageFor({.daysOfData = 365, .closedPeriods = 3}) == Stage::Seasonal);
    CHECK(pesa::stageFor({.daysOfData = 400, .closedPeriods = 2}) == Stage::Habits);  // a year of days, but too few periods
    CHECK(pesa::stageLabel(Stage::Early) == "Early Pace");
    CHECK(pesa::stageLabel(Stage::Seasonal) == "Seasonal");
}

TEST_CASE("windows: daily, weekly, monthly, pay period and custom") {
    const Date wed = d(2026, 12, 16);
    const auto daily = ReportWindow::daily(wed);
    CHECK(daily.from == wed);
    CHECK(daily.days() == 1);
    const auto week = ReportWindow::weekly(wed);
    CHECK(week.from == d(2026, 12, 14));                                // Monday
    CHECK(week.to == d(2026, 12, 20));                                  // Sunday
    CHECK(week.days() == 7);
    const auto month = ReportWindow::monthly(wed);
    CHECK(month.from == d(2026, 12, 1));
    CHECK(month.to == d(2026, 12, 31));
    CHECK(ReportWindow::monthly(d(2028, 2, 10)).to == d(2028, 2, 29));  // leap year

    const auto period = ReportWindow::payPeriod(d(2026, 11, 24), d(2026, 12, 24), d(2026, 12, 1));
    CHECK(period.to == d(2026, 12, 23));                                // the day before payday
    CHECK(ReportWindow::payPeriod(d(2026, 11, 24), d(2026, 12, 24), d(2026, 12, 30)).to == d(2026, 12, 30));   // late payday
    CHECK(ReportWindow::payPeriod(d(2026, 11, 24), std::nullopt, d(2026, 11, 25)).days() == 30);              // no payday

    CHECK(ReportWindow::custom(d(2026, 1, 1), d(2026, 1, 31)).days() == 31);
    CHECK_THROWS_AS((void)ReportWindow::custom(d(2026, 2, 1), d(2026, 1, 1)), Error);
    CHECK(contains(daily.title(), "Daily 2026-12-16"));
}

// ---------------- what counts as spending ----------------

TEST_CASE("daily metrics keep spending, fees, earmarks, income and goal purchases apart") {
    Pesa app(":memory:");
    app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 100000}, d(2026, 11, 20));
    const auto food = app.categories().add("Food");
    const auto lunch = app.items().add({.categoryId = food, .name = "Lunch", .defaultAmount = 250});
    const auto equity = app.wallets().add("Equity", FeeSchedule::flat(30), false, pesa::WalletType::Bank);
    const auto mpesa = app.wallets().add("M-Pesa", FeeSchedule::mpesaSendMoney(), false, pesa::WalletType::MobileMoney);
    const auto trip = app.savings().addPot("Trip");                               // lives in the Main wallet
    const auto tent = app.savings().addPot("Tent fund", pesa::PotKind::Open, mpesa);
    const Date day = d(2026, 11, 22);

    app.entries().addFromItem(day, lunch, 250, FundedFrom::Earned, mpesa);        // spending 250 + fee line 7
    app.entries().addOneOff(day, "Gift", 500);                                    // spending, no category
    app.entries().addOneOff(day, "Overspent last period", 900);                   // carried over: already counted once
    app.savings().setAside(day, trip, 2000);                                      // same-wallet earmark
    app.savings().setAside(day, tent, 1000, equity);                              // cross-wallet: principal 1,000, fee 30
    app.wallets().transfer(day, equity, mpesa, 3000);                             // principal moves, only its fee (30) is real
    app.periods().addIncome(day, "Dad", 3000);
    app.savings().add(day, app.savings().mainPot(), 5700, "Gift");
    app.savings().moveToEarned(day, app.savings().mainPot(), 500);                // savings back into earned: not income
    const auto desk = app.goals().add({.name = "Desk", .amount = 200, .priority = 1, .fundedFrom = FundedFrom::Savings});
    app.goals().buy(desk, pesa::BuyMethod::FromSavings, day);                     // paid from savings: 200
    const auto tentGoal = app.goals().add({.name = "Tent", .amount = 1000, .priority = 2, .potId = tent});
    app.goals().buy(tentGoal, pesa::BuyMethod::FromSavings, day);                 // from a pot in M-Pesa: 1,000 + fee 13

    const auto metrics = app.reports().dailyMetrics(d(2026, 11, 20), d(2026, 11, 24));
    REQUIRE(metrics.size() == 5);
    CHECK(metrics[0].spent == 0);                                                 // days with nothing are zero, not missing
    const auto &m = metrics[2];
    CHECK(m.date == day);
    CHECK(m.spent == 750);                                                        // 250 + 500, nothing else
    CHECK(m.fees == 7 + 30 + 30 + 13);                                            // wallet fee, set-aside fee, transfer fee, goal fee
    CHECK(m.earmarked == 3000);                                                   // 2,000 earmark + 1,000 move
    CHECK(m.income == 3000);                                                      // Dad; not the starting balance, not savings moved back
    CHECK(m.goalPurchases == 1200);
    REQUIRE(m.byCategory.size() == 2);
    pesa::Money foodSpent = 0, oneOff = 0;
    for (const auto &c: m.byCategory) (c.name == "Food" ? foodSpent : oneOff) += c.amount;
    CHECK(foodSpent == 250);
    CHECK(oneOff == 500);

    const auto s = app.reports().summarize(ReportWindow::custom(d(2026, 11, 20), d(2026, 11, 24)), d(2026, 11, 24));
    CHECK(s.spent == 750);
    CHECK(s.fees == 80);
    CHECK(s.earmarked == 3000);
    CHECK(s.net == 3000 - 750 - 80);
    CHECK(contains(s.notes.back(), "set aside"));
}

// ---------------- stage 1: Early Pace ----------------

TEST_CASE("stage 1 blends your run-rate with the rules, and claims no habits") {
    Pesa app(":memory:");
    app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 100000}, d(2026, 11, 20));
    Daily rules(app);
    postDays(app, d(2026, 11, 20), d(2026, 11, 24));                              // 5 x 100
    app.entries().addOneOff(d(2026, 11, 23), "Big", 400);

    const auto s = app.reports().summarize(ReportWindow::custom(d(2026, 11, 20), d(2026, 11, 30)), d(2026, 11, 24));
    CHECK(s.stage == Stage::Early);
    CHECK(s.stageName == "Early Pace");
    CHECK(s.maturity.daysOfData == 5);
    CHECK(s.maturity.closedPeriods == 0);
    CHECK(s.spent == 900);
    CHECK(s.elapsedDays == 5);
    CHECK(s.observedDaily == Approx(180));
    CHECK(s.priorDaily == Approx(100));                                           // the daily rule
    const double w = pesa::stats::shrinkageWeight(5 / 7.0);
    CHECK(s.shrinkageWeight == Approx(w));
    CHECK(s.expectedDaily == Approx(w * 180 + (1 - w) * 100));
    CHECK(s.projectedSpend == 900 + std::llround(s.expectedDaily * 6));           // what happened, plus 6 days still to come
    CHECK_FALSE(s.habits.has_value());                                            // no habit claims yet
    CHECK_FALSE(s.seasonal.has_value());
    CHECK(contains(s.stageNote, "No habits"));
    REQUIRE(s.categories.size() == 2);
    CHECK(s.categories[0].name == "Food");                                        // biggest first
    CHECK_FALSE(s.categories[0].baselineDaily.has_value());                       // no baselines yet
    CHECK_FALSE(s.categories[0].unusual);
}

TEST_CASE("with no rules or budgets there is no prior, so stage 1 trusts what you actually spent") {
    Pesa app(":memory:");
    app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 1000}, d(2026, 11, 20));
    app.entries().addOneOff(d(2026, 11, 21), "Lunch", 300);
    const auto s = app.reports().summarize(ReportWindow::custom(d(2026, 11, 20), d(2026, 11, 22)), d(2026, 11, 22));
    CHECK(s.priorDaily == 0);
    CHECK(s.shrinkageWeight == Approx(1.0));
    CHECK(s.expectedDaily == Approx(100));                                        // 300 over 3 days
}

TEST_CASE("category budgets are a prior too: a budget per period spread over its days") {
    Pesa app(":memory:");
    const Date start = d(2026, 11, 14);
    app.completeSetup({.mode = IncomeMode::Regular, .pay = 70000, .payday = d(2026, 12, 14), .startingBalance = 1000}, start);
    const auto food = app.categories().add("Food");
    app.categories().setBudget(food, 6000);                                       // 30-day period: 200 a day
    const auto s = app.reports().summarize(ReportWindow::custom(d(2026, 11, 20), d(2026, 11, 25)), d(2026, 11, 20));
    CHECK(s.priorDaily == Approx(200));
}

// ---------------- stage 2: Habit Signals ----------------

namespace {
    // 1-20 Oct 2026: Tea 100 a day, 200 more on each of the 6 weekend days, paid on the 15th (one closed period).
    struct Habits {
        Pesa app{":memory:"};
        Daily rules;
        explicit Habits(bool withVariance = false)
            : rules((app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 50000}, d(2026, 10, 1)), app),
                    d(2026, 10, 1)) {
            postDays(app, d(2026, 10, 1), d(2026, 10, 20));
            for (const int day: {3, 4, 10, 11, 17, 18}) app.entries().addOneOff(d(2026, 10, day), "Fun", 200);
            app.periods().markPaid({.paidOn = d(2026, 10, 15), .amount = 50000});
            if (withVariance) {
                for (const auto &e: app.days().view(d(2026, 10, 2)).entries) {
                    if (e.name == "Tea") app.entries().setAmount(e.id, 150);      // edited by hand: +50
                }
                app.skips().add({.name = "Holiday", .from = d(2026, 10, 10), .to = d(2026, 10, 10), .items = {rules.tea}},
                                d(2026, 10, 20));                                  // a skipped Tea: 100
            }
        }
    };
}

TEST_CASE("stage 2 shrinks towards the priors with w = n / (n + 3), and shows early habit signals") {
    REQUIRE(d(2026, 10, 3).weekday() == pesa::Weekday::Sat);
    Habits f;
    const auto s = f.app.reports().summarize(ReportWindow::custom(d(2026, 10, 15), d(2026, 10, 24)), d(2026, 10, 20));
    CHECK(s.stage == Stage::Habits);
    CHECK(s.stageName == "Habit Signals");
    CHECK(s.maturity.daysOfData == 20);
    CHECK(s.maturity.closedPeriods == 1);

    CHECK(s.elapsedDays == 6);                                                    // 15th to 20th
    CHECK(s.observedDaily == Approx(1000.0 / 6));                                 // 6 x 100 + 17th and 18th's 2 x 200
    CHECK(s.priorDaily == Approx(100));
    const double w = pesa::stats::shrinkageWeight(20 / 7.0);                      // n counted in weeks of data
    CHECK(s.shrinkageWeight == Approx(w));
    CHECK(s.expectedDaily == Approx(w * (1000.0 / 6) + (1 - w) * 100));

    REQUIRE(s.habits.has_value());
    const auto &h = *s.habits;
    CHECK(h.weekendDaily == Approx(300));                                         // 100 + 200 on each of the 6 weekend days
    CHECK(h.weekdayDaily == Approx(100));
    CHECK(h.weekendRatio == Approx(3.0));
    // days 1-5 of each period: 10 days with 4 weekend days = 1,800 of 3,200 (an even spread would give 10 of 20 days)
    CHECK(h.paydayWindowShare == Approx(1800.0 / 3200));
    CHECK(h.paydayWindowRatio == Approx((1800.0 / 3200) / 0.5));
    CHECK(h.editedEntries == 0);
    CHECK(h.ruleVariancePct == Approx(0));
    CHECK_FALSE(s.categories[0].baselineDaily.has_value());                       // baselines wait for stage 3
    CHECK_FALSE(s.seasonal.has_value());
}

TEST_CASE("stage 2 measures how far you were from what the rules posted: edits and skips") {
    Habits f(true);
    const auto s = f.app.reports().summarize(ReportWindow::custom(d(2026, 10, 15), d(2026, 10, 24)), d(2026, 10, 20));
    REQUIRE(s.habits.has_value());
    CHECK(s.habits->editedEntries == 1);
    CHECK(s.habits->editedDelta == 50);
    CHECK(s.habits->skippedEntries == 1);
    CHECK(s.habits->skippedAmount == 100);
    CHECK(s.habits->ruleVariancePct == Approx((50.0 + 100.0) / 2000.0 * 100.0));  // 20 days of 100 posted by the rule
}

// ---------------- stage 3: baselines and robust deviations ----------------

namespace {
    // Four closed 14-day periods from 1 Sep 2026, then 10 days into the fifth (today 5 Nov).
    // Food per period: 1,400 / 1,540 / 1,260 / 1,470 (100 / 110 / 90 / 105 a day). Transport: 980 (70 a day) each time.
    // This period: Food 2,000 (200 a day), Transport 700 (70 a day).
    struct Baselines {
        Pesa app{":memory:"};
        pesa::ItemId lunch = 0, matatu = 0;
        Baselines() {
            app.completeSetup({.mode = IncomeMode::Irregular}, d(2026, 9, 1));
            const auto food = app.categories().add("Food");
            const auto transport = app.categories().add("Transport");
            lunch = app.items().add({.categoryId = food, .name = "Lunch", .defaultAmount = 100});
            matatu = app.items().add({.categoryId = transport, .name = "Matatu", .defaultAmount = 70});
            const Date starts[] = {d(2026, 9, 1), d(2026, 9, 15), d(2026, 9, 29), d(2026, 10, 13)};
            const pesa::Money foods[] = {1400, 1540, 1260, 1470};
            for (int i = 0; i < 4; ++i) {
                app.entries().addFromItem(starts[i], lunch, foods[i]);
                app.entries().addFromItem(starts[i], matatu, 980);
            }
            for (const Date &paid: {d(2026, 9, 15), d(2026, 9, 29), d(2026, 10, 13), d(2026, 10, 27)}) {
                app.periods().markPaid({.paidOn = paid, .amount = 1000});
            }
            app.entries().addFromItem(d(2026, 10, 30), lunch, 2000);
            app.entries().addFromItem(d(2026, 10, 30), matatu, 700);
        }
    };

    const std::vector<double> kFoodRates{100, 110, 90, 105};
}

TEST_CASE("stage 3 expects the EWMA of past periods and flags a category far outside its own history") {
    Baselines f;
    const auto s = f.app.reports().summarize(ReportWindow::custom(d(2026, 10, 27), d(2026, 11, 9)), d(2026, 11, 5));
    CHECK(s.stage == Stage::Baselines);
    CHECK(s.stageName == "Baselines");
    CHECK(s.maturity.daysOfData == 66);
    CHECK(s.maturity.closedPeriods == 4);

    const double foodBaseline = pesa::stats::ewma(kFoodRates);                    // 100 -> 102.5 -> 99.375 -> 100.78125
    CHECK(foodBaseline == Approx(100.78125));
    CHECK(s.expectedDaily == Approx(foodBaseline + 70));
    CHECK(s.projectedSpend == 2700 + std::llround((foodBaseline + 70) * 4));      // 4 days of the window still to come

    REQUIRE(s.categories.size() == 2);
    const auto &food = s.categories[0];
    CHECK(food.name == "Food");
    CHECK(food.dailyRate == Approx(200));
    REQUIRE(food.baselineDaily.has_value());
    CHECK(*food.baselineDaily == Approx(foodBaseline));
    REQUIRE(food.robustZ.has_value());
    CHECK(*food.robustZ == Approx((200 - 102.5) / (1.4826 * 5)));                 // median 102.5, MAD 5
    CHECK(food.unusual);
    CHECK(food.above);

    const auto &transport = s.categories[1];
    CHECK(transport.dailyRate == Approx(70));
    CHECK(*transport.baselineDaily == Approx(70));
    CHECK(*transport.robustZ == 0);                                               // it never varied: nothing to measure against
    CHECK_FALSE(transport.unusual);

    REQUIRE(s.habits.has_value());                                                // stage 2 signals stay on
    REQUIRE_FALSE(s.notes.empty());
    CHECK(contains(s.notes[0], "Food is unusually high"));
}

TEST_CASE("stage 3 does not call a rate unusual from fewer than three days of the window") {
    Baselines f;
    const auto s = f.app.reports().summarize(ReportWindow::daily(d(2026, 11, 5)), d(2026, 11, 5));
    CHECK(s.stage == Stage::Baselines);
    CHECK(s.elapsedDays == 1);
    for (const auto &c: s.categories) CHECK_FALSE(c.unusual);
}

// ---------------- stage 4: seasonal ----------------

namespace {
    // From 1 Sep 2025 to 5 Dec 2026, one period a month. Food: 3,000 at the start of each period, except December 2025: 6,000.
    // This period (December 2026): 3,000 on the 2nd.
    struct Seasonal {
        Pesa app{":memory:"};
        Seasonal() {
            app.completeSetup({.mode = IncomeMode::Irregular}, d(2025, 9, 1));
            const auto food = app.categories().add("Food");
            const auto lunch = app.items().add({.categoryId = food, .name = "Lunch", .defaultAmount = 100});
            Date start = d(2025, 9, 1);
            for (int i = 0; i < 16; ++i) {
                app.entries().addFromItem(start, lunch, start == d(2025, 12, 1) ? 6000 : 3000);
                if (i == 15) break;                                               // the open period
                start = start.addMonths(1);
                app.periods().markPaid({.paidOn = start, .amount = 1000});
            }
            app.entries().addFromItem(d(2026, 12, 2), lunch, 3000);
        }
    };
}

TEST_CASE("stage 4 compares with the recent baseline and with the same dates last year") {
    Seasonal f;
    // note: the loop above leaves a 3,000 entry on the first of the open period too; remove it so this period has only the 2nd
    for (const auto &e: f.app.days().view(d(2026, 12, 1)).entries) f.app.entries().remove(e.id);

    const auto s = f.app.reports().summarize(ReportWindow::custom(d(2026, 12, 1), d(2026, 12, 31)), d(2026, 12, 5));
    CHECK(s.stage == Stage::Seasonal);
    CHECK(s.stageName == "Seasonal");
    CHECK(s.maturity.daysOfData == 461);
    CHECK(s.maturity.closedPeriods == 15);

    // the last 12 closed periods: December 2025 to November 2026
    std::vector<double> rates{6000.0 / 31, 3000.0 / 31, 3000.0 / 28, 3000.0 / 31, 3000.0 / 30, 3000.0 / 31,
                              3000.0 / 30, 3000.0 / 31, 3000.0 / 31, 3000.0 / 30, 3000.0 / 31, 3000.0 / 30};
    const double baseline = pesa::stats::ewma(rates);

    REQUIRE(s.seasonal.has_value());
    const auto &v = *s.seasonal;
    CHECK(v.priorYearAvailable);
    CHECK(v.recentBaselineDaily == Approx(baseline));
    CHECK(v.priorYearDaily == Approx(6000.0 / 31));                               // December 2025
    // last year's December pace over last year's average pace (1 Sep - 31 Dec 2025: 15,000 over 122 days)
    CHECK(v.seasonalIndex == Approx((6000.0 / 31) / (15000.0 / 122)));
    CHECK(s.expectedDaily == Approx(baseline * v.seasonalIndex));
    CHECK(s.observedDaily == Approx(3000.0 / 5));
    CHECK(v.vsBaselinePct == Approx((600 / baseline - 1) * 100));
    CHECK(v.vsPriorYearPct == Approx((600 / (6000.0 / 31) - 1) * 100));
}

TEST_CASE("stage 4 says so when there is no data for the same dates last year") {
    Seasonal f;
    const auto s = f.app.reports().summarize(ReportWindow::custom(d(2026, 1, 1), d(2026, 1, 31)), d(2026, 12, 5));
    REQUIRE(s.seasonal.has_value());
    CHECK_FALSE(s.seasonal->priorYearAvailable);                                  // January 2025 is before the first entry
    CHECK(s.seasonal->seasonalIndex == Approx(1.0));
    CHECK(s.expectedDaily == Approx(s.seasonal->recentBaselineDaily));
}

// ---------------- the target calculator ----------------

namespace {
    // Regular pay of 70,000 over a 30-day period, Tea 100 a day by rule, and 300 spent today (Early stage, 11 days of data).
    struct Targets {
        Pesa app{":memory:"};
        Date today = d(2026, 11, 24);
        double expectedDaily = 0;
        Targets() {
            app.completeSetup({.mode = IncomeMode::Regular, .pay = 70000, .payday = d(2026, 12, 14)}, d(2026, 11, 14));
            Daily rules(app, d(2026, 11, 1));
            postDays(app, d(2026, 11, 14), today);
            app.entries().addOneOff(today, "Extra", 200);                         // today: 100 + 200 = 300
            const double w = pesa::stats::shrinkageWeight(11 / 7.0);
            expectedDaily = pesa::stats::blend(w, 300, 100);
        }
    };
}

TEST_CASE("velocity V = income - committed rules - expected spending, with optimistic and conservative cases") {
    Targets f;
    const auto plan = f.app.reports().planCustom(200000, std::nullopt, f.today);
    CHECK(plan.stage == Stage::Early);

    const pesa::Money income = std::llround(70000 * 30.4375 / 30);                // the pay, as a month
    const pesa::Money committed = std::llround(100 * 30.4375);                    // Tea every day
    const pesa::Money variable = std::llround(f.expectedDaily * 30.4375) - committed;
    CHECK(plan.income == income);
    CHECK(plan.committedRules == committed);
    CHECK(plan.expectedVariable == variable);
    CHECK(plan.velocityExpected == income - committed - variable);
    CHECK(plan.velocityOptimistic == income - committed - std::llround(variable * 0.7));    // stage 1 band: 30%
    CHECK(plan.velocityConservative == income - committed - std::llround(variable * 1.3));
    CHECK(plan.velocityOptimistic > plan.velocityExpected);
    CHECK(plan.velocityExpected > plan.velocityConservative);

    REQUIRE(plan.etaMonthsExpected.has_value());
    CHECK(*plan.etaMonthsExpected == Approx(200000.0 / plan.velocityExpected));
    CHECK(*plan.etaMonthsOptimistic < *plan.etaMonthsExpected);
    CHECK(*plan.etaMonthsExpected < *plan.etaMonthsConservative);
    REQUIRE(plan.etaDateExpected.has_value());
    CHECK(*plan.etaDateExpected == f.today.addDays(static_cast<int>(std::ceil(*plan.etaMonthsExpected * 30.4375))));
    CHECK(plan.meetsDeadline);                                                    // no deadline to miss
    CHECK_FALSE(plan.requiredPerMonth.has_value());
    CHECK(plan.remaining == 200000);
}

TEST_CASE("a deadline that fits, one that does not, and one that would breach the essentials floor") {
    Targets f;
    const auto &reports = f.app.reports();

    const Date fits = f.today.addDays(182);                                       // about 6 months
    const auto easy = reports.planCustom(200000, fits, f.today);
    REQUIRE(easy.requiredPerMonth.has_value());
    CHECK(*easy.requiredPerMonth == std::ceil(200000.0 * 30.4375 / 182));
    CHECK(easy.meetsDeadline);
    CHECK_FALSE(easy.breachesFloor);
    CHECK(easy.warnings.empty());

    const auto tight = reports.planCustom(200000, f.today.addDays(61), f.today);  // 2 months: far more than you save
    CHECK_FALSE(tight.meetsDeadline);
    CHECK(*tight.requiredPerMonth > tight.velocityExpected);
    CHECK(tight.breachesFloor);                                                   // saving that much leaves less than the floor
    CHECK(tight.floorBreachBy == tight.essentialsFloor - (tight.income - *tight.requiredPerMonth));
    CHECK(tight.warnings.size() >= 2);

    // a floor you set yourself: the deadline fits, but not without cutting into your essentials
    const auto strict = reports.planCustom(200000, fits, f.today, 60000);
    CHECK(strict.meetsDeadline);
    CHECK(strict.breachesFloor);
    CHECK(strict.essentialsFloor == 60000);
    CHECK(strict.floorBreachBy == 60000 - (strict.income - *strict.requiredPerMonth));
    CHECK(contains(strict.warnings.back(), "essentials floor"));

    const auto late = reports.planCustom(1000, f.today.previousDay(), f.today);
    CHECK_FALSE(late.meetsDeadline);
    CHECK(contains(late.warnings[0], "passed"));
}

TEST_CASE("when nothing is left to save the target is never reached, and a finished target says so") {
    Pesa app(":memory:");
    app.completeSetup({.mode = IncomeMode::Irregular}, d(2026, 11, 20));          // no income, no spending
    const auto none = app.reports().planCustom(1000, std::nullopt, d(2026, 11, 24));
    CHECK(none.velocityExpected <= 0);
    CHECK_FALSE(none.etaMonthsExpected.has_value());
    CHECK_FALSE(none.etaDateExpected.has_value());
    CHECK(contains(none.warnings[0], "nothing is left to save"));

    const auto done = app.reports().planTarget({"Done", 1000, 1500, std::nullopt, std::nullopt}, d(2026, 11, 24));
    CHECK(done.remaining == 0);
    CHECK(*done.etaMonthsExpected == 0);
    CHECK(contains(done.warnings[0], "Nothing is left"));
    CHECK_THROWS_AS((void)app.reports().planCustom(0, std::nullopt, d(2026, 11, 24)), Error);
}

TEST_CASE("a goal or a fund can be the target: what it already holds counts as saved") {
    Targets f;
    const auto pot = f.app.savings().addPot("PC build");
    f.app.savings().add(f.today, pot, 1200, "Saved");
    const auto goal = f.app.goals().add({.name = "GPU", .amount = 3000, .priority = 1, .potId = pot,
                                         .expiryDate = d(2027, 3, 1)});
    const auto plan = f.app.reports().planGoal(goal, f.today);
    CHECK(plan.label == "GPU");
    CHECK(plan.target == 3000);
    CHECK(plan.saved == 1200);                                                    // the pot's waterfall gave it 1,200
    CHECK(plan.remaining == 1800);
    CHECK(plan.deadline == d(2027, 3, 1));                                        // the goal's expiry date
    CHECK(f.app.reports().planGoal(goal, f.today, d(2027, 6, 1)).deadline == d(2027, 6, 1));   // overridden
    CHECK_THROWS_AS((void)f.app.reports().planGoal(9999, f.today), Error);

    const auto fund = f.app.goals().addFund("Emergency", 120000, pot, d(2027, 5, 1));
    f.app.savings().add(f.today, pot, 28800, "More");                             // the pot now holds 30,000
    const auto fundPlan = f.app.reports().planFund(fund, f.today);
    CHECK(fundPlan.saved == 30000);
    CHECK(fundPlan.remaining == 90000);
    CHECK(fundPlan.deadline == d(2027, 5, 1));
    CHECK_THROWS_AS((void)f.app.reports().planFund(9999, f.today), Error);
}

// ---------------- JSON ----------------

TEST_CASE("reports and plans serialise to well-formed JSON, with nulls where nothing is claimed") {
    Pesa app(":memory:");
    app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 1000}, d(2026, 11, 20));
    const auto cat = app.categories().add("Say \"hi\"\tnow");
    const auto item = app.items().add({.categoryId = cat, .name = "Thing", .defaultAmount = 100});
    app.entries().addFromItem(d(2026, 11, 21), item);

    const auto json = pesa::toJson(app.reports().summarize(ReportWindow::custom(d(2026, 11, 20), d(2026, 11, 22)), d(2026, 11, 22)));
    CHECK(balanced(json));
    CHECK(contains(json, "\"number\":1"));
    CHECK(contains(json, "\"name\":\"Early Pace\""));
    CHECK(contains(json, "\"habits\":null"));                                     // stage 1 makes no habit claims
    CHECK(contains(json, "\"seasonal\":null"));
    CHECK(contains(json, "Say \\\"hi\\\"\\tnow"));                                // quotes and tabs are escaped
    CHECK(contains(json, "\"spent\":100"));

    const auto plan = pesa::toJson(app.reports().planCustom(5000, std::nullopt, d(2026, 11, 22)));
    CHECK(balanced(plan));
    CHECK(contains(plan, "\"etaMonths\""));
    CHECK(contains(plan, "\"expected\":null"));                                   // no income: never reached
    CHECK(contains(plan, "\"requiredPerMonth\":null"));
    CHECK(contains(plan, "\"meetsDeadline\":true"));

    Habits f;
    const auto stage2 = pesa::toJson(f.app.reports().summarize(ReportWindow::monthly(d(2026, 10, 20)), d(2026, 10, 20)));
    CHECK(balanced(stage2));
    CHECK(contains(stage2, "\"weekendRatio\":3.0000"));
}

// ---------------- the command line ----------------

namespace {
    struct Session {
        Pesa app{":memory:"};
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        cli::Console io;
        cli::Context ctx;

        explicit Session(const std::string &input = "") : in(input), io(in, out, err, false), ctx{app, io} {
            app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 10000}, Date::today());
        }

        int run(const std::string &line) { return cli::runGuarded(ctx, cli::splitLine(line)); }
        [[nodiscard]] std::string output() const { return out.str(); }
        [[nodiscard]] std::string errors() const { return err.str(); }
    };
}

TEST_CASE("report: every window, your own dates, and the target calculator") {
    Session s;
    s.run("entry oneoff today 300 Lunch");
    for (const char *line: {"report", "report daily", "report weekly", "report monthly", "report period",
                            "report --from 2026-01-01 --to 2026-01-31", "report --from 2026-01-01"}) {
        s.out.str("");
        CHECK(s.run(line) == 0);
        CHECK(contains(s.output(), "Early Pace"));
    }
    s.out.str("");
    CHECK(s.run("report daily") == 0);
    CHECK(contains(s.output(), "Spent"));
    CHECK(contains(s.output(), "300"));
    CHECK(contains(s.output(), "Lunch") == false);                                // one-offs are grouped, not listed by name
    CHECK(contains(s.output(), "One-off"));
    CHECK(s.run("report --to 2026-01-31") == 1);
    CHECK(s.run("report bogus") == 1);
    CHECK(s.run("report weekly extra") == 2);

    s.out.str("");
    CHECK(s.run("report target 100,000 --deadline 2099-01-01") == 0);
    CHECK(contains(s.output(), "Target: Custom target"));
    CHECK(contains(s.output(), "Conservative"));
    CHECK(s.run("report target") == 1);
    CHECK(s.run("report target goal 99") == 1);
    CHECK(s.run("report target fund 99") == 1);
    CHECK(s.run("report target abc") == 1);

    s.out.str("");
    CHECK(s.run("report --json") == 0);
    CHECK(s.output().front() == '{');
    CHECK(balanced(s.output()));
    s.out.str("");
    CHECK(s.run("report target 100000 --json") == 0);
    CHECK(contains(s.output(), "\"etaMonths\""));
}

TEST_CASE("report target works for a goal and a fund") {
    Session s;
    s.run("savings newpot Trip --open");
    s.run("goal add 5,000 Tent --pot Trip --expiry 2099-01-01");
    s.run("fund add 50,000 Emergency --pot Trip");
    s.out.str("");
    CHECK(s.run("report target goal 1") == 0);
    CHECK(contains(s.output(), "Target: Tent"));
    CHECK(s.run("report target fund 1 --deadline 2099-06-01") == 0);
    CHECK(contains(s.output(), "Target: Emergency"));
}

TEST_CASE("the menu offers the report, the target calculator, set money aside and the goal pots") {
    Session s("2\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Report"));
    CHECK(contains(s.output(), "Target calculator"));

    Session savings("3\nq\n");
    savings.run("menu");
    CHECK(contains(savings.output(), "Set money aside"));
    Session goals("4\nq\n");
    goals.run("menu");
    CHECK(contains(goals.output(), "Goal waterfall & deadlines"));
}