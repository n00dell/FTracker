//
// Created by lee on 12/10/26.
//
// FTracker/tests/test_budgets.cpp
// Per-category budgets: the status rule, what counts as spending, and the CLI output.
#include <doctest/doctest.h>

#include <cli/commands.h>
#include <cli/display.h>
#include <pesa/pesa.h>

#include <sstream>

using pesa::BudgetState;
using pesa::Date;
using pesa::Error;
using pesa::IncomeMode;
using pesa::Pesa;

namespace {
    const Date kStart = Date::parse("2026-11-20");
    const Date kToday = Date::parse("2026-11-24");

    Date day(int d) { return Date::from(2026, 11, d); }

    // An open period from 20 Nov. Food has Lunch (250); Transport has Matatu (50).
    struct Fixture {
        Pesa app{":memory:"};
        pesa::CategoryId food = 0;
        pesa::CategoryId transport = 0;
        pesa::ItemId lunch = 0;
        pesa::ItemId matatu = 0;

        Fixture() {
            app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 100000}, kStart);
            food = app.categories().add("Food");
            transport = app.categories().add("Transport");
            lunch = app.items().add({.categoryId = food, .name = "Lunch", .defaultAmount = 250});
            matatu = app.items().add({.categoryId = transport, .name = "Matatu", .defaultAmount = 50});
        }

        [[nodiscard]] pesa::BudgetStatus status(pesa::CategoryId id) const {
            for (auto &b: app.categories().budgetStatuses(kToday)) {
                if (b.category.id == id) return b;
            }
            FAIL("category " << id << " has no budget");
            return {};
        }
    };

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
} // namespace

TEST_CASE("the status rule at its boundaries") {
    // budget 10,000 at 80%: the threshold is 8,000
    CHECK(pesa::budgetState(7999, 10000, 80) == BudgetState::OnTrack);
    CHECK(pesa::budgetState(8000, 10000, 80) == BudgetState::Approaching);   // == threshold
    CHECK(pesa::budgetState(9999, 10000, 80) == BudgetState::Approaching);
    CHECK(pesa::budgetState(10000, 10000, 80) == BudgetState::Approaching);  // == budget is not "exceeded"
    CHECK(pesa::budgetState(10001, 10000, 80) == BudgetState::Exceeded);     // > budget
    CHECK(pesa::budgetState(0, 10000, 80) == BudgetState::OnTrack);

    // a custom threshold moves the line
    CHECK(pesa::budgetState(8999, 10000, 90) == BudgetState::OnTrack);
    CHECK(pesa::budgetState(9000, 10000, 90) == BudgetState::Approaching);

    // 100% means "only warn at the budget itself"; 1% warns almost at once
    CHECK(pesa::budgetState(9999, 10000, 100) == BudgetState::OnTrack);
    CHECK(pesa::budgetState(10000, 10000, 100) == BudgetState::Approaching);
    CHECK(pesa::budgetState(100, 10000, 1) == BudgetState::Approaching);

    // no rounding surprises: 80% of 1,001 is 800.8, so 800 is still on track and 801 approaching
    CHECK(pesa::budgetState(800, 1001, 80) == BudgetState::OnTrack);
    CHECK(pesa::budgetState(801, 1001, 80) == BudgetState::Approaching);
}

TEST_CASE("setting, changing and clearing a budget, with the default threshold of 80") {
    Fixture f;
    CHECK(f.app.categories().budgetStatuses(kToday).empty());                 // unbudgeted: nothing to show
    CHECK_FALSE(f.app.categories().find(f.food)->budgetAmount.has_value());
    CHECK(f.app.categories().find(f.food)->approachingPercent == 80);

    f.app.categories().setBudget(f.food, 12000);
    CHECK(f.app.categories().find(f.food)->budgetAmount == 12000);
    CHECK(f.app.categories().find(f.food)->approachingPercent == 80);

    f.app.categories().setBudget(f.food, 15000, 90);
    CHECK(f.app.categories().find(f.food)->approachingPercent == 90);
    f.app.categories().setBudget(f.food, 16000);                              // no percent: keeps the 90
    CHECK(f.app.categories().find(f.food)->approachingPercent == 90);
    f.app.categories().setApproachingPercent(f.food, 70);
    CHECK(f.app.categories().find(f.food)->approachingPercent == 70);

    f.app.categories().clearBudget(f.food);
    CHECK_FALSE(f.app.categories().find(f.food)->budgetAmount.has_value());
    CHECK(f.app.categories().find(f.food)->approachingPercent == 80);         // back to the default
    CHECK(f.app.categories().budgetStatuses(kToday).empty());
}

