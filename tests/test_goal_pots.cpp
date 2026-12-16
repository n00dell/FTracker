//
// Created by lee on 12/16/26.
//
//
// FTracker/tests/test_goal_pots.cpp
// Goals that live in a pot: the waterfall (priority, then expiry), the urgency badge and missed-deadline warnings,
// the wallet's spending fee charged once, and a finished goal pot sweeping to Main savings and closing.
#include <doctest/doctest.h>

#include <cli/commands.h>
#include <pesa/pesa.h>

#include <sstream>

using pesa::BuyMethod;
using pesa::CloseOut;
using pesa::Date;
using pesa::Error;
using pesa::FeeSchedule;
using pesa::FundedFrom;
using pesa::IncomeMode;
using pesa::LedgerKind;
using pesa::Pesa;
using pesa::Urgency;

namespace {
    const Date kToday = Date::parse("2026-11-24");

    pesa::Goal goal(pesa::GoalId id, const std::string &name, pesa::Money amount, int priority,
                    std::optional<Date> expiry = std::nullopt) {
        pesa::Goal g;
        g.id = id;
        g.name = name;
        g.amount = amount;
        g.priority = priority;
        g.expiryDate = expiry;
        return g;
    }

    pesa::Pot potWith(pesa::Money balance) {
        pesa::Pot p;
        p.id = 7;
        p.name = "PC build";
        p.balance = balance;
        return p;
    }

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

    struct Fixture {
        Pesa app{":memory:"};
        pesa::PotId mpesa = 0;
        pesa::PotId pot = 0;      // "PC build", lives in M-Pesa (which charges to spend)

        Fixture() {
            app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 10000}, kToday);
            mpesa = app.wallets().add("M-Pesa", FeeSchedule::mpesaSendMoney(), false, pesa::WalletType::MobileMoney);
            pot = app.savings().addPot("PC build", pesa::PotKind::Open, mpesa);
        }

        pesa::GoalId add(const std::string &name, pesa::Money amount, int priority,
                         std::optional<Date> expiry = std::nullopt, std::optional<pesa::PotId> in = std::nullopt) {
            return app.goals().add({.name = name, .amount = amount, .priority = priority,
                                    .potId = in ? in : std::optional<pesa::PotId>(pot), .expiryDate = expiry});
        }

        void fund(pesa::Money amount) { app.savings().add(kToday, pot, amount, "Saved"); }
        [[nodiscard]] pesa::Money balance(pesa::PotId id) const { return app.savings().findPot(id)->balance; }
        [[nodiscard]] pesa::Money main() const { return balance(app.savings().mainPot()); }
    };
} // namespace

// ---------------- the waterfall itself (pure) ----------------

TEST_CASE("waterfall order: priority first, then the sooner expiry, then no expiry, then the older goal") {
    const std::vector<pesa::Goal> goals{
        goal(1, "A", 500, 2),                                   // priority 2
        goal(2, "B", 300, 1, Date::parse("2027-01-10")),
        goal(3, "C", 400, 1, Date::parse("2027-01-05")),        // same priority as B, sooner
        goal(4, "D", 100, 1),                                   // same priority, no expiry: after B and C
    };
    const auto out = pesa::allocateWaterfall(900, goals);
    REQUIRE(out.size() == 4);
    CHECK(out[0].goal.name == "C");
    CHECK(out[1].goal.name == "B");
    CHECK(out[2].goal.name == "D");
    CHECK(out[3].goal.name == "A");
    CHECK(out[0].allocated == 400);
    CHECK(out[1].allocated == 300);
    CHECK(out[2].allocated == 100);
    CHECK(out[3].allocated == 100);                             // 900 - 800
    CHECK(out[3].shortBy == 400);
    CHECK(out[0].covered);
    CHECK_FALSE(out[3].covered);

    // the same priority and the same expiry: the older goal (lower id) goes first
    const auto tie = pesa::allocateWaterfall(100, {goal(9, "Later", 100, 1, Date::parse("2027-01-05")),
                                                   goal(5, "Earlier", 100, 1, Date::parse("2027-01-05"))});
    CHECK(tie[0].goal.name == "Earlier");
    CHECK(tie[0].covered);
    CHECK_FALSE(tie[1].covered);
}

