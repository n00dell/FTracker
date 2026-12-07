//
// Created by lee on 12/3/26.
//
//
// FTracker/tests/test_undo_paid.cpp
// Undoing "I got paid".
#include <doctest/doctest.h>

#include <pesa/pesa.h>

using pesa::Date;
using pesa::Error;
using pesa::IncomeMode;
using pesa::Mode;
using pesa::Pesa;

namespace {
    const Date kStart = Date::parse("2026-10-25");
    const Date kPayday = Date::parse("2026-11-24");

    // A salary of 70,000 due on 24 Nov, with 12,000 in hand on 25 Oct.
    struct Fixture {
        Pesa app{":memory:"};
        Fixture() {
            app.completeSetup({.mode = IncomeMode::Regular, .pay = 70000, .payday = kPayday, .startingBalance = 12000},
                              kStart);
        }
    };

    bool logged(const Pesa &app, const std::string &part) {
        for (const auto &e: app.log().list(pesa::LogFilter::All, 200)) {
            if (e.message.find(part) != std::string::npos) return true;
        }
        return false;
    }
}

TEST_CASE("undo puts the period, the income and the savings back exactly as they were") {
    Fixture f;
    f.app.entries().addOneOff(kStart.addDays(1), "Lunch", 500);
    f.app.periods().markPaid({.paidOn = kPayday});
    REQUIRE(f.app.savings().total() == 11500);
    REQUIRE(f.app.periods().current()->start == kPayday);

    const auto preview = f.app.periods().undoLastPaid(Mode::Preview);
    CHECK(preview.paidOn == kPayday);
    CHECK(preview.periodStart == kStart);
    CHECK(preview.payRemoved == 70000);
    CHECK(preview.remainderReversed == 11500);
    CHECK(f.app.periods().current()->start == kPayday);      // a preview changes nothing
    CHECK(f.app.savings().total() == 11500);

    const auto done = f.app.periods().undoLastPaid();
    CHECK(done.payRemoved == 70000);
    CHECK(f.app.periods().current()->start == kStart);
    CHECK(f.app.periods().current()->isOpen());
    CHECK_FALSE(f.app.periods().current()->remainder.has_value());
    CHECK(f.app.periods().history().empty());
    CHECK(f.app.savings().total() == 0);
    CHECK(f.app.periods().income().size() == 1);              // only the starting balance
    CHECK(f.app.periods().summary(kStart.addDays(2)).earnedRemaining() == 11500);
    CHECK(logged(f.app, "Undid \"I got paid\""));

    CHECK_THROWS_AS(f.app.periods().undoLastPaid(), Error);   // the first period was not opened by a pay
    f.app.periods().markPaid({.paidOn = kPayday});             // and paying again works
    CHECK(f.app.savings().total() == 11500);
}

TEST_CASE("money that came with the pay is removed, including what went into a pot") {
    Fixture f;
    const auto sacco = f.app.savings().addPot("Sacco", pesa::PotKind::Tied);
    f.app.income().addSource({.name = "Dad allowance", .usualAmount = 3000, .frequency = pesa::Frequency::WithPay});
    f.app.income().addSource({.name = "Contribution", .usualAmount = 1000, .frequency = pesa::Frequency::WithPay,
                              .potId = sacco});
    f.app.periods().markPaid({.paidOn = kPayday});
    REQUIRE(f.app.savings().findPot(sacco)->balance == 1000);

    const auto done = f.app.periods().undoLastPaid();
    CHECK(done.potLinesRemoved == 1);
    CHECK(done.payRemoved == 73000);
    CHECK(f.app.savings().findPot(sacco)->balance == 0);
    CHECK(f.app.periods().income().size() == 1);
}

TEST_CASE("money you added after getting paid stays, and counts in the reopened period") {
    Fixture f;
    f.app.periods().markPaid({.paidOn = kPayday});
    f.app.periods().addIncome(kPayday.addDays(1), "Gift", 5000);
    f.app.savings().moveToEarned(kPayday.addDays(2), f.app.savings().mainPot(), 2000);

    const auto done = f.app.periods().undoLastPaid();
    CHECK(done.addedSinceKept == 3);                          // the gift, the move's income and its ledger line
    CHECK(f.app.periods().current()->start == kStart);
    CHECK(f.app.periods().summary(kPayday.addDays(3)).income == 12000 + 5000 + 2000);
    CHECK(f.app.savings().total() == -2000);                   // the leftover is gone, the move stays
}

TEST_CASE("an overspend that was carried forward or taken from savings is reversed") {
    {
        Fixture f;
        f.app.settings().setShortfallPolicy(pesa::ShortfallPolicy::CarryForward);
        f.app.entries().addOneOff(kStart.addDays(1), "Big spend", 15000);
        f.app.periods().markPaid({.paidOn = kPayday});
        REQUIRE(f.app.days().view(kPayday).entries.size() == 1);

        const auto done = f.app.periods().undoLastPaid();
        CHECK(done.carriedForwardRemoved);
        CHECK(f.app.days().view(kPayday).entries.empty());
        CHECK(f.app.days().savedResult(kPayday) == 0);
        CHECK(f.app.periods().summary(kStart.addDays(2)).earnedRemaining() == -3000);
    }
    {
        Fixture f;
        f.app.settings().setShortfallPolicy(pesa::ShortfallPolicy::TakeFromSavings);
        f.app.entries().addOneOff(kStart.addDays(1), "Big spend", 15000);
        f.app.periods().markPaid({.paidOn = kPayday});
        REQUIRE(f.app.savings().total() == -3000);

        const auto done = f.app.periods().undoLastPaid();
        CHECK(done.remainderReversed == -3000);
        CHECK(f.app.savings().total() == 0);
    }
}

TEST_CASE("auto-pay that caught up several paydays is undone one at a time") {
    Fixture f;
    const auto done = f.app.periods().autoPayIfDue(Date::parse("2027-01-30"));
    REQUIRE(done.size() == 3);
    CHECK(f.app.periods().current()->start == Date::parse("2027-01-24"));

    f.app.periods().undoLastPaid();
    CHECK(f.app.periods().current()->start == Date::parse("2026-12-24"));
    f.app.periods().undoLastPaid();
    CHECK(f.app.periods().current()->start == kPayday);
    f.app.periods().undoLastPaid();
    CHECK(f.app.periods().current()->start == kStart);
    CHECK(f.app.savings().total() == 0);
    CHECK_THROWS_AS(f.app.periods().undoLastPaid(), Error);
}
