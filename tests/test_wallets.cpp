// FTracker/tests/test_wallets.cpp
// Earned wallets, their transaction fees, and the fee lines that follow entries.
#include <doctest/doctest.h>

#include <cli/commands.h>
#include <pesa/pesa.h>

#include <sstream>

using pesa::Date;
using pesa::Error;
using pesa::FeeSchedule;
using pesa::FeeTier;
using pesa::FundedFrom;
using pesa::IncomeMode;
using pesa::Pesa;

namespace {
    const Date kToday = Date::parse("2026-11-24");

    // 10,000 earned in the Main wallet. M-Pesa is a second wallet with Safaricom's tariff.
    struct Fixture {
        Pesa app{":memory:"};
        pesa::PotId mainWallet = 0;
        pesa::PotId mpesa = 0;

        Fixture() {
            app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 10000}, kToday);
            mainWallet = app.wallets().defaultWallet();
            mpesa = app.wallets().add("M-Pesa", FeeSchedule::mpesaSendMoney());
        }

        [[nodiscard]] pesa::Money earned() const { return app.periods().summary(kToday).earnedRemaining(); }
        [[nodiscard]] pesa::Money balance(pesa::PotId id) const { return app.wallets().find(id, kToday)->balance; }

        [[nodiscard]] std::vector<pesa::Entry> day() const { return app.days().view(kToday).entries; }
    };

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
} // namespace

TEST_CASE("the M-Pesa tariff: free up to 100, then it grows band by band") {
    const auto t = FeeSchedule::mpesaSendMoney();
    CHECK(t.feeFor(1) == 0);
    CHECK(t.feeFor(100) == 0);
    CHECK(t.feeFor(101) == 7);
    CHECK(t.feeFor(500) == 7);
    CHECK(t.feeFor(501) == 13);
    CHECK(t.feeFor(1500) == 23);
    CHECK(t.feeFor(2500) == 33);
    CHECK(t.feeFor(10000) == 90);
    CHECK(t.feeFor(20001) == 108);
    CHECK(t.feeFor(250000) == 108);
    CHECK(t.feeFor(400000) == 108); // above the last band: the last fee
    CHECK(t.feeFor(0) == 0);
    CHECK(t.tiers().size() == 12);
}

TEST_CASE("flat and percentage fees, and the rules that keep a schedule valid") {
    CHECK(FeeSchedule::flat(15).feeFor(40) == 15);
    CHECK(FeeSchedule::percent(150).feeFor(250) == 4);   // 1.5% of 250 = 3.75, rounded up
    CHECK(FeeSchedule::percent(150).feeFor(1000) == 15);
    CHECK(FeeSchedule{}.feeFor(500) == 0);
    CHECK(FeeSchedule::percent(150).describe() == "1.5% each");
    CHECK(FeeSchedule::percent(5).describe() == "0.05% each");

    CHECK_THROWS_AS((void)FeeSchedule::flat(0), Error);
    CHECK_THROWS_AS((void)FeeSchedule::percent(0), Error);
    CHECK_THROWS_AS((void)FeeSchedule::percent(10001), Error);
    CHECK_THROWS_AS((void)FeeSchedule::tiered({}), Error);
    CHECK_THROWS_AS((void)FeeSchedule::tiered({{0, 100, 0}, {150, 500, 7}}), Error);          // 101-149 is missing
    CHECK_THROWS_AS((void)FeeSchedule::tiered({{0, 100, 0}, {100, 500, 7}}), Error);          // overlap
    CHECK_THROWS_AS((void)FeeSchedule::tiered({{0, std::nullopt, 0}, {101, 500, 7}}), Error); // only the last may be open
    CHECK_THROWS_AS((void)FeeSchedule::tiered({{50, 10, 0}}), Error);
    CHECK_NOTHROW((void)FeeSchedule::tiered({{0, 100, 0}, {101, std::nullopt, 7}}));
}