TEST_CASE("a pot below zero gives nothing, a gift takes nothing, and a goal is never given more than it costs") {
    CHECK(pesa::allocateWaterfall(-50, {goal(1, "A", 100, 1)})[0].allocated == 0);
    CHECK(pesa::allocateWaterfall(0, {goal(1, "A", 100, 1)})[0].shortBy == 100);

    auto gift = goal(1, "Gift", 100, 1);
    gift.donated = true;
    const auto out = pesa::allocateWaterfall(150, {gift, goal(2, "Real", 100, 2)});
    REQUIRE(out.size() == 1);                                    // the gift is not part of the waterfall
    CHECK(out[0].allocated == 100);

    const auto rich = pesa::evaluatePotWaterfall(potWith(1000), {goal(1, "A", 100, 1), goal(2, "B", 200, 2)}, kToday);
    CHECK(rich.unallocated == 700);                              // left over once every goal is covered
}

TEST_CASE("the urgency badge comes from the earliest expiring goal") {
    const auto badge = [](int daysAhead) {
        return pesa::evaluatePotWaterfall(potWith(0), {goal(1, "A", 100, 1, kToday.addDays(daysAhead)),
                                                       goal(2, "B", 100, 2, kToday.addDays(daysAhead + 100))}, kToday).urgency;
    };
    CHECK(badge(-1) == Urgency::Overdue);
    CHECK(badge(0) == Urgency::Soon);
    CHECK(badge(14) == Urgency::Soon);
    CHECK(badge(15) == Urgency::Watch);
    CHECK(badge(45) == Urgency::Watch);
    CHECK(badge(46) == Urgency::None);
    CHECK(pesa::evaluatePotWaterfall(potWith(0), {goal(1, "A", 100, 1)}, kToday).urgency == Urgency::None);   // no expiry at all
    CHECK(pesa::evaluatePotWaterfall(potWith(0), {goal(1, "A", 100, 1, kToday.addDays(10))}, kToday).earliestExpiry
          == kToday.addDays(10));
    CHECK(pesa::urgencyName(Urgency::Soon) == "soon");
}

TEST_CASE("an expiring goal that will miss its deadline because a goal ahead of it is funded first is warned about") {
    // Laptop (priority 1, never expires) takes 400 of 500, so Visa (priority 2, expires in 10 days) is short.
    auto w = pesa::evaluatePotWaterfall(potWith(500), {goal(1, "Laptop", 400, 1), goal(2, "Visa", 300, 2, kToday.addDays(10))}, kToday);
    REQUIRE(w.warnings.size() == 1);
    CHECK(contains(w.warnings[0], "Visa"));
    CHECK(contains(w.warnings[0], "Laptop"));
    CHECK(contains(w.warnings[0], "never expires"));
    CHECK(contains(w.warnings[0], "200"));
    CHECK(w.urgency == Urgency::Soon);
    CHECK(w.goals[1].allocated == 100);                          // a warning changes nothing: it is still funded as far as it goes

    // the goal ahead expires later: the warning still applies
    w = pesa::evaluatePotWaterfall(potWith(500), {goal(1, "Laptop", 400, 1, kToday.addDays(30)),
                                                  goal(2, "Visa", 300, 2, kToday.addDays(10))}, kToday);
    REQUIRE(w.warnings.size() == 1);
    CHECK(contains(w.warnings[0], "expires later"));

    // the goal ahead expires sooner: it is right to fund it first, so no warning
    w = pesa::evaluatePotWaterfall(potWith(500), {goal(1, "Laptop", 400, 1, kToday.addDays(5)),
                                                  goal(2, "Visa", 300, 2, kToday.addDays(10))}, kToday);
    CHECK(w.warnings.empty());

    // covered goals and goals with no expiry never warn
    CHECK(pesa::evaluatePotWaterfall(potWith(900), {goal(1, "A", 400, 1), goal(2, "B", 300, 2, kToday.addDays(10))}, kToday).warnings.empty());
    CHECK(pesa::evaluatePotWaterfall(potWith(500), {goal(1, "A", 400, 1), goal(2, "B", 300, 2)}, kToday).warnings.empty());

    // an expiry that has already passed, and is still short
    w = pesa::evaluatePotWaterfall(potWith(100), {goal(1, "Visa", 300, 1, kToday.addDays(-3))}, kToday);
    REQUIRE(w.warnings.size() == 1);
    CHECK(contains(w.warnings[0], "passed its expiry date"));
    CHECK(w.urgency == Urgency::Overdue);
}

