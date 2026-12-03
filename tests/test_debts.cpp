//
// Created by lee on 12/3/26.
//
// FTracker/tests/test_debts.cpp
#include <doctest/doctest.h>

#include <pesa/pesa.h>

using pesa::Date;
using pesa::DebtDirection;
using pesa::DebtFilter;
using pesa::DebtStatus;
using pesa::Error;
using pesa::Frequency;
using pesa::IncomeMode;
using pesa::Pesa;

namespace {
    const Date kToday = Date::parse("2026-11-24");

    // An irregular income with 10,000 earned, and Main savings at 0.
    struct Fixture {
        Pesa app{":memory:"};
        Fixture() { app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 10000}, kToday); }

        pesa::DebtId owedToYou(const std::string &who, pesa::Money total, bool lentNow = false) {
            return app.debts().add({.direction = DebtDirection::OwedToYou, .who = who, .total = total,
                                    .moveMoneyNow = lentNow}, kToday);
        }

        pesa::DebtId youOwe(const std::string &who, pesa::Money total, bool receivedNow = false,
                            std::optional<pesa::PotId> pot = std::nullopt) {
            return app.debts().add({.direction = DebtDirection::YouOwe, .who = who, .total = total,
                                    .defaultPot = pot, .moveMoneyNow = receivedNow}, kToday);
        }

        [[nodiscard]] pesa::Money earned() const { return app.periods().summary(kToday).earnedRemaining(); }
    };
} // namespace

TEST_CASE("a debt that already existed moves no money") {
    Fixture f;
    const auto id = f.owedToYou("Joe", 10000);
    const auto debt = f.app.debts().find(id);
    REQUIRE(debt.has_value());
    CHECK(debt->who == "Joe");
    CHECK(debt->total == 10000);
    CHECK(debt->paid == 0);
    CHECK(debt->balanceLeft() == 10000);
    CHECK(debt->status == DebtStatus::Active);
    CHECK(debt->defaultPotName == "Earned");
    CHECK(f.earned() == 10000);
    CHECK(f.app.savings().total() == 0);
    CHECK(f.app.days().view(kToday).entries.empty());
}

TEST_CASE("lending money out takes it from earned or from a pot at once") {
    Fixture f;
    f.owedToYou("Joe", 4000, true);
    CHECK(f.earned() == 6000);                                       // an expense for today
    const auto day = f.app.days().view(kToday);
    REQUIRE(day.entries.size() == 1);
    CHECK(day.entries[0].name == "Lent to Joe");
    CHECK(day.entries[0].isOneOff());

    f.app.savings().add(kToday, f.app.savings().mainPot(), 9000, "Gift");
    f.app.debts().add({.direction = DebtDirection::OwedToYou, .who = "Kim", .total = 2500,
                       .defaultPot = f.app.savings().mainPot(), .moveMoneyNow = true}, kToday);
    CHECK(f.app.savings().total() == 6500);
    CHECK(f.earned() == 6000);                                       // earned untouched this time
    CHECK(f.app.savings().ledger().back().kind == pesa::LedgerKind::DebtOut);
}

TEST_CASE("borrowing adds the money to earned or to a pot at once") {
    Fixture f;
    f.youOwe("Sacco loan", 24000, true);
    CHECK(f.earned() == 34000);
    f.youOwe("Mum", 5000, true, f.app.savings().mainPot());
    CHECK(f.app.savings().total() == 5000);
    CHECK(f.app.savings().ledger().back().kind == pesa::LedgerKind::DebtIn);
}

