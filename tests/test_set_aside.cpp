//
// Created by lee on 12/16/26.
//
//
// FTracker/tests/test_set_aside.cpp
// Wallet-backed savings pots: same-wallet earmarks (no fee) against cross-wallet moves (the tariff, once), undoing,
// the guards that keep a set-aside in one piece, and closing a pot.
#include <doctest/doctest.h>

#include <pesa/pesa.h>

using pesa::Date;
using pesa::Error;
using pesa::FeeSchedule;
using pesa::FeeSource;
using pesa::FundedFrom;
using pesa::IncomeMode;
using pesa::LedgerKind;
using pesa::Pesa;

namespace {
    const Date kToday = Date::parse("2026-11-24");

    // 10,000 earned in the Main wallet. Equity charges a flat 30; M-Pesa uses the real tariff.
    struct Fixture {
        Pesa app{":memory:"};
        pesa::PotId mainWallet = 0, equity = 0, mpesa = 0;

        Fixture() {
            app.completeSetup({.mode = IncomeMode::Irregular, .startingBalance = 10000}, kToday);
            mainWallet = app.wallets().defaultWallet();
            equity = app.wallets().add("Equity", FeeSchedule::flat(30), false, pesa::WalletType::Bank);
            mpesa = app.wallets().add("M-Pesa", FeeSchedule::mpesaSendMoney(), false, pesa::WalletType::MobileMoney);
        }

        [[nodiscard]] pesa::Money earned() const { return app.periods().summary(kToday).earnedRemaining(); }
        [[nodiscard]] pesa::Money potBalance(pesa::PotId id) const { return app.savings().findPot(id)->balance; }
        [[nodiscard]] std::vector<pesa::Entry> day() const { return app.days().view(kToday).entries; }
    };
} // namespace

TEST_CASE("a new pot lives in the default wallet unless you pick another, and the old pots were moved there") {
    Fixture f;
    const auto plain = f.app.savings().addPot("Rainy day");
    const auto chosen = f.app.savings().addPot("PC build", pesa::PotKind::Locked, f.mpesa);
    CHECK(f.app.savings().findPot(plain)->walletId == f.mainWallet);
    CHECK(f.app.savings().findPot(plain)->walletName == "Main wallet");
    CHECK(f.app.savings().findPot(chosen)->walletId == f.mpesa);
    CHECK(f.app.savings().findPot(f.app.savings().mainPot())->walletId == f.mainWallet);   // Main savings too
    CHECK_THROWS_AS(f.app.savings().addPot("Bad", pesa::PotKind::Open, f.app.savings().mainPot()), Error);   // not a wallet
    CHECK_THROWS_AS(f.app.savings().addPot("Bad2", pesa::PotKind::Open, 9999), Error);
}

TEST_CASE("setting money aside inside the pot's own wallet is a free earmark, whatever that wallet charges") {
    Fixture f;
    f.app.wallets().setFee(f.mainWallet, FeeSchedule::flat(30));   // spending from this wallet would cost 30
    const auto pot = f.app.savings().addPot("Rainy day");

    const auto r = f.app.savings().setAside(kToday, pot, 2000);    // no source named: the pot's wallet
    CHECK(r.sameWallet);
    CHECK(r.fee == 0);
    CHECK(f.potBalance(pot) == 2000);
    CHECK(f.earned() == 8000);                                      // the money left earned, nothing more
    REQUIRE(f.day().size() == 1);                                   // one entry: no fee line
    CHECK(f.day()[0].name == "Set aside: Rainy day");
    CHECK(f.app.savings().ledger().back().kind == LedgerKind::SetAside);
    CHECK(f.app.wallets().total(kToday) == f.earned());             // the wallet invariant still holds

    const auto named = f.app.savings().setAside(kToday, pot, 500, f.mainWallet);   // naming the same wallet changes nothing
    CHECK(named.sameWallet);
    CHECK(named.fee == 0);
    CHECK(f.day().size() == 2);

    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 100, std::nullopt, 5), Error);   // a fee on an earmark makes no sense
    CHECK(f.app.savings().setAside(kToday, pot, 100, std::nullopt, 0).fee == 0);          // 0 is fine
}