// ---------------- goals in a pot (database) ----------------

TEST_CASE("goals in a pot are covered by that pot alone, and nothing is split in storage") {
    Fixture f;
    f.fund(700);
    f.add("GPU", 500, 1);
    f.add("RAM", 300, 2);
    f.add("CPU", 400, 3);
    f.app.savings().add(kToday, f.app.savings().mainPot(), 50, "Gift");
    f.app.goals().add({.name = "Phone", .amount = 100, .priority = 4, .fundedFrom = FundedFrom::Savings});   // no pot

    const auto status = f.app.goals().statuses(kToday);
    REQUIRE(status.size() == 4);
    CHECK(status[0].goal.name == "GPU");
    CHECK(status[0].potName == "PC build");
    CHECK(status[0].covered);
    CHECK(status[1].shortBy == 100);                             // 200 of 300
    CHECK(status[2].shortBy == 400);
    CHECK(status[3].goal.name == "Phone");
    CHECK(status[3].potName.empty());
    CHECK(status[3].shortBy == 50);                              // the phone looks at Main savings (50), not at the pot

    CHECK(f.balance(f.pot) == 700);                              // the balance is one number: nothing was divided up
    CHECK(f.app.savings().ledger().size() == 2);

    const auto all = f.app.goals().waterfalls(kToday);
    REQUIRE(all.size() == 1);
    CHECK(all[0].pot.name == "PC build");
    CHECK(all[0].unallocated == 0);
    CHECK(f.app.goals().waterfall(f.pot, kToday).goals.size() == 3);
    CHECK_THROWS_AS((void)f.app.goals().waterfall(9999, kToday), Error);
}

TEST_CASE("expiry breaks a priority tie in the database too, and the warning follows the order") {
    Fixture f;
    f.fund(300);
    const auto later = f.add("Later", 300, 1, kToday.addDays(60));
    const auto sooner = f.add("Sooner", 300, 1, kToday.addDays(20));

    auto w = f.app.goals().waterfall(f.pot, kToday);
    REQUIRE(w.goals.size() == 2);
    CHECK(w.goals[0].goal.name == "Sooner");                      // the sooner expiry comes first
    CHECK(w.goals[0].covered);
    CHECK_FALSE(w.goals[1].covered);
    CHECK(w.warnings.empty());                                    // the goal ahead expires sooner: that is the right order
    CHECK(w.urgency == Urgency::Watch);

    f.app.goals().edit(sooner, {.clearExpiry = true});            // now the goal ahead never expires ...
    f.app.goals().edit(later, {.priority = 2});                   // ... and Later is behind it
    w = f.app.goals().waterfall(f.pot, kToday);
    CHECK(w.goals[0].goal.name == "Sooner");
    REQUIRE(w.warnings.size() == 1);
    CHECK(contains(w.warnings[0], "'Later'"));
}

