//
// Created by lee on 12/3/26.
//
// FTracker/tests/test_cli_debts.cpp
#include <doctest/doctest.h>

#include <cli/commands.h>

#include <sstream>

namespace {
    // A pretend terminal: `input` is what the person types, output is collected.
    struct Session {
        pesa::Pesa app{":memory:"};
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        cli::Console io;
        cli::Context ctx;

        explicit Session(const std::string &input = "") : in(input), io(in, out, err, false), ctx{app, io} {
            app.completeSetup({.mode = pesa::IncomeMode::Irregular, .startingBalance = 10000}, pesa::Date::today());
        }

        int run(const std::string &line) { return cli::runGuarded(ctx, cli::splitLine(line)); }
        [[nodiscard]] std::string output() const { return out.str(); }
        [[nodiscard]] std::string errors() const { return err.str(); }
        [[nodiscard]] pesa::Money earned() const { return app.periods().summary(pesa::Date::today()).earnedRemaining(); }
    };

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
} // namespace

TEST_CASE("debt one-liners: add, list, get paid back, pay, and the net position") {
    Session s;
    CHECK(s.run("debt add owed 10,000 Joe --lent-now") == 0);
    CHECK(s.earned() == 0);                              // the loan left earned today
    CHECK(s.run("debt add owe 24,000 Sacco loan --usual 3,000 --next 2099-01-20") == 0);
    CHECK(s.earned() == 0);                              // a debt that already existed moves nothing

    const auto sacco = s.app.debts().find(2);
    REQUIRE(sacco.has_value());
    CHECK(sacco->who == "Sacco loan");                   // words after the total form the name
    CHECK(sacco->frequency == pesa::Frequency::Monthly); // a date and no --often: monthly
    CHECK(sacco->usualPayment == 3000);

    s.out.str("");
    CHECK(s.run("debt list") == 0);
    CHECK(contains(s.output(), "Joe"));
    CHECK(contains(s.output(), "Sacco loan"));
    CHECK(contains(s.output(), "net -14,000"));

    CHECK(s.run("debt got 1 4,000") == 0);
    CHECK(s.earned() == 4000);
    CHECK(s.run("debt pay 2") == 0);                     // the usual payment: 3,000
    CHECK(s.app.debts().find(2)->paid == 3000);
    CHECK(s.earned() == 1000);
    CHECK(s.run("debt got 2 100") == 1);                 // Sacco is a debt you owe
    CHECK(contains(s.errors(), "debt pay"));
    CHECK(s.run("debt got 1 999,999") == 1);             // more than is left
}

TEST_CASE("debt add asks for what is missing, and only asks about a plan that has a date") {
    Session s("1\nJoe\n10,000\n\n\n");   // someone owes me; who; total; no usual payment; no date (so no 'how often')
    CHECK(s.run("debt add") == 0);
    const auto joe = s.app.debts().find(1);
    REQUIRE(joe.has_value());
    CHECK(joe->who == "Joe");
    CHECK(joe->total == 10000);
    CHECK(joe->direction == pesa::DebtDirection::OwedToYou);
    CHECK_FALSE(joe->nextDue.has_value());
    CHECK_FALSE(contains(s.output(), "How often"));

    Session planned("2\nSacco\n24,000\n3,000\n2099-01-20\n3\n");   // I owe; ...; usual; date; every 3 months
    CHECK(planned.run("debt add") == 0);
    CHECK(planned.app.debts().find(1)->frequency == pesa::Frequency::Quarterly);
    CHECK(planned.app.debts().find(1)->nextDue == pesa::Date::parse("2099-01-20"));
}

TEST_CASE("debt add refuses mixed-up flags") {
    Session s;
    CHECK(s.run("debt add owed 100 Joe --lent-now --received-now") == 1);
    CHECK(s.run("debt add owe 100 Sacco --lent-now") == 1);
    CHECK(s.run("debt add owed 100 Joe --received-now") == 1);
    CHECK(s.run("debt add sideways 100 Joe") == 1);
    CHECK(s.run("debt add owed 100 Joe --often fortnightly") == 1);
    CHECK(s.app.debts().list(pesa::DebtFilter::All).empty());
    CHECK(s.earned() == 10000);
}