TEST_CASE("being paid back reduces the balance, counts as income, and settles at zero") {
    Fixture f;
    const auto id = f.owedToYou("Joe", 10000);

    const auto first = f.app.debts().received(id, 4000, std::nullopt, kToday);
    CHECK(first.amount == 4000);
    CHECK(first.balanceLeft == 6000);
    CHECK_FALSE(first.settled);
    CHECK(first.potName == "Earned");
    CHECK(f.earned() == 14000);
    CHECK(f.app.periods().income().back().label == "Payment from Joe");

    CHECK_THROWS_AS(f.app.debts().received(id, 6001, std::nullopt, kToday), Error);   // more than is left
    CHECK_THROWS_AS(f.app.debts().received(id, 0, std::nullopt, kToday), Error);
    CHECK(f.app.debts().find(id)->paid == 4000);                                      // refused: nothing changed
    CHECK(f.earned() == 14000);

    const auto last = f.app.debts().received(id, std::nullopt, std::nullopt, kToday);  // no amount: what is left
    CHECK(last.amount == 6000);
    CHECK(last.settled);
    CHECK(f.app.debts().find(id)->status == DebtStatus::Settled);
    CHECK(f.app.debts().list().empty());                                               // settled: out of the active list
    CHECK(f.app.debts().list(DebtFilter::Settled).size() == 1);                        // but kept as history
    CHECK(f.app.debts().list(DebtFilter::All).size() == 1);
    CHECK(f.app.debts().payments(id).size() == 2);
    CHECK_THROWS_AS(f.app.debts().received(id, 1, std::nullopt, kToday), Error);       // already settled
}

TEST_CASE("paying a debt you owe: from earned it is an expense, from a pot it is a ledger line") {
    Fixture f;
    f.app.savings().add(kToday, f.app.savings().mainPot(), 20000, "Gift");
    const auto id = f.youOwe("Sacco loan", 24000);

    const auto fromEarned = f.app.debts().pay(id, 3000, std::nullopt, kToday);
    CHECK(fromEarned.balanceLeft == 21000);
    CHECK(f.earned() == 7000);
    CHECK(f.app.days().view(kToday).entries.back().name == "Payment to Sacco loan");

    const auto fromPot = f.app.debts().pay(id, 3000, f.app.savings().mainPot(), kToday);
    CHECK(fromPot.potName == "Main savings");
    CHECK(f.app.savings().total() == 17000);
    CHECK(f.earned() == 7000);                       // earned untouched by the second payment
    CHECK(f.app.debts().find(id)->paid == 6000);
}

TEST_CASE("a debt's own pot is used unless you say otherwise, and kEarnedPot overrides it") {
    Fixture f;
    f.app.savings().add(kToday, f.app.savings().mainPot(), 20000, "Gift");
    const auto id = f.youOwe("Sacco loan", 24000, false, f.app.savings().mainPot());

    f.app.debts().pay(id, 1000, std::nullopt, kToday);
    CHECK(f.app.savings().total() == 19000);
    f.app.debts().pay(id, 1000, pesa::kEarnedPot, kToday);
    CHECK(f.app.savings().total() == 19000);
    CHECK(f.earned() == 9000);
}

TEST_CASE("the usual payment is the default amount, but never more than what is left") {
    Fixture f;
    const auto id = f.app.debts().add({.direction = DebtDirection::OwedToYou, .who = "Joe", .total = 5000,
                                       .usualPayment = 2000}, kToday);
    CHECK(f.app.debts().received(id, std::nullopt, std::nullopt, kToday).amount == 2000);
    CHECK(f.app.debts().received(id, std::nullopt, std::nullopt, kToday).amount == 2000);
    CHECK(f.app.debts().received(id, std::nullopt, std::nullopt, kToday).amount == 1000);   // only 1,000 was left
}

TEST_CASE("a payment goes the right way round") {
    Fixture f;
    const auto owed = f.owedToYou("Joe", 1000);
    const auto owe = f.youOwe("Sacco", 1000);
    CHECK_THROWS_AS(f.app.debts().pay(owed, 100, std::nullopt, kToday), Error);
    CHECK_THROWS_AS(f.app.debts().received(owe, 100, std::nullopt, kToday), Error);
    CHECK_THROWS_AS(f.app.debts().received(9999, 100, std::nullopt, kToday), Error);
}