TEST_CASE("bad budgets are refused and change nothing") {
    Fixture f;
    CHECK_THROWS_AS(f.app.categories().setBudget(f.food, 0), Error);
    CHECK_THROWS_AS(f.app.categories().setBudget(f.food, -5), Error);
    CHECK_THROWS_AS(f.app.categories().setBudget(f.food, 1000, 0), Error);
    CHECK_THROWS_AS(f.app.categories().setBudget(f.food, 1000, 101), Error);
    CHECK_THROWS_AS(f.app.categories().setBudget(9999, 1000), Error);
    CHECK_THROWS_AS(f.app.categories().setApproachingPercent(f.food, 90), Error);   // no budget yet
    CHECK_THROWS_AS(f.app.categories().clearBudget(9999), Error);
    CHECK_FALSE(f.app.categories().find(f.food)->budgetAmount.has_value());

    f.app.categories().remove(f.transport);                                          // a deleted category
    CHECK_THROWS_AS(f.app.categories().setBudget(f.transport, 1000), Error);
}

TEST_CASE("spending is measured on the real entries, at each boundary") {
    Fixture f;
    f.app.entries().addFromItem(day(22), f.lunch, 800);                       // Food spent: 800

    f.app.categories().setBudget(f.food, 1000);                               // threshold 80% = 800
    CHECK(f.status(f.food).spent == 800);
    CHECK(f.status(f.food).state == BudgetState::Approaching);                // spent == threshold

    f.app.categories().setBudget(f.food, 1001);                               // threshold 800.8
    CHECK(f.status(f.food).state == BudgetState::OnTrack);

    f.app.categories().setBudget(f.food, 800);                                // spent == budget
    CHECK(f.status(f.food).state == BudgetState::Approaching);
    CHECK(f.status(f.food).over() == 0);
    CHECK(f.status(f.food).left() == 0);

    f.app.categories().setBudget(f.food, 799);                                // spent > budget
    CHECK(f.status(f.food).state == BudgetState::Exceeded);
    CHECK(f.status(f.food).over() == 1);

    f.app.categories().setBudget(f.food, 1000, 100);                          // 100%: warns only at the budget
    CHECK(f.status(f.food).state == BudgetState::OnTrack);
    CHECK(f.status(f.food).left() == 200);
}

TEST_CASE("skipped entries, one-offs, fee lines, other periods and the future do not count") {
    Fixture f;
    f.app.rules().add({.name = "Daily", .schedule = pesa::Schedule::weekly(pesa::WeekdaySet::everyDay()),
                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                       .itemIds = {f.matatu}});
    for (int d = 20; d <= 24; ++d) f.app.dailyJob().run(day(d), pesa::TimeOfDay{21, 0});   // 5 x 50 = 250
    f.app.categories().setBudget(f.transport, 1000);
    CHECK(f.status(f.transport).spent == 250);

    f.app.skips().add({.name = "Trip", .from = day(22), .to = day(23), .categories = {f.transport}}, kToday);
    CHECK(f.status(f.transport).spent == 150);                                // two days turned grey

    f.app.entries().addOneOff(day(24), "Uncle Bill's wedding", 5000);         // no category
    f.app.entries().addFromItem(day(25), f.matatu, 999);                      // tomorrow: not spent yet
    f.app.entries().addFromItem(day(19), f.matatu, 999);                      // before this period began
    CHECK(f.status(f.transport).spent == 150);

    // An M-Pesa fee line is its own uncategorised entry, so it never inflates the category.
    const auto mpesa = f.app.wallets().add("M-Pesa", pesa::FeeSchedule::mpesaSendMoney());
    f.app.categories().setBudget(f.food, 5000);
    f.app.entries().addFromItem(day(24), f.lunch, 250, pesa::FundedFrom::Earned, mpesa);   // 250 + fee 7
    CHECK(f.status(f.food).spent == 250);
}

TEST_CASE("spending paid from savings counts, and paused categories are still reported") {
    Fixture f;
    f.app.categories().setBudget(f.food, 1000);
    f.app.entries().addFromItem(day(24), f.lunch, 300, pesa::FundedFrom::Savings);
    CHECK(f.status(f.food).spent == 300);

    f.app.categories().setActive(f.food, false);
    CHECK_FALSE(f.status(f.food).category.isActive);                          // listed, flagged as paused
    f.app.categories().remove(f.food);
    CHECK(f.app.categories().budgetStatuses(kToday).empty());                 // deleted: gone
}

TEST_CASE("without an open period there is nothing to measure") {
    Pesa app(":memory:");
    const auto food = app.categories().add("Food");
    app.categories().setBudget(food, 1000);
    CHECK(app.categories().budgetStatuses(kToday).empty());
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
} // namespace