TEST_CASE("a new database has a default Main wallet, and savings code never sees wallets") {
    Pesa app(":memory:");
    const auto all = app.wallets().list(kToday);
    REQUIRE(all.size() == 1);
    CHECK(all[0].name == "Main wallet");
    CHECK(all[0].isDefault);
    CHECK(all[0].fee.kind() == pesa::FeeKind::None);
    CHECK(app.savings().pots().size() == 1);                                  // only Main savings
    CHECK_THROWS_AS(app.savings().add(kToday, all[0].id, 100, "x"), Error);   // a wallet has no ledger
    CHECK_THROWS_AS(app.goals().addFund("Oops", 1000, all[0].id), Error);
}

TEST_CASE("wallets: names are shared with savings pots, and only one is the default") {
    Pesa app(":memory:");
    const auto mpesa = app.wallets().add("M-Pesa");
    CHECK_THROWS_AS(app.wallets().add("m-pesa"), Error);
    CHECK_THROWS_AS(app.wallets().add("Main savings"), Error);                // a savings pot has that name
    CHECK_THROWS_AS(app.savings().addPot("M-Pesa"), Error);
    CHECK_THROWS_AS(app.wallets().add("  "), Error);

    app.wallets().setDefault(mpesa);
    CHECK(app.wallets().defaultWallet() == mpesa);
    const auto list = app.wallets().list(kToday);
    REQUIRE(list.size() == 2);
    CHECK(list[0].name == "M-Pesa");                                           // default first
    CHECK_FALSE(list[1].isDefault);
    CHECK_THROWS_AS(app.wallets().setDefault(app.savings().mainPot()), Error);

    const auto bank = app.wallets().add("Bank", FeeSchedule::flat(30), true);
    CHECK(app.wallets().defaultWallet() == bank);
    app.wallets().setFee(bank, FeeSchedule{});
    CHECK(app.wallets().find(bank, kToday)->fee.kind() == pesa::FeeKind::None);
    CHECK_THROWS_AS(app.wallets().setFee(app.savings().mainPot(), FeeSchedule::flat(5)), Error);
}

TEST_CASE("fee setups are stored and read back, tiers included") {
    Fixture f;
    const auto mine = FeeSchedule::tiered({{0, 100, 0}, {101, 500, 5}, {501, std::nullopt, 12}});
    f.app.wallets().setFee(f.mpesa, mine);
    const auto got = f.app.wallets().find(f.mpesa, kToday)->fee;
    REQUIRE(got.tiers().size() == 3);
    CHECK(got.tiers()[2].to == std::nullopt);
    CHECK(got.feeFor(300) == 5);
    CHECK(got.feeFor(99999) == 12);

    f.app.wallets().setFee(f.mpesa, FeeSchedule::percent(100));              // replaces the tiers
    CHECK(f.app.wallets().find(f.mpesa, kToday)->fee.kind() == pesa::FeeKind::Percent);
}

TEST_CASE("an entry paid from a wallet that charges gets a linked fee line, and earned goes down by both") {
    Fixture f;
    const auto lunch = f.app.entries().addOneOff(kToday, "Lunch", 250, FundedFrom::Earned, f.mpesa);
    const auto day = f.day();
    REQUIRE(day.size() == 2);
    CHECK(day[0].name == "Lunch");
    CHECK(day[0].potName == "M-Pesa");
    CHECK(day[1].name == "Fee: Lunch");
    CHECK(day[1].amount == 7);
    CHECK(day[1].isFee());
    CHECK(day[1].feeFor == lunch);
    CHECK(day[1].potId == f.mpesa);

    CHECK(f.earned() == 10000 - 257);
    CHECK(f.app.days().view(kToday).total() == 257);
    CHECK(f.app.days().savedResult(kToday) == 257);
}