TEST_CASE("a repeating plan: due on its date, put off for a day, moved on by a payment or a skip") {
    Fixture f;
    const auto id = f.app.debts().add({.direction = DebtDirection::YouOwe, .who = "Sacco loan", .total = 24000,
                                       .usualPayment = 3000, .frequency = Frequency::Monthly,
                                       .nextDue = Date::parse("2026-11-20")}, kToday);
    CHECK(f.app.debts().due(Date::parse("2026-11-19")).empty());
    REQUIRE(f.app.debts().due(kToday).size() == 1);

    f.app.debts().notYet(id, kToday);                                       // asked again tomorrow
    CHECK(f.app.debts().due(kToday).empty());
    CHECK(f.app.debts().due(kToday.nextDay()).size() == 1);

    const auto paid = f.app.debts().pay(id, std::nullopt, std::nullopt, kToday);
    CHECK(paid.nextDue == Date::parse("2026-12-20"));                      // the day of the month is kept
    CHECK(f.app.debts().due(kToday).empty());

    CHECK(f.app.debts().skip(id, Date::parse("2026-12-21")) == Date::parse("2027-01-20"));
    CHECK(f.app.debts().find(id)->paid == 3000);                           // a skip moves no money
    CHECK_THROWS_AS(f.app.debts().notYet(9999, kToday), Error);
}

TEST_CASE("skipping needs a repeating plan with a date") {
    Fixture f;
    const auto once = f.app.debts().add({.direction = DebtDirection::OwedToYou, .who = "Joe", .total = 100,
                                         .nextDue = Date::parse("2026-11-20")}, kToday);
    CHECK_THROWS_AS(f.app.debts().skip(once, kToday), Error);                // a one-off date
    const auto noDate = f.app.debts().add({.direction = DebtDirection::OwedToYou, .who = "Kim", .total = 100,
                                           .frequency = Frequency::Monthly}, kToday);
    CHECK_THROWS_AS(f.app.debts().skip(noDate, kToday), Error);              // nothing expected
    CHECK(f.app.debts().due(Date::parse("2030-01-01")).size() == 1);         // only Joe: with no date Pesa never asks
}

TEST_CASE("a one-off date is used up by a part payment, and a settled debt has no date") {
    Fixture f;
    const auto id = f.app.debts().add({.direction = DebtDirection::OwedToYou, .who = "Joe", .total = 1000,
                                       .nextDue = Date::parse("2026-11-20")}, kToday);
    f.app.debts().received(id, 400, std::nullopt, kToday);
    CHECK_FALSE(f.app.debts().find(id)->nextDue.has_value());
    CHECK(f.app.debts().due(kToday).empty());
}

TEST_CASE("a pass-through: Joe pays you, part goes on to the Sacco, the rest is yours") {
    Fixture f;
    const auto joe = f.owedToYou("Joe", 10000);
    const auto sacco = f.youOwe("Sacco loan", 24000);

    const auto r = f.app.debts().passThrough(joe, sacco, 5000, 3000, f.app.savings().mainPot(), kToday);
    CHECK(r.received == 5000);
    CHECK(r.routed == 3000);
    CHECK(r.remainder == 2000);
    CHECK(r.remainderGoesTo == "Main savings");
    CHECK(f.app.debts().find(joe)->balanceLeft() == 5000);
    CHECK(f.app.debts().find(sacco)->balanceLeft() == 21000);
    CHECK(f.app.savings().total() == 2000);          // only what you kept is real money arriving
    CHECK(f.earned() == 10000);                      // the routed part never touched earned
}

TEST_CASE("a pass-through sends on as much as the other debt needs, by default") {
    Fixture f;
    const auto joe = f.owedToYou("Joe", 10000);
    const auto sacco = f.youOwe("Sacco loan", 3000);

    const auto r = f.app.debts().passThrough(joe, sacco, 5000, std::nullopt, std::nullopt, kToday);
    CHECK(r.routed == 3000);
    CHECK(r.remainder == 2000);
    CHECK(r.remainderGoesTo == "Earned");
    CHECK(r.toSettled);
    CHECK_FALSE(r.fromSettled);
    CHECK(f.earned() == 12000);

    const auto joeAgain = f.app.debts().passThrough(joe, f.youOwe("Mum", 9000), 1000, std::nullopt, std::nullopt, kToday);
    CHECK(joeAgain.remainder == 0);                  // all of it went on
    CHECK(joeAgain.remainderGoesTo.empty());
    CHECK(f.earned() == 12000);
}