TEST_CASE("thresholds can be typed as a percent or a ratio, and bad ones are refused") {
    CHECK(cli::parseThresholdPercent("80") == 80);
    CHECK(cli::parseThresholdPercent("80%") == 80);
    CHECK(cli::parseThresholdPercent("0.8") == 80);
    CHECK(cli::parseThresholdPercent("0.85") == 85);
    CHECK(cli::parseThresholdPercent("1.0") == 100);         // a ratio of 1
    CHECK(cli::parseThresholdPercent("1") == 1);             // a bare 1 is one percent
    CHECK(cli::parseThresholdPercent("100") == 100);
    CHECK_THROWS_AS((void)cli::parseThresholdPercent("0"), Error);
    CHECK_THROWS_AS((void)cli::parseThresholdPercent("101"), Error);
    CHECK_THROWS_AS((void)cli::parseThresholdPercent("80.5%"), Error);
    CHECK_THROWS_AS((void)cli::parseThresholdPercent("0.8%"), Error);
    CHECK_THROWS_AS((void)cli::parseThresholdPercent("abc"), Error);
}

TEST_CASE("category add and category budget set, change and clear a budget") {
    Session s;
    CHECK(s.run("category add Food --budget 12,000") == 0);
    CHECK(contains(s.output(), "budget KES 12,000 per period, warns at 80%"));
    CHECK(s.run("category add Transport --budget 5,000 --threshold 0.9") == 0);
    CHECK(s.app.categories().find(3)->approachingPercent == 90);
    CHECK(s.run("category add Home --threshold 90") == 1);                    // a threshold needs a budget
    CHECK(contains(s.errors(), "--threshold needs --budget"));

    CHECK(s.run("category budget 2 15,000") == 0);                           // keeps the threshold
    CHECK(s.app.categories().find(2)->budgetAmount == 15000);
    CHECK(s.run("category budget 2 --threshold 70%") == 0);
    CHECK(s.app.categories().find(2)->approachingPercent == 70);
    CHECK(s.run("category budget 2 20,000 --threshold 95") == 0);
    CHECK(s.app.categories().find(2)->approachingPercent == 95);

    CHECK(s.run("category budget 3 --threshold 101") == 1);
    CHECK(s.run("category budget 9999 100") == 1);

    CHECK(s.run("category unbudget 2") == 0);
    CHECK_FALSE(s.app.categories().find(2)->budgetAmount.has_value());
    CHECK(s.run("category budget 2 --threshold 90") == 1);                    // no budget to change the threshold of
    CHECK(contains(s.errors(), "no budget yet"));
}

TEST_CASE("guided category add asks about a budget, and < goes back") {
    Session withBudget("Food\n1,000\n\n");                                    // name, budget, Enter = 80
    CHECK(withBudget.run("category add") == 0);
    CHECK(withBudget.app.categories().find(2)->budgetAmount == 1000);
    CHECK(withBudget.app.categories().find(2)->approachingPercent == 80);

    Session without("Food\n\n");                                              // Enter = no budget, no threshold question
    CHECK(without.run("category add") == 0);
    CHECK_FALSE(without.app.categories().find(2)->budgetAmount.has_value());
    CHECK_FALSE(contains(without.output(), "Warn when"));

    Session back("Food\n500\n<\n700\n95\n");                                  // back from the threshold to the budget
    CHECK(back.run("category add") == 0);
    CHECK(back.app.categories().find(2)->budgetAmount == 700);
    CHECK(back.app.categories().find(2)->approachingPercent == 95);

    Session wrong("Food\n500\nlots\n150\n85\n");                              // bad answers are explained and asked again
    CHECK(wrong.run("category add") == 0);
    CHECK(wrong.app.categories().find(2)->approachingPercent == 85);
    CHECK(contains(wrong.output(), "percentage looks like"));

    Session quit("Food\nq\n");                                                // q cancels: nothing is created
    CHECK(quit.run("category add") == 1);
    CHECK(quit.app.categories().list().size() == 1);                          // only Misc
}

TEST_CASE("guided category budget keeps the current values on Enter") {
    Session s("\n\n");                                                        // Enter, Enter
    s.run("category add Food --budget 1,000 --threshold 90");
    CHECK(s.run("category budget 2") == 0);
    CHECK(s.app.categories().find(2)->budgetAmount == 1000);
    CHECK(s.app.categories().find(2)->approachingPercent == 90);

    Session t("2,000\n60\n");
    t.run("category add Food --budget 1,000");
    CHECK(t.run("category budget 2") == 0);
    CHECK(t.app.categories().find(2)->budgetAmount == 2000);
    CHECK(t.app.categories().find(2)->approachingPercent == 60);
}