TEST_CASE("a goal's pot and expiry are checked, and a goal in a pot is always paid from savings") {
    Fixture f;
    const auto id = f.add("GPU", 500, 1, Date::parse("2027-03-01"));
    CHECK(f.app.goals().find(id)->fundedFrom == FundedFrom::Savings);
    CHECK(f.app.goals().find(id)->potId == f.pot);
    CHECK(f.app.goals().find(id)->expiryDate == Date::parse("2027-03-01"));

    CHECK_THROWS_AS(f.add("Bad", 100, 2, std::nullopt, f.app.savings().mainPot()), Error);   // Main is the shared pool
    CHECK_THROWS_AS(f.add("Bad", 100, 2, std::nullopt, f.mpesa), Error);                      // a wallet is not a pot
    CHECK_THROWS_AS(f.add("Bad", 100, 2, std::nullopt, 9999), Error);

    const auto loose = f.app.goals().add({.name = "Loose", .amount = 100, .priority = 3});
    f.app.goals().edit(loose, {.potId = f.pot});                                                // give a general goal a pot
    CHECK(f.app.goals().find(loose)->potId == f.pot);
    CHECK(f.app.goals().find(loose)->fundedFrom == FundedFrom::Savings);
    CHECK_THROWS_AS(f.app.goals().edit(loose, {.potId = f.app.savings().mainPot()}), Error);
    f.app.goals().edit(loose, {.clearPot = true});
    CHECK_FALSE(f.app.goals().find(loose)->potId.has_value());

    f.app.savings().closePot(f.pot, kToday);                                                    // a closed pot takes no new goals
    CHECK_THROWS_AS(f.add("Late", 100, 4), Error);
}

TEST_CASE("buying a goal from its pot charges the pot wallet's spending tariff once") {
    Fixture f;
    f.fund(5000);
    const auto gpu = f.add("GPU", 1000, 1);
    f.add("RAM", 500, 2);

    CHECK_THROWS_AS(f.app.goals().buy(gpu, BuyMethod::FromSavings, kToday, f.app.savings().mainPot()), Error);   // not another pot
    CHECK(f.balance(f.pot) == 5000);                                                                             // refused: untouched

    const auto done = f.app.goals().buy(gpu, BuyMethod::FromSavings, kToday, f.pot);
    CHECK(done.price == 1000);
    CHECK(done.fee == 13);                                       // M-Pesa: 501-1000 costs 13
    CHECK_FALSE(done.potClosed);                                 // RAM is still open
    CHECK(f.balance(f.pot) == 5000 - 1000 - 13);

    int purchases = 0, fees = 0;
    for (const auto &l: f.app.savings().ledger()) {
        if (l.potId != f.pot) continue;
        purchases += l.kind == LedgerKind::GoalPurchase ? 1 : 0;
        fees += l.kind == LedgerKind::GoalFee ? 1 : 0;
    }
    CHECK(purchases == 1);
    CHECK(fees == 1);                                            // once, not once for each of two layers

    // a general goal bought from Main savings has no wallet tariff
    f.app.savings().add(kToday, f.app.savings().mainPot(), 20000, "Gift");
    const auto desk = f.app.goals().add({.name = "Desk", .amount = 6000, .priority = 5, .fundedFrom = FundedFrom::Savings});
    const auto general = f.app.goals().buy(desk, BuyMethod::FromSavings, kToday);
    CHECK(general.fee == 0);
    CHECK(f.main() == 14000);
}

TEST_CASE("the last goal of a pot sweeps what is left to Main savings and closes the pot") {
    Fixture f;
    f.fund(5000);
    const auto gpu = f.add("GPU", 1000, 1);
    const auto ram = f.add("RAM", 500, 2);
    CHECK_FALSE(f.app.goals().potClosingWith(gpu).has_value());  // RAM is still open
    CHECK_FALSE(f.app.goals().potClosingWith(ram).has_value());  // and so is GPU

    f.app.goals().buy(gpu, BuyMethod::FromSavings, kToday);
    REQUIRE(f.app.goals().potClosingWith(ram).has_value());      // now RAM is the last one
    const auto done = f.app.goals().buy(ram, BuyMethod::FromSavings, kToday, std::nullopt, 400);   // the real price: 400, fee 7
    CHECK(done.fee == 7);
    CHECK(done.potClosed);
    CHECK(done.potName == "PC build");
    CHECK(done.swept == 5000 - 1000 - 13 - 400 - 7);
    CHECK(f.main() == done.swept);
    CHECK(f.balance(f.pot) == 0);
    CHECK(f.app.savings().findPot(f.pot)->archived);
    CHECK(f.app.savings().pots().size() == 1);                   // hidden from the normal list
    CHECK(f.app.goals().waterfalls(kToday).empty());
    CHECK(f.app.savings().total() == 5000 - 1000 - 13 - 400 - 7);

    int lines = 0;
    for (const auto &l: f.app.savings().ledger()) lines += l.potId == f.pot ? 1 : 0;
    CHECK(lines == 6);                                           // deposit, 2 purchases, 2 fees, the sweep: history is kept
}