TEST_CASE("the fee follows the entry: new amount, new wallet, deleted, covered from savings") {
    Fixture f;
    const auto id = f.app.entries().addOneOff(kToday, "Rent share", 300, FundedFrom::Earned, f.mpesa);
    CHECK(f.earned() == 10000 - 307);

    f.app.entries().setAmount(id, 600);                                       // 501-1000 band
    CHECK(f.day()[1].amount == 13);
    CHECK(f.earned() == 10000 - 613);

    f.app.entries().setWallet(id, f.mainWallet);                              // Main wallet has no fee
    CHECK(f.day().size() == 1);
    CHECK(f.earned() == 10000 - 600);
    f.app.entries().setWallet(id, f.mpesa);
    CHECK(f.day().size() == 2);

    const std::vector<pesa::EntryId> ids{id};
    f.app.entries().coverFromSavings(ids);                                    // paid from savings: no wallet, no fee
    CHECK(f.day().size() == 1);
    CHECK(f.day()[0].potId == std::nullopt);
    CHECK(f.app.savings().total() == -600);
    f.app.entries().setFundedFrom(id, FundedFrom::Earned);                    // back to earned: default wallet, no fee
    CHECK(f.day().size() == 1);
    f.app.entries().setWallet(id, f.mpesa);
    CHECK(f.day().size() == 2);

    f.app.entries().remove(id);                                               // the fee goes with it
    CHECK(f.day().empty());
    CHECK(f.earned() == 10000);
    CHECK(f.app.days().savedResult(kToday) == 0);
}

TEST_CASE("a fee line cannot be edited by hand, and a free band adds no line") {
    Fixture f;
    f.app.entries().addOneOff(kToday, "Airtime", 100, FundedFrom::Earned, f.mpesa);
    CHECK(f.day().size() == 1);                                               // 100 is free
    f.app.entries().addOneOff(kToday, "Gift", 200, FundedFrom::Earned, f.mpesa);
    const auto fee = f.day()[2];
    REQUIRE(fee.isFee());
    CHECK_THROWS_AS(f.app.entries().setAmount(fee.id, 1), Error);
    CHECK_THROWS_AS(f.app.entries().remove(fee.id), Error);
    CHECK_THROWS_AS(f.app.entries().setWallet(fee.id, f.mainWallet), Error);
    const std::vector<pesa::EntryId> ids{fee.id};
    CHECK_THROWS_AS(f.app.entries().coverFromSavings(ids), Error);
}

TEST_CASE("wallet choices are checked") {
    Fixture f;
    CHECK_THROWS_AS(f.app.entries().addOneOff(kToday, "X", 10, FundedFrom::Earned, f.app.savings().mainPot()), Error);
    CHECK_THROWS_AS(f.app.entries().addOneOff(kToday, "X", 10, FundedFrom::Earned, 9999), Error);
    CHECK_THROWS_AS(f.app.entries().addOneOff(kToday, "X", 10, FundedFrom::Savings, f.mpesa), Error);
    CHECK(f.day().empty());                                                   // nothing half-saved
    const auto id = f.app.entries().addOneOff(kToday, "Y", 10, FundedFrom::Savings);
    CHECK_THROWS_AS(f.app.entries().setWallet(id, f.mpesa), Error);           // paid from savings
}

TEST_CASE("changing a fee does not rewrite fees already posted") {
    Fixture f;
    f.app.entries().addOneOff(kToday, "Old", 300, FundedFrom::Earned, f.mpesa);
    f.app.wallets().setFee(f.mpesa, FeeSchedule::flat(50));
    CHECK(f.day()[1].amount == 7);
    f.app.entries().addOneOff(kToday, "New", 300, FundedFrom::Earned, f.mpesa);
    CHECK(f.day()[3].amount == 50);
}

TEST_CASE("income and the pay go into the wallet you name, and wallet balances add up to earned") {
    Fixture f;
    f.app.periods().addIncome(kToday, "Dad", 3000, f.mpesa);
    CHECK(f.balance(f.mpesa) == 3000);
    CHECK(f.balance(f.mainWallet) == 10000);                                  // the starting balance

    f.app.entries().addOneOff(kToday, "Lunch", 250, FundedFrom::Earned, f.mpesa);
    f.app.entries().addOneOff(kToday, "Matatu", 100);                         // default wallet
    CHECK(f.balance(f.mpesa) == 3000 - 257);
    CHECK(f.balance(f.mainWallet) == 10000 - 100);
    CHECK(f.app.wallets().total(kToday) == f.earned());                       // the invariant

    CHECK_THROWS_AS(f.app.periods().addIncome(kToday, "X", 5, f.app.savings().mainPot()), Error);
}

