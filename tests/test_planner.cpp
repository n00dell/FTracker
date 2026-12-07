//
// Created by lee on 12/3/26.
//
//
// FTracker/tests/test_planner.cpp
// Safe to spend: what you can use per day, per week or for the whole period.
#include <doctest/doctest.h>

#include <pesa/pesa.h>

using pesa::Date;
using pesa::Error;
using pesa::FundedFrom;
using pesa::Horizon;
using pesa::IncomeMode;
using pesa::Pesa;
using pesa::RuleKind;
using pesa::Schedule;
using pesa::TimeOfDay;
using pesa::WeekdaySet;

namespace {
    const Date kStart = Date::parse("2026-11-20");
    const Date kToday = Date::parse("2026-11-24");
    const Date kPayday = Date::parse("2026-12-04");   // 10 days: 24 Nov to 3 Dec
    const TimeOfDay kEvening{21, 0};

    Date day(int month, int d) { return Date::from(2026, month, d); }

    // 40,000 earned on 24 Nov, payday 4 Dec. Matatu (50) is available but has no rule until a test adds one.
    struct Fixture {
        Pesa app{":memory:"};
        pesa::ItemId matatu = 0;

        explicit Fixture(const Date &payday = kPayday) {
            app.completeSetup({.mode = IncomeMode::Regular, .pay = 70000, .payday = payday, .startingBalance = 40000},
                              kStart);
            const auto cat = app.categories().add("Transport");
            matatu = app.items().add({.categoryId = cat, .name = "Matatu", .defaultAmount = 50});
        }

        void dailyMatatu() {
            app.rules().add({.name = "Daily", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                             .effectiveFrom = day(11, 1), .effectiveTo = std::nullopt, .itemIds = {matatu}});
        }

        [[nodiscard]] pesa::SafeToSpend safe() const { return app.planner().safeToSpend(kToday); }
    };
} // namespace

TEST_CASE("with nothing scheduled the whole balance is shared over the days left") {
    Fixture f;
    const auto s = f.safe();
    CHECK(s.days == 10);
    CHECK(s.windowEnd == day(12, 3));          // the day before payday: an entry on payday is the next period's
    CHECK_FALSE(s.fixedWindow);
    CHECK(s.earnedRemaining == 40000);
    CHECK(s.committed == 0);
    CHECK(s.perDay == 4000);
    CHECK(s.perWeek == 28000);
    CHECK(s.perPeriod == 40000);
    CHECK(s.overBy == 0);
    CHECK(s.pick(Horizon::Day) == 4000);
    CHECK(s.pick(Horizon::Week) == 28000);
    CHECK(s.pick(Horizon::Period) == 40000);
}

TEST_CASE("rules that have not posted yet are committed, and posting them changes nothing") {
    Fixture f;
    f.dailyMatatu();

    const auto before = f.safe();                 // today is not posted yet: 10 days of 50
    CHECK(before.committedRules == 500);
    CHECK(before.perDay == 3950);

    f.app.dailyJob().run(kToday, kEvening);       // posts today: earned 39,950, nine days still to come
    const auto after = f.safe();
    CHECK(after.earnedRemaining == 39950);
    CHECK(after.committedRules == 450);
    CHECK(after.perDay == 3950);                  // the same promise, now that part of it is spent
    CHECK(after.spentToday == 50);
}

TEST_CASE("skips, adjust rules, a paused rule and an item past its last day are all respected") {
    {
        Fixture f;
        f.dailyMatatu();
        f.app.skips().add({.name = "Trip", .from = day(11, 26), .to = day(11, 27), .items = {f.matatu}}, kToday);
        CHECK(f.safe().committedRules == 400);    // 8 of the 10 days
    }
    {
        Fixture f;
        f.dailyMatatu();
        f.app.rules().addAdjustment({.name = "Fare rise", .effectiveFrom = day(11, 26), .effectiveTo = day(11, 27),
                                     .itemIds = {f.matatu}, .kind = RuleKind::Adjust, .extra = 10}, kToday);
        CHECK(f.safe().committedRules == 8 * 50 + 2 * 60);
    }
    {
        Fixture f;
        f.dailyMatatu();
        f.app.rules().setActive(1, false);
        CHECK(f.safe().committedRules == 0);
    }
    {
        Fixture f;
        f.dailyMatatu();
        f.app.items().setExpiry(f.matatu, day(11, 26));   // last day: 24, 25, 26
        CHECK(f.safe().committedRules == 150);
    }
    {
        Fixture f;
        f.dailyMatatu();
        f.app.settings().setAutoPostEnabled(false);       // nothing will post by itself
        CHECK(f.safe().committedRules == 0);
    }
}