TEST_CASE("a finished pot can be left open instead, and deleted goals do not keep a pot alive") {
    Fixture f;
    f.fund(2000);
    const auto a = f.add("A", 500, 1);
    const auto b = f.add("B", 600, 2);
    const auto done = f.app.goals().buy(b, BuyMethod::FromSavings, kToday, std::nullopt, std::nullopt, CloseOut::LeaveOpen);
    CHECK_FALSE(done.potClosed);
    CHECK_FALSE(f.app.savings().findPot(f.pot)->archived);       // A is open anyway

    f.app.goals().remove(a);                                     // nothing is left that would keep it open ...
    f.app.goals().add({.name = "C", .amount = 100, .priority = 3, .potId = f.pot});
    const auto c = f.app.goals().list()[0].id;
    const auto last = f.app.goals().buy(c, BuyMethod::FromSavings, kToday, std::nullopt, std::nullopt, CloseOut::LeaveOpen);
    CHECK_FALSE(last.potClosed);                                 // ... but the person said to leave it open
    CHECK_FALSE(f.app.savings().findPot(f.pot)->archived);
    CHECK(f.balance(f.pot) > 0);

    Fixture g;                                                   // a deleted goal does not count as open
    g.fund(1000);
    const auto x = g.add("X", 100, 1);
    const auto y = g.add("Y", 100, 2);
    g.app.goals().remove(y);
    CHECK(g.app.goals().buy(x, BuyMethod::FromSavings, kToday).potClosed);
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
        [[nodiscard]] pesa::Money earned() const { return app.periods().summary(Date::today()).earnedRemaining(); }
    };
} // namespace

TEST_CASE("savings aside, asides, unaside and close from the command line") {
    Session s;
    CHECK(s.run("wallet add M-Pesa --preset mpesa --yes") == 0);
    CHECK(s.run("savings newpot Trip --open --wallet M-Pesa") == 0);
    CHECK(s.app.savings().pots()[1].walletName == "M-Pesa");
    CHECK(s.run("savings newpot Bad --open --wallet Nowhere") == 1);

    s.out.str("");
    CHECK(s.run("savings aside 2,000 --pot Trip --from \"Main wallet\"") == 0);   // another wallet: a real move
    CHECK(contains(s.output(), "Moved to M-Pesa"));
    CHECK(contains(s.output(), "No fee."));                                        // Main wallet has no tariff

    s.out.str();
    s.out.str("");
    CHECK(s.run("savings aside 1000 --pot Trip --from M-Pesa") == 0);              // the pot's own wallet: an earmark
    CHECK(contains(s.output(), "only earmarked: no fee"));
    CHECK(s.run("savings add 500 --pot Trip --from M-Pesa") == 0);                 // savings add --from is the same thing
    CHECK(s.app.savings().pots()[1].balance == 3500);
    CHECK(s.earned() == 10000 - 3500);
    CHECK(s.run("savings aside 1000 --pot Trip --from M-Pesa --fee 5") == 1);      // a fee on an earmark is refused
    CHECK(s.run("savings aside 1000 --pot Nowhere") == 1);

    s.out.str("");
    CHECK(s.run("savings asides") == 0);
    CHECK(contains(s.output(), "earmark (same wallet)"));
    CHECK(s.run("savings unaside 1") == 0);
    CHECK(s.app.savings().pots()[1].balance == 1500);
    CHECK(s.run("savings unaside 99") == 1);

    CHECK(s.run("savings close Trip") == 0);
    CHECK(s.app.savings().total() == 1500);
    s.out.str("");
    CHECK(s.run("savings") == 0);
    CHECK_FALSE(contains(s.output(), "Trip"));
    s.out.str("");
    CHECK(s.run("savings --all") == 0);
    CHECK(contains(s.output(), "closed"));
    CHECK(s.run("savings close \"Main savings\"") == 1);
}