TEST_CASE("rule-posted entries go to the default wallet and never get a fee") {
    Fixture f;
    f.app.wallets().setDefault(f.mpesa);                                      // M-Pesa now charges on everything you add
    const auto cat = f.app.categories().add("Transport");
    const auto matatu = f.app.items().add({.categoryId = cat, .name = "Matatu", .defaultAmount = 150});
    f.app.rules().add({.name = "Daily", .schedule = pesa::Schedule::weekly(pesa::WeekdaySet::everyDay()),
                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt, .itemIds = {matatu}});
    f.app.dailyJob().run(kToday, pesa::TimeOfDay{21, 0});

    auto day = f.day();
    REQUIRE(day.size() == 1);
    CHECK(day[0].kind == pesa::EntryKind::AutoPosted);
    CHECK(day[0].potId == f.mpesa);
    f.app.entries().setAmount(day[0].id, 200);                                // edited by hand, still a rule's entry
    CHECK(f.day().size() == 1);
    CHECK(f.app.wallets().total(kToday) == f.earned());
}

TEST_CASE("I got paid deposits the pay into the chosen wallet") {
    Fixture f;
    f.app.periods().markPaid({.paidOn = kToday.addDays(1), .amount = 20000, .wallet = f.mpesa});
    const Date later = kToday.addDays(1);
    CHECK(f.app.wallets().find(f.mpesa, later)->balance == 20000);
    CHECK(f.app.wallets().find(f.mainWallet, later)->balance == 0);           // the old period closed
    CHECK_THROWS_AS(f.app.periods().markPaid({.paidOn = kToday.addDays(5), .amount = 1,
                                              .wallet = f.app.savings().mainPot()}), Error);
}