TEST_CASE("an item in two rules is committed once a day") {
    Fixture f;
    f.dailyMatatu();
    f.app.rules().add({.name = "Also Mondays", .schedule = Schedule::weekly(WeekdaySet{pesa::Weekday::Tue}),
                       .effectiveFrom = day(11, 1), .effectiveTo = std::nullopt, .itemIds = {f.matatu}});
    CHECK(f.safe().committedRules == 500);
}

TEST_CASE("entries you dated ahead and goals that fall due are committed, but only from earned and only inside the window") {
    Fixture f;
    f.app.entries().addOneOff(day(11, 28), "Wedding", 700);
    f.app.entries().addOneOff(day(11, 28), "Paid from savings", 300, FundedFrom::Savings);   // not earned
    f.app.entries().addOneOff(day(12, 3), "Last day", 100);                                // inside
    f.app.entries().addOneOff(day(12, 4), "On payday", 900);                               // the next period's
    CHECK(f.safe().committedEntries == 800);

    f.app.goals().add({.name = "Desk", .amount = 2000, .priority = 1, .dueDate = day(12, 1)});
    f.app.goals().add({.name = "Late", .amount = 5000, .priority = 2, .dueDate = day(12, 10)});            // after the window
    f.app.goals().add({.name = "Guitar", .amount = 30000, .priority = 3, .dueDate = day(12, 1),
                       .fundedFrom = FundedFrom::Savings});                                                  // not earned
    f.app.goals().add({.name = "Gift", .amount = 1500, .priority = 4, .dueDate = day(12, 1),
                       .fundedFrom = FundedFrom::Earned, .donated = true});                                  // takes nothing
    f.app.goals().add({.name = "No date", .amount = 900, .priority = 5});
    const auto s = f.safe();
    CHECK(s.committedGoals == 2000);
    CHECK(s.committed == 2800);
    CHECK(s.perPeriod == 40000 - 2800);
}

TEST_CASE("an item you added by hand on a future day is not counted twice with its rule") {
    Fixture f;
    f.dailyMatatu();
    f.app.entries().addFromItem(day(11, 28), f.matatu, 80);   // the job will not post Matatu on the 28th
    const auto s = f.safe();
    CHECK(s.committedRules == 9 * 50);
    CHECK(s.committedEntries == 80);
}

TEST_CASE("when committed spending is more than you have, nothing is safe and the shortfall is shown") {
    Fixture f;
    f.app.entries().addOneOff(day(11, 28), "Rent", 50000);
    const auto s = f.safe();
    CHECK(s.perDay == 0);
    CHECK(s.perWeek == 0);
    CHECK(s.perPeriod == 0);
    CHECK(s.overBy == 10000);
}

TEST_CASE("a short window gives a week figure of only the days left") {
    Fixture f(day(11, 27));      // 3 days: 24, 25, 26
    const auto s = f.safe();
    CHECK(s.days == 3);
    CHECK(s.perDay == 13333);
    CHECK(s.perWeek == 13333 * 3);
}

TEST_CASE("irregular income and a late payday use a fixed 30 days") {
    {
        Pesa app(":memory:");
        app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 30000}, kStart);
        const auto s = app.planner().safeToSpend(kToday);
        CHECK(s.fixedWindow);
        CHECK_FALSE(s.late);
        CHECK(s.days == 30);
        CHECK(s.windowEnd == kToday.addDays(29));
        CHECK(s.perDay == 1000);
        CHECK(s.perWeek == 7000);
        CHECK(s.perPeriod == 30000);
    }
    {
        Pesa app(":memory:");
        app.completeSetup({.mode = IncomeMode::Regular, .pay = 70000, .payday = day(11, 22), .startingBalance = 30000},
                          Date::parse("2026-11-10"));
        const auto s = app.planner().safeToSpend(kToday);   // the payday passed two days ago
        CHECK(s.fixedWindow);
        CHECK(s.late);
        CHECK(s.days == 30);
    }
}

TEST_CASE("the planner needs an open period, and the preferred horizon is a saved setting") {
    Pesa app(":memory:");
    CHECK_THROWS_AS((void)app.planner().safeToSpend(kToday), Error);

    CHECK(app.settings().safeHorizon() == Horizon::Day);
    app.settings().setSafeHorizon(Horizon::Week);
    CHECK(app.settings().safeHorizon() == Horizon::Week);
    app.settings().setSafeHorizon(Horizon::Period);
    CHECK(app.settings().safeHorizon() == Horizon::Period);
}