TEST_CASE("a bad pass-through changes nothing") {
    Fixture f;
    const auto joe = f.owedToYou("Joe", 1000);
    const auto sacco = f.youOwe("Sacco loan", 5000);
    CHECK_THROWS_AS(f.app.debts().passThrough(joe, sacco, 1500, std::nullopt, std::nullopt, kToday), Error);   // Joe owes 1,000
    CHECK_THROWS_AS(f.app.debts().passThrough(joe, sacco, 500, 600, std::nullopt, kToday), Error);              // 600 > 500
    CHECK_THROWS_AS(f.app.debts().passThrough(sacco, joe, 500, std::nullopt, std::nullopt, kToday), Error);     // wrong way round
    CHECK(f.app.debts().find(joe)->paid == 0);
    CHECK(f.app.debts().find(sacco)->paid == 0);

    // All or nothing: there is no open period, so the remainder cannot go to earned, and Joe's payment is not kept.
    Pesa bare(":memory:");
    const auto a = bare.debts().add({.direction = DebtDirection::OwedToYou, .who = "Joe", .total = 1000}, kToday);
    const auto b = bare.debts().add({.direction = DebtDirection::YouOwe, .who = "Sacco", .total = 300}, kToday);
    CHECK_THROWS_AS(bare.debts().passThrough(a, b, 500, std::nullopt, std::nullopt, kToday), Error);
    CHECK(bare.debts().find(a)->paid == 0);
    CHECK(bare.debts().find(b)->paid == 0);
    CHECK(bare.debts().payments(a).empty());
}

TEST_CASE("the net position counts only active debts, and a deleted debt disappears") {
    Fixture f;
    const auto joe = f.owedToYou("Joe", 10000);
    f.youOwe("Sacco loan", 24000);
    f.app.debts().received(joe, 4000, std::nullopt, kToday);

    auto pos = f.app.debts().position();
    CHECK(pos.owedToYou == 6000);
    CHECK(pos.youOwe == 24000);
    CHECK(pos.net() == -18000);

    f.app.debts().received(joe, 6000, std::nullopt, kToday);                // settled: no longer counted
    CHECK(f.app.debts().position().owedToYou == 0);

    const auto sacco = f.app.debts().list()[0].id;
    f.app.debts().remove(sacco);
    CHECK(f.app.debts().list().empty());
    CHECK_FALSE(f.app.debts().find(sacco).has_value());
    CHECK_THROWS_AS(f.app.debts().remove(sacco), Error);
    CHECK(f.app.debts().position().youOwe == 0);
}

TEST_CASE("bad debts are refused and leave nothing behind") {
    Fixture f;
    CHECK_THROWS_AS(f.owedToYou("  ", 100), Error);
    CHECK_THROWS_AS(f.owedToYou("Joe", 0), Error);
    CHECK_THROWS_AS(f.app.debts().add({.who = "Joe", .total = 100, .usualPayment = 0}, kToday), Error);
    CHECK_THROWS_AS(f.app.debts().add({.who = "Joe", .total = 100, .frequency = Frequency::WithPay}, kToday), Error);
    CHECK_THROWS_AS(f.app.debts().add({.who = "Joe", .total = 100, .defaultPot = 9999}, kToday), Error);
    CHECK(f.app.debts().list(DebtFilter::All).empty());
    CHECK(f.earned() == 10000);

    // Lending needs money to come from somewhere real: a missing pot undoes the whole thing.
    CHECK_THROWS_AS(f.app.debts().add({.who = "Joe", .total = 100, .defaultPot = 9999, .moveMoneyNow = true}, kToday), Error);
    CHECK(f.app.debts().list(DebtFilter::All).empty());
}

TEST_CASE("debt events are written to the log") {
    Fixture f;
    const auto id = f.owedToYou("Joe", 3000, true);
    f.app.debts().received(id, 1000, std::nullopt, kToday);
    bool added = false, paid = false;
    for (const auto &e: f.app.log().list(pesa::LogFilter::All, 50)) {
        if (e.message.find("Owed to you: Joe, KES 3,000. Lent today") != std::string::npos) added = true;
        if (e.message.find("Joe paid back KES 1,000") != std::string::npos) paid = true;
    }
    CHECK(added);
    CHECK(paid);
}