TEST_CASE("a restore point brings fee lines back linked to their entries") {
    Fixture f;
    const auto cat = f.app.categories().add("Food");
    const auto tea = f.app.items().add({.categoryId = cat, .name = "Tea", .defaultAmount = 60});
    f.app.rules().add({.name = "Daily", .schedule = pesa::Schedule::weekly(pesa::WeekdaySet::everyDay()),
                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt, .itemIds = {tea}});
    f.app.dailyJob().run(kToday, pesa::TimeOfDay{21, 0});
    const auto lunch = f.app.entries().addOneOff(kToday, "Lunch", 250, FundedFrom::Earned, f.mpesa);

    const auto wiped = f.app.days().wipe(kToday, kToday, kToday);             // removes the untouched Tea, saves a restore point
    REQUIRE(wiped.restorePoint.has_value());
    f.app.restorePoints().restore(*wiped.restorePoint);

    const auto day = f.day();
    REQUIRE(day.size() == 3);                                                 // Tea, Lunch, Fee
    int fees = 0;
    for (const auto &e: day) {
        if (!e.isFee()) continue;
        ++fees;
        CHECK(e.feeFor == lunch);
        CHECK(e.potId == f.mpesa);
    }
    CHECK(fees == 1);
    f.app.entries().remove(lunch);                                            // the link works: the fee goes too
    CHECK(f.day().size() == 1);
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

TEST_CASE("pot add, fee, default and list from the command line") {
    Session s;
    CHECK(s.run("pot add M-Pesa --preset mpesa --default") == 0);
    CHECK(s.app.wallets().list(Date::today())[0].name == "M-Pesa");
    CHECK(s.app.wallets().defaultWallet() == s.app.wallets().list(Date::today())[0].id);
    CHECK(s.run("pot add Cash") == 0);
    CHECK(s.run("pot add Cash") == 1);

    s.out.str("");
    CHECK(s.run("pot fee Cash --tier 0-100:0 --tier 101-500:5 --tier 501-:12") == 0);
    CHECK(contains(s.output(), "and up"));
    CHECK(s.run("pot fee Cash --tier 0-100:0 --tier 200-500:5") == 1);        // a gap
    CHECK(contains(s.errors(), "no gaps"));
    CHECK(s.run("pot fee Cash --flat 10 --clear") == 1);                      // two kinds at once
    CHECK(s.run("pot fee Cash --percent 1.5") == 0);
    CHECK(s.app.wallets().list(Date::today())[2].fee.percentBasisPoints() == 150); // M-Pesa, Main wallet, Cash
    CHECK(s.run("pot fee Cash --clear") == 0);
    CHECK(s.run("pot fee Nowhere --clear") == 1);
    CHECK(s.run("pot fee Cash --preset paybill") == 1);

    s.out.str("");
    CHECK(s.run("pot default Cash") == 0);
    CHECK(s.run("pot list") == 0);
    CHECK(contains(s.output(), "Earned wallets"));
    CHECK(contains(s.output(), "Savings pots"));
    CHECK(contains(s.output(), "tiered (12 bands, KES 0 to 108)"));

    CHECK(s.run("pot add Sacco --savings --tied") == 0);
    CHECK(s.app.savings().pots().size() == 2);
    CHECK(s.run("pot add Bad --savings --preset mpesa") == 1);
    CHECK(s.run("pot add Bad --locked") == 1);                                // --locked needs --savings
}

TEST_CASE("entry add and oneoff take --pot, show the fee, and entry pot moves it") {
    Session s;
    s.run("pot add M-Pesa --preset mpesa");
    s.out.str("");
    CHECK(s.run("entry oneoff today 250 Lunch --pot M-Pesa") == 0);
    CHECK(contains(s.output(), "Fee: Lunch"));
    CHECK(contains(s.output(), "Spent 257"));
    CHECK(s.run("entry oneoff today 250 Lunch2 --savings --pot M-Pesa") == 1);
    CHECK(s.run("entry oneoff today 250 Lunch3 --pot Main savings") == 1);    // a savings pot is refused

    const auto day = s.app.days().view(Date::today()).entries;
    const auto lunch = day[0].id;
    CHECK(s.run("entry pot " + std::to_string(lunch) + " Main wallet") == 0);
    CHECK(s.app.days().view(Date::today()).entries.size() == 1);
    CHECK(s.run("entry delete " + std::to_string(day[1].id)) == 1);           // the fee line is protected
}

TEST_CASE("a guided entry never asks which wallet: it uses the default wallet and its tariff") {
    Session one("today\nLunch\n250\n1\n");                                    // date, name, amount, earned
    CHECK(one.run("entry oneoff") == 0);
    CHECK_FALSE(contains(one.output(), "which wallet"));

    Session two("today\nLunch\n250\n1\n");                                    // the same answers, with two wallets
    two.run("pot add M-Pesa --preset mpesa --default");
    two.out.str("");
    CHECK(two.run("entry oneoff") == 0);
    CHECK_FALSE(contains(two.output(), "which wallet"));
    CHECK_FALSE(contains(two.output(), "ariff"));
    CHECK(two.app.days().view(Date::today()).entries.size() == 2);            // Lunch and its M-Pesa fee, no questions
}

TEST_CASE("status shows balances per wallet, income add and paid take a wallet") {
    Session s;
    s.run("pot add M-Pesa");
    CHECK(s.run("income add 3000 Dad --pot M-Pesa") == 0);
    s.out.str("");
    CHECK(s.run("status") == 0);
    CHECK(contains(s.output(), "By wallet"));
    CHECK(contains(s.output(), "M-Pesa"));
    CHECK(s.app.wallets().list(Date::today())[1].balance == 3000);
    CHECK(s.run("income add 5 X --pot Main savings") == 1);
}

TEST_CASE("parsePercentBasisPoints reads percentages strictly") {
    CHECK(cli::parsePercentBasisPoints("1.5") == 150);
    CHECK(cli::parsePercentBasisPoints("1.5%") == 150);
    CHECK(cli::parsePercentBasisPoints("2") == 200);
    CHECK(cli::parsePercentBasisPoints("0.05") == 5);
    CHECK(cli::parsePercentBasisPoints(".5") == 50);
    CHECK_THROWS_AS((void)cli::parsePercentBasisPoints("1.234"), Error);
    CHECK_THROWS_AS((void)cli::parsePercentBasisPoints("abc"), Error);
    CHECK_THROWS_AS((void)cli::parsePercentBasisPoints("-1"), Error);
}