TEST_CASE("category list shows spent / budget, threshold and a status in words") {
    Session s;
    s.run("category add Food --budget 1,000");
    s.run("category add Transport --budget 500");
    s.run("category add Home");                                               // no budget
    s.run("item add Food 800 Lunch");
    s.run("item add Transport 600 Taxi");
    s.run("item add Home 100 Soap");
    CHECK(s.run("entry add today 1") == 0);                                   // Food 800 of 1,000: approaching
    CHECK(s.run("entry add today 2") == 0);                                   // Transport 600 of 500: exceeded
    CHECK(s.run("entry add today 3") == 0);

    s.out.str("");
    CHECK(s.run("category list") == 0);
    const auto text = s.output();
    CHECK(contains(text, "Spent / Budget"));
    CHECK(contains(text, "Warns at"));
    CHECK(contains(text, "800 / 1,000"));
    CHECK(contains(text, "80%"));
    CHECK(contains(text, "Approaching max budget (200 left)"));
    CHECK(contains(text, "600 / 500"));
    CHECK(contains(text, "Exceeded budget (+100 over)"));
    CHECK_FALSE(contains(text, "On track"));

    // Home has no budget, so its row says nothing about budgets.
    const auto homeLine = text.substr(text.find("Home"), text.find('\n', text.find("Home")) - text.find("Home"));
    CHECK_FALSE(contains(homeLine, "/"));
    CHECK_FALSE(contains(homeLine, "budget"));
}

TEST_CASE("category list without any budget keeps its old, narrow table") {
    Session s;
    s.run("category add Food");
    s.out.str("");
    CHECK(s.run("category list") == 0);
    CHECK_FALSE(contains(s.output(), "Spent / Budget"));
}

TEST_CASE("on track categories say so, and the status line stays out of the way") {
    Session s;
    s.run("category add Food --budget 10,000");
    s.run("item add Food 100 Tea");
    s.run("entry add today 1");
    s.out.str("");
    s.run("category list");
    CHECK(contains(s.output(), "On track (9,900 left)"));

    s.out.str("");
    CHECK(s.run("status") == 0);
    CHECK_FALSE(contains(s.output(), "Budgets:"));                            // nothing approaching or exceeded
}

TEST_CASE("status summarises only exceeded and approaching budgets") {
    Session s;
    s.run("category add Food --budget 1,000");
    s.run("category add Transport --budget 500");
    s.run("category add Home --budget 9,000");
    s.run("item add Food 800 Lunch");
    s.run("item add Transport 600 Taxi");
    s.run("item add Home 100 Soap");
    s.run("entry add today 1");
    s.run("entry add today 2");
    s.run("entry add today 3");

    s.out.str("");
    CHECK(s.run("status") == 0);
    CHECK(contains(s.output(), "Budgets: Food (Approaching max budget, 200 left), "
                               "Transport (Exceeded budget, +100 over)"));
    CHECK_FALSE(contains(s.output(), "Home ("));                              // on track: not mentioned

    s.run("category deactivate 2");                                           // a paused category is not reported
    s.out.str("");
    s.run("status");
    CHECK_FALSE(contains(s.output(), "Food ("));
}

TEST_CASE("day rows are not recoloured because of a budget") {
    Session s;
    s.run("category add Food --budget 100");
    s.run("item add Food 800 Lunch");
    s.run("entry add today 1");                                               // far over budget
    s.out.str("");
    CHECK(s.run("day") == 0);
    CHECK_FALSE(contains(s.output(), "budget"));
    CHECK_FALSE(contains(s.output(), "\x1b[31m"));                            // no red
}

TEST_CASE("budget rows are tagged with words and coloured when the terminal supports it") {
    Session s;
    s.run("category add Food --budget 1,000");
    s.run("category add Transport --budget 500");
    s.run("item add Food 800 Lunch");
    s.run("item add Transport 600 Taxi");
    s.run("entry add today 1");
    s.run("entry add today 2");

    std::istringstream in;
    std::ostringstream out, err;
    cli::Console coloured(in, out, err, true);
    cli::printCategories(coloured, s.app.categories().list(), s.app.categories().budgetStatuses(Date::today()));
    CHECK(contains(out.str(), "\x1b[33m"));                                   // yellow: approaching
    CHECK(contains(out.str(), "\x1b[31m"));                                   // red: exceeded
    CHECK(contains(out.str(), "Approaching max budget"));                     // and never the colour alone
    CHECK(contains(out.str(), "Exceeded budget"));
}