TEST_CASE("a guided set-aside asks which pot, where a new pot lives, how much, and where from") {
    Session s("2\n2\n500\n\n");                  // pot 2 (Trip); it lives in wallet 2 (M-Pesa); 500; take it from the default (M-Pesa)
    s.run("wallet add M-Pesa --yes");
    s.run("savings newpot Trip --open");
    CHECK(s.run("savings aside") == 0);
    CHECK(s.app.savings().pots()[1].walletName == "M-Pesa");   // moved: it had no history yet
    CHECK(s.app.savings().pots()[1].balance == 500);
    CHECK(contains(s.output(), "only earmarked: no fee"));
}

TEST_CASE("goal add, fund, waterfall and buy from the command line") {
    Session s;
    s.run("wallet add M-Pesa --preset mpesa --yes");
    s.run("savings newpot Trip --open --wallet M-Pesa");
    CHECK(s.run("goal add 5,000 \"PC build\" --pot Trip --expiry 2099-01-01") == 0);
    CHECK(s.run("goal add 100 Bad --pot \"Main savings\"") == 1);
    CHECK(s.run("goal add 100 Bad2 --pot Trip --earned") == 1);
    CHECK(s.app.goals().find(1)->expiryDate == Date::parse("2099-01-01"));

    s.out.str("");
    CHECK(s.run("goal fund 1 2,000 --from M-Pesa") == 0);
    CHECK(contains(s.output(), "only earmarked"));
    CHECK(contains(s.output(), "short by 3,000"));
    CHECK(s.run("goal add 300 Loose") == 0);
    CHECK(s.run("goal fund 2 100") == 1);                       // no pot to put it in
    CHECK(contains(s.errors(), "has no pot"));

    s.out.str("");
    CHECK(s.run("goal waterfall") == 0);
    CHECK(contains(s.output(), "PC build"));
    s.out.str("");
    CHECK(s.run("goal list") == 0);
    CHECK(contains(s.output(), "Trip"));
    CHECK(contains(s.output(), "2099-01-01"));
    CHECK(s.run("goal edit 2 --pot Trip --expiry 2099-02-02") == 0);
    CHECK(s.run("goal edit 2 --nopot --noexpiry") == 0);
    CHECK_FALSE(s.app.goals().find(2)->potId.has_value());
    CHECK(s.run("goal delete 2") == 0);

    s.out.str("");
    CHECK(s.run("goal buy 1 --how savings --price 2,000 --yes") == 0);   // the last goal of the pot
    CHECK(contains(s.output(), "charged once"));
    CHECK(contains(s.output(), "is complete"));
    CHECK(s.app.savings().pots().size() == 1);
}

TEST_CASE("goal buy asks before closing a finished pot, and n keeps it open") {
    Session s("n\n");
    s.run("savings newpot Trip --open");
    s.run("goal add 500 Tent --pot Trip");
    s.run("goal fund 1 800");
    s.out.str("");
    CHECK(s.run("goal buy 1 --how savings") == 0);
    CHECK(contains(s.output(), "last open goal in 'Trip'"));
    CHECK_FALSE(contains(s.output(), "is complete"));
    CHECK(s.app.savings().pots().size() == 2);                  // still open
    CHECK(s.app.savings().pots()[1].balance == 300);

    Session keep;
    keep.run("savings newpot Trip --open");
    keep.run("goal add 500 Tent --pot Trip");
    keep.run("goal fund 1 800");
    CHECK(keep.run("goal buy 1 --how savings --keep-open") == 0);
    CHECK(keep.app.savings().pots().size() == 2);
}