TEST_CASE("moving money to a pot in another wallet pays that move's tariff exactly once") {
    Fixture f;
    const auto pot = f.app.savings().addPot("PC build", pesa::PotKind::Open, f.mpesa);

    // no link: the sending wallet's own tariff (Equity: flat 30)
    const auto first = f.app.savings().setAside(kToday, pot, 5000, f.equity);
    CHECK_FALSE(first.sameWallet);
    CHECK(first.fee == 30);
    CHECK(first.feeSource == FeeSource::WalletTariff);
    REQUIRE(f.day().size() == 2);
    CHECK(f.day()[1].isFee());
    CHECK(f.day()[1].amount == 30);                                 // one fee line, not the tariff applied twice
    CHECK(f.earned() == 10000 - 5030);

    // a link for this pair of wallets wins over the wallet's tariff
    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule::flat(12));
    const auto second = f.app.savings().setAside(kToday, pot, 1000, f.equity);
    CHECK(second.fee == 12);
    CHECK(second.feeSource == FeeSource::Link);

    // your own fee wins over both
    const auto third = f.app.savings().setAside(kToday, pot, 500, f.equity, 0);
    CHECK(third.fee == 0);
    CHECK(third.feeSource == FeeSource::Override);

    CHECK(f.potBalance(pot) == 6500);
    CHECK(f.earned() == 10000 - (5000 + 30 + 1000 + 12 + 500));
    CHECK(f.app.wallets().total(kToday) == f.earned());
    CHECK(f.app.wallets().find(f.equity, kToday)->balance == -6542);   // paid out of Equity, nothing is blocked

    // money can also come from a wallet that has no tariff at all: free, but still a real move
    const auto free = f.app.savings().setAside(kToday, pot, 300, f.mainWallet);
    CHECK_FALSE(free.sameWallet);
    CHECK(free.fee == 0);

    CHECK(f.app.savings().setAsides().size() == 4);
    CHECK(f.app.savings().setAsides()[3].amount == 5000);              // newest first, so the oldest is last
}

TEST_CASE("a set-aside is checked before anything is written") {
    Fixture f;
    const auto pot = f.app.savings().addPot("PC build", pesa::PotKind::Open, f.mpesa);
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 0), Error);
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 100, f.equity, -1), Error);
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, f.mpesa, 100), Error);                          // a wallet is not a pot
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 100, f.app.savings().mainPot()), Error);   // a pot is not a wallet
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 100, 9999), Error);
    CHECK_THROWS_AS(f.app.savings().setAside(kToday.addDays(-30), pot, 100), Error);                 // before this period began
    CHECK(f.day().empty());
    CHECK(f.potBalance(pot) == 0);
    CHECK(f.app.savings().setAsides().empty());

    Pesa bare(":memory:");                                                                           // no open period
    const auto p = bare.savings().addPot("X");
    CHECK_THROWS_AS(bare.savings().setAside(kToday, p, 100), Error);
}

TEST_CASE("undoing a set-aside puts the money back and removes its fee") {
    Fixture f;
    const auto pot = f.app.savings().addPot("PC build", pesa::PotKind::Open, f.mpesa);
    f.app.savings().setAside(kToday, pot, 5000, f.equity);
    const auto id = f.app.savings().setAsides()[0].id;

    f.app.savings().undoSetAside(id);
    CHECK(f.potBalance(pot) == 0);
    CHECK(f.earned() == 10000);
    CHECK(f.day().empty());
    CHECK(f.app.savings().setAsides().empty());
    CHECK_THROWS_AS(f.app.savings().undoSetAside(id), Error);
}

TEST_CASE("the principal of a set-aside cannot be edited on its own, but deleting it undoes the whole set-aside") {
    Fixture f;
    const auto pot = f.app.savings().addPot("PC build", pesa::PotKind::Open, f.mpesa);
    f.app.savings().setAside(kToday, pot, 5000, f.equity);
    const auto principal = f.day()[0].id;

    CHECK_THROWS_AS(f.app.entries().setAmount(principal, 1), Error);
    CHECK_THROWS_AS(f.app.entries().setWallet(principal, f.mainWallet), Error);
    CHECK_THROWS_AS(f.app.entries().setFeeOverride(principal, 0), Error);
    CHECK_THROWS_AS(f.app.entries().setFundedFrom(principal, FundedFrom::Savings), Error);
    const std::vector<pesa::EntryId> ids{principal};
    CHECK_THROWS_AS(f.app.entries().coverFromSavings(ids), Error);
    CHECK(f.potBalance(pot) == 5000);

    f.app.entries().remove(principal);
    CHECK(f.potBalance(pot) == 0);
    CHECK(f.earned() == 10000);
    CHECK(f.app.savings().setAsides().empty());
}