TEST_CASE("a debt can pay into a pot, and --pot earned overrides the debt's own pot") {
    Session s;
    s.app.savings().add(pesa::Date::today(), s.app.savings().mainPot(), 5000, "Gift");
    CHECK(s.run("debt add owed 3,000 Kim --pot \"Main savings\"") == 0);
    CHECK(s.run("debt got 1 1,000") == 0);               // goes to the debt's own pot
    CHECK(s.app.savings().total() == 6000);
    CHECK(s.run("debt got 1 500 --pot earned") == 0);    // overridden: earned
    CHECK(s.app.savings().total() == 6000);
    CHECK(s.earned() == 10500);
    CHECK(s.run("debt got 1 100 --pot Nowhere") == 1);
}

TEST_CASE("debt passthrough routes part of a payment on and keeps the rest") {
    Session s;
    CHECK(s.run("debt add owed 10,000 Joe") == 0);
    CHECK(s.run("debt add owe 24,000 Sacco loan") == 0);
    CHECK(s.run("debt passthrough 1 2 5,000 --route 3,000") == 0);
    CHECK(s.app.debts().find(1)->balanceLeft() == 5000);
    CHECK(s.app.debts().find(2)->balanceLeft() == 21000);
    CHECK(s.earned() == 12000);                          // only the 2,000 you kept
    CHECK(contains(s.output(), "went straight on to Sacco loan"));
    CHECK(s.run("debt passthrough 2 1 100") == 1);       // wrong way round
}

TEST_CASE("debt history, skip, later and delete") {
    Session s;
    s.run("debt add owe 1,200 Mum --usual 400 --next 2099-01-10 --often monthly");
    s.run("debt pay 1");
    s.out.str("");
    CHECK(s.run("debt history 1") == 0);
    CHECK(contains(s.output(), "400"));
    CHECK(s.run("debt skip 1") == 0);
    CHECK(s.run("debt later 1") == 0);
    CHECK(s.run("debt delete 1") == 0);
    CHECK(s.run("debt delete 1") == 1);                  // already gone
    CHECK(s.run("debt got") == 1);                       // nothing left to pick from
}

TEST_CASE("a debt payment that came due is asked about on launch, and only reminded about in a script") {
    const auto yesterday = pesa::Date::today().previousDay();
    Session ask("1\n\n");                                // "Yes, I paid", then Enter for the usual amount
    ask.app.debts().add({.direction = pesa::DebtDirection::YouOwe, .who = "Sacco loan", .total = 24000,
                         .usualPayment = 3000, .frequency = pesa::Frequency::Monthly, .nextDue = yesterday},
                        pesa::Date::today());
    cli::runStartup(ask.ctx, true);
    CHECK(contains(ask.output(), "Payment due?"));
    CHECK(ask.app.debts().find(1)->paid == 3000);
    CHECK(ask.app.debts().find(1)->nextDue == yesterday.addMonths(1));

    Session script("");
    script.app.debts().add({.direction = pesa::DebtDirection::OwedToYou, .who = "Joe", .total = 500,
                            .nextDue = yesterday}, pesa::Date::today());
    cli::runStartup(script.ctx, false);                  // a script run: a reminder, no questions
    CHECK(contains(script.errors(), "A debt payment is due: Joe"));
    CHECK(script.app.debts().find(1)->paid == 0);

    Session later("3\n");                                // yesterday's one-off: yes / not yet / remove -> "Not yet"
    later.app.debts().add({.direction = pesa::DebtDirection::OwedToYou, .who = "Kim", .total = 500,
                           .nextDue = yesterday}, pesa::Date::today());
    cli::runStartup(later.ctx, true);
    CHECK(later.app.debts().due(pesa::Date::today()).empty());   // put off until tomorrow
}

TEST_CASE("help lists the debt commands") {
    Session s;
    CHECK(s.run("help") == 0);
    CHECK(contains(s.output(), "debt passthrough"));
}