TEST_CASE("auto-cover never swaps a set-aside for savings") {
    Fixture f;
    f.app.settings().setAutoCoverEnabled(true);
    const auto pot = f.app.savings().addPot("Rainy day");
    f.app.savings().setAside(kToday, pot, 9000);
    const auto laptop = f.app.entries().addOneOff(kToday, "Laptop", 3000);     // earned: 10,000 - 9,000 - 3,000 = -2,000

    const auto r = f.app.periods().autoCoverIfNeeded(kToday);
    CHECK(r.entries == 1);                                                      // the newest real spending, not the set-aside
    CHECK(f.app.entries().find(laptop)->fund == FundedFrom::Savings);
    CHECK(f.app.entries().find(f.day()[0].id)->fund == FundedFrom::Earned);

    Fixture g;                                                                  // only set-asides push earned below zero
    g.app.settings().setAutoCoverEnabled(true);
    const auto big = g.app.savings().addPot("Big");
    g.app.savings().setAside(kToday, big, 12000);
    CHECK_NOTHROW(g.app.periods().autoCoverIfNeeded(kToday));
    CHECK(g.app.periods().autoCoverIfNeeded(kToday).entries == 0);
    CHECK(g.earned() == -2000);
}

TEST_CASE("a pot can move to another wallet only before it has any money history") {
    Fixture f;
    const auto pot = f.app.savings().addPot("Trip");
    f.app.savings().setPotWallet(pot, f.mpesa);
    CHECK(f.app.savings().findPot(pot)->walletId == f.mpesa);
    CHECK_THROWS_AS(f.app.savings().setPotWallet(pot, f.app.savings().mainPot()), Error);
    CHECK_THROWS_AS(f.app.savings().setPotWallet(pot, 9999), Error);

    f.app.savings().setAside(kToday, pot, 100);
    CHECK_THROWS_AS(f.app.savings().setPotWallet(pot, f.equity), Error);
}

TEST_CASE("closing a pot moves what is left to Main savings, hides it, and keeps its history") {
    Fixture f;
    const auto pot = f.app.savings().addPot("Trip");
    f.app.savings().add(kToday, pot, 700, "Start");
    CHECK(f.app.savings().total() == 700);

    CHECK(f.app.savings().closePot(pot, kToday) == 700);
    CHECK(f.app.savings().total() == 700);                                       // nothing lost
    CHECK(f.potBalance(pot) == 0);
    CHECK(f.potBalance(f.app.savings().mainPot()) == 700);
    CHECK(f.app.savings().pots().size() == 1);                                   // only Main savings is listed
    const auto all = f.app.savings().pots(true);
    REQUIRE(all.size() == 2);
    CHECK(all[1].archived);                                                      // closed pots sort last
    int lines = 0;
    for (const auto &l: f.app.savings().ledger()) lines += l.potId == pot ? 1 : 0;
    CHECK(lines == 2);                                                           // the deposit and the sweep: history kept
    CHECK(f.app.savings().findPot(f.app.savings().mainPot())->archived == false);

    CHECK_THROWS_AS(f.app.savings().add(kToday, pot, 10, "x"), Error);           // a closed pot takes no new money
    CHECK_THROWS_AS(f.app.savings().setAside(kToday, pot, 10), Error);
    CHECK_THROWS_AS(f.app.savings().closePot(pot, kToday), Error);               // already closed
    CHECK_THROWS_AS(f.app.savings().closePot(f.app.savings().mainPot(), kToday), Error);
}

TEST_CASE("closing a pot that is below zero moves the shortfall to Main savings too") {
    Fixture f;
    const auto pot = f.app.savings().addPot("Trip");
    f.app.savings().moveToEarned(kToday, pot, 50);                               // allowed: a pot can go below zero
    CHECK(f.potBalance(pot) == -50);
    CHECK(f.app.savings().closePot(pot, kToday) == -50);
    CHECK(f.potBalance(f.app.savings().mainPot()) == -50);
    CHECK(f.app.savings().total() == -50);
}