//
// Created by lee on 12/14/26.
//
// FTracker/tests/test_tariffs.cpp
// Tariff presets (a file you can edit), CSV import/export, wallet types, wallet-to-wallet links and transfers,
// typed fees, the inline band editor, and the guided wallet flows.
#include <doctest/doctest.h>

#include <cli/commands.h>
#include <cli/tariff_editor.h>
#include <pesa/pesa.h>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using pesa::Date;
using pesa::Error;
using pesa::FeeSchedule;
using pesa::FeeSource;
using pesa::FundedFrom;
using pesa::IncomeMode;
using pesa::Pesa;

namespace {
    const Date kToday = Date::parse("2026-11-24");

    struct TempDir {
        fs::path path;
        explicit TempDir(const std::string &name) : path(fs::temp_directory_path() / name) { clean(); fs::create_directories(path); }
        ~TempDir() { clean(); }
        TempDir(const TempDir &) = delete;
        TempDir &operator=(const TempDir &) = delete;
    private:
        void clean() const { std::error_code ec; fs::remove_all(path, ec); }
    };

    void writeText(const fs::path &file, const std::string &text) { std::ofstream(file, std::ios::trunc) << text; }

    std::string readText(const fs::path &file) {
        std::ifstream in(file);
        std::ostringstream s;
        s << in.rdbuf();
        return s.str();
    }

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

    // 10,000 in the Main wallet; Equity (bank) and M-Pesa (mobile money, the real tariff) as other wallets.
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
        [[nodiscard]] pesa::Money balance(pesa::PotId id) const { return app.wallets().find(id, kToday)->balance; }
        [[nodiscard]] std::vector<pesa::Entry> day() const { return app.days().view(kToday).entries; }
    };

    cli::KeyPress ch(char c) { return {cli::Key::Char, c}; }
    cli::KeyPress key(cli::Key k) { return {k, 0}; }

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
        [[nodiscard]] std::optional<pesa::Wallet> wallet(const std::string &name) const {
            for (auto &w: app.wallets().list(Date::today())) if (w.name == name) return w;
            return std::nullopt;
        }
    };
} // namespace

// ---------------- the presets file ----------------

TEST_CASE("presets start with the built-in M-Pesa, and names match loosely") {
    Pesa app(":memory:");
    const auto all = app.tariffPresets().list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].name == "M-Pesa");
    CHECK(all[0].type == "Mobile Money");
    CHECK(all[0].fee.feeFor(100) == 0);
    CHECK(all[0].fee.feeFor(101) == 7);
    CHECK(app.tariffPresets().find("mpesa").has_value());
    CHECK(app.tariffPresets().find("M PESA").has_value());
    CHECK_FALSE(app.tariffPresets().find("paypal").has_value());
}

TEST_CASE("presets can be added, replaced and removed") {
    Pesa app(":memory:");
    auto &presets = app.tariffPresets();
    presets.set({"MyBank", "Bank", FeeSchedule::tiered({{0, 1000, 0}, {1001, std::nullopt, 25}})});
    CHECK(presets.list().size() == 2);
    CHECK(presets.find("mybank")->fee.feeFor(5000) == 25);

    presets.set({"MYBANK", "Bank", FeeSchedule::tiered({{0, std::nullopt, 10}})});   // same name: replaced
    CHECK(presets.list().size() == 2);
    CHECK(presets.find("MyBank")->fee.feeFor(5000) == 10);

    CHECK(presets.remove("mybank"));
    CHECK_FALSE(presets.remove("mybank"));
    CHECK_THROWS_AS(presets.set({"  ", "", FeeSchedule::flat(5)}), Error);
    CHECK_THROWS_AS(presets.set({"A,B", "", FeeSchedule::flat(5)}), Error);
}

TEST_CASE("the presets file is created, edited by hand, and read fresh every time") {
    TempDir dir("pesa_presets_test");
    {
        Pesa app(dir.path / "pesa.db");
        CHECK_FALSE(fs::exists(dir.path / "tariff_presets.csv"));          // nothing is written until it is needed
        CHECK(app.tariffPresets().list().size() == 1);
        CHECK(fs::exists(dir.path / "tariff_presets.csv"));                // created with the built-in preset
        CHECK(contains(readText(dir.path / "tariff_presets.csv"), "M-Pesa,Mobile Money,101,500,7"));

        // someone edits the file by hand: a new preset, and the M-Pesa 101-500 fee changed
        std::string text = readText(dir.path / "tariff_presets.csv");
        text.replace(text.find("M-Pesa,Mobile Money,101,500,7"), 29, "M-Pesa,Mobile Money,101,500,9");
        text += "Equity,Bank,0,1000,0\nEquity,Bank,1001,,25\n";
        writeText(dir.path / "tariff_presets.csv", text);

        const auto all = app.tariffPresets().list();
        REQUIRE(all.size() == 2);
        CHECK(app.tariffPresets().find("mpesa")->fee.feeFor(300) == 9);
        CHECK(app.tariffPresets().find("equity")->fee.feeFor(5000) == 25);
        CHECK(app.tariffPresets().find("equity")->fee.tiers().back().to == std::nullopt);

        app.tariffPresets().set({"Cash", "Cash", FeeSchedule::tiered({{0, std::nullopt, 0}})});
        CHECK(contains(readText(dir.path / "tariff_presets.csv"), "Cash,Cash,0,,0"));
    }
}

TEST_CASE("a mistake in the presets file is reported with the line or preset") {
    TempDir dir("pesa_presets_bad");
    Pesa app(dir.path / "pesa.db");
    writeText(dir.path / "tariff_presets.csv", "A,Bank,0,100,0\nA,Bank,200,300,5\n");          // a gap
    try {
        (void) app.tariffPresets().list();
        FAIL("a gap must be refused");
    } catch (const Error &e) {
        CHECK(contains(e.what(), "preset 'A'"));
        CHECK(contains(e.what(), "no gaps"));
    }
    writeText(dir.path / "tariff_presets.csv", "A,Bank,0,100\n");                                // too few columns
    try { (void) app.tariffPresets().list(); FAIL("x"); } catch (const Error &e) { CHECK(contains(e.what(), "line 1")); }
    writeText(dir.path / "tariff_presets.csv", "A,Bank,zero,100,0\n");
    try { (void) app.tariffPresets().list(); FAIL("x"); } catch (const Error &e) { CHECK(contains(e.what(), "min_amount")); }
}

// ---------------- CSV for one tariff ----------------

TEST_CASE("a tariff round-trips through CSV, and the template is a valid starting point") {
    const auto mpesa = FeeSchedule::mpesaSendMoney();
    const auto again = pesa::parseTariffCsv(pesa::tariffToCsv(mpesa));
    REQUIRE(again.tiers().size() == 12);
    CHECK(again.feeFor(2500) == 33);

    CHECK(pesa::tariffToCsv(FeeSchedule::flat(15)) == "min_amount,max_amount,fee\n0,,15\n");
    CHECK_THROWS_AS((void) pesa::tariffToCsv(FeeSchedule::percent(150)), Error);

    const auto tpl = pesa::tariffCsvTemplate();
    CHECK(contains(tpl, "min_amount,max_amount,fee"));
    const auto parsed = pesa::parseTariffCsv(tpl);
    CHECK(parsed.tiers().size() == 3);
    CHECK(parsed.tiers().back().to == std::nullopt);
}

TEST_CASE("CSV import accepts a header, comments and blanks, and names the line that is wrong") {
    CHECK(pesa::parseTariffCsv("0,100,0\n101,,7\n").feeFor(500) == 7);                       // no header
    CHECK(pesa::parseTariffCsv("# note\n\nMIN_AMOUNT, MAX_AMOUNT, FEE\n 0 , 100 , 0 \n").tiers().size() == 1);
    try { (void) pesa::parseTariffCsv("min_amount,max_amount,fee\n0,100,0\n101,abc,7\n"); FAIL("x"); }
    catch (const Error &e) { CHECK(contains(e.what(), "Line 3")); }
    try { (void) pesa::parseTariffCsv("0,100\n"); FAIL("x"); } catch (const Error &e) { CHECK(contains(e.what(), "Line 1")); }
    CHECK_THROWS_AS((void) pesa::parseTariffCsv("# only a comment\n"), Error);
    CHECK_THROWS_AS((void) pesa::parseTariffCsv("0,100,0\n150,200,5\n"), Error);             // a gap
}

// ---------------- wallet types ----------------

TEST_CASE("wallets have a type, which can be changed") {
    Fixture f;
    CHECK(f.app.wallets().find(f.equity, kToday)->type == pesa::WalletType::Bank);
    CHECK(f.app.wallets().find(f.mpesa, kToday)->type == pesa::WalletType::MobileMoney);
    CHECK(f.app.wallets().find(f.mainWallet, kToday)->type == pesa::WalletType::Other);
    f.app.wallets().setType(f.mainWallet, pesa::WalletType::Cash);
    CHECK(f.app.wallets().find(f.mainWallet, kToday)->type == pesa::WalletType::Cash);
    CHECK_THROWS_AS(f.app.wallets().setType(f.app.savings().mainPot(), pesa::WalletType::Cash), Error);

    CHECK(pesa::parseWalletType("Mobile Money") == pesa::WalletType::MobileMoney);
    CHECK(pesa::parseWalletType("mobile-money") == pesa::WalletType::MobileMoney);
    CHECK(pesa::parseWalletType("DIGITAL") == pesa::WalletType::Digital);
    CHECK_FALSE(pesa::parseWalletType("crypto").has_value());
    CHECK(pesa::walletTypeName(pesa::WalletType::MobileMoney) == "Mobile Money");
}

// ---------------- entries: no questions, the right tariff, typed fees ----------------

TEST_CASE("an entry with no wallet uses the default wallet's tariff; another wallet uses its own tariff") {
    Fixture f;
    f.app.wallets().setDefault(f.mpesa);
    f.app.entries().addOneOff(kToday, "Lunch", 250);                                     // default wallet: M-Pesa tariff
    CHECK(f.day()[0].potId == f.mpesa);
    CHECK(f.day()[1].amount == 7);

    f.app.entries().addOneOff(kToday, "Fuel", 250, FundedFrom::Earned, f.equity);        // Equity: flat 30
    CHECK(f.day()[2].potId == f.equity);
    CHECK(f.day()[3].amount == 30);

    f.app.entries().addOneOff(kToday, "Bread", 40, FundedFrom::Earned, f.mainWallet);    // no tariff: no fee line
    CHECK(f.day().size() == 5);
    CHECK(f.app.wallets().total(kToday) == f.earned());
}

TEST_CASE("a typed fee replaces the tariff, 0 means no fee, and it survives amount edits") {
    Fixture f;
    const auto a = f.app.entries().addOneOff(kToday, "Gift", 250, FundedFrom::Earned, f.mpesa, 3);
    CHECK(f.day()[1].amount == 3);                                                        // not the tariff's 7
    f.app.entries().setAmount(a, 600);                                                    // tariff would say 13
    CHECK(f.day()[1].amount == 3);

    f.app.entries().setFeeOverride(a, 0);                                                 // "I was not charged"
    CHECK(f.day().size() == 1);
    f.app.entries().setFeeOverride(a, std::nullopt);                                      // back to the tariff
    CHECK(f.day()[1].amount == 13);

    const auto b = f.app.entries().addOneOff(kToday, "Free", 250, FundedFrom::Earned, f.mpesa, 0);
    CHECK(f.day().size() == 3);                                                           // Gift, its fee, Free: no fee for Free
    f.app.entries().setWallet(b, f.equity);                                               // a new wallet drops the typed fee
    CHECK(f.day().back().amount == 30);

    CHECK_THROWS_AS(f.app.entries().addOneOff(kToday, "X", 10, FundedFrom::Savings, std::nullopt, 5), Error);
    CHECK_THROWS_AS(f.app.entries().addOneOff(kToday, "X", 10, FundedFrom::Earned, f.mpesa, -1), Error);
    CHECK(f.app.wallets().total(kToday) == f.earned());
}

TEST_CASE("a typed fee is kept by a restore point") {
    Fixture f;
    const auto cat = f.app.categories().add("Food");
    const auto tea = f.app.items().add({.categoryId = cat, .name = "Tea", .defaultAmount = 60});
    f.app.rules().add({.name = "Daily", .schedule = pesa::Schedule::weekly(pesa::WeekdaySet::everyDay()),
                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt, .itemIds = {tea}});
    f.app.dailyJob().run(kToday, pesa::TimeOfDay{21, 0});
    const auto lunch = f.app.entries().addOneOff(kToday, "Lunch", 250, FundedFrom::Earned, f.mpesa, 3);

    const auto wiped = f.app.days().wipe(kToday, kToday, kToday);
    REQUIRE(wiped.restorePoint.has_value());
    f.app.restorePoints().restore(*wiped.restorePoint);
    f.app.entries().setAmount(lunch, 600);                                                // would be 13 by the tariff
    for (const auto &e: f.day()) if (e.isFee()) CHECK(e.amount == 3);
}

// ---------------- wallet-to-wallet links and transfers ----------------

TEST_CASE("links are stored by wallet id, replaced, listed and removed") {
    Fixture f;
    CHECK(f.app.wallets().links().empty());
    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule::tiered({{0, 1000, 15}, {1001, std::nullopt, 40}}));
    REQUIRE(f.app.wallets().links().size() == 1);
    const auto link = f.app.wallets().findLink(f.equity, f.mpesa);
    REQUIRE(link.has_value());
    CHECK(link->fromName == "Equity");
    CHECK(link->toName == "M-Pesa");
    CHECK(link->fee.tiers().size() == 2);
    CHECK_FALSE(f.app.wallets().findLink(f.mpesa, f.equity).has_value());                 // a link has a direction

    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule::flat(20));                    // replaced, not duplicated
    CHECK(f.app.wallets().links().size() == 1);
    CHECK(f.app.wallets().findLink(f.equity, f.mpesa)->fee.kind() == pesa::FeeKind::Flat);

    CHECK_THROWS_AS(f.app.wallets().setLink(f.equity, f.equity, FeeSchedule::flat(5)), Error);
    CHECK_THROWS_AS(f.app.wallets().setLink(f.equity, f.app.savings().mainPot(), FeeSchedule::flat(5)), Error);
    CHECK_THROWS_AS(f.app.wallets().setLink(f.equity, 9999, FeeSchedule::flat(5)), Error);

    f.app.wallets().removeLink(f.equity, f.mpesa);
    CHECK(f.app.wallets().links().empty());
    CHECK_THROWS_AS(f.app.wallets().removeLink(f.equity, f.mpesa), Error);
}

TEST_CASE("a transfer's fee: your --fee first, then the wallet-pair link, then the sending wallet's tariff") {
    Fixture f;
    // no link yet: Equity's own tariff (flat 30), M-Pesa's own tariff for M-Pesa -> Equity
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 5000).fee == 30);
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 5000).source == FeeSource::WalletTariff);
    CHECK(f.app.wallets().transferFee(f.mpesa, f.equity, 300).fee == 7);
    CHECK(f.app.wallets().transferFee(f.mainWallet, f.equity, 300).fee == 0);             // no tariff at all: 0

    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule::tiered({{0, 1000, 15}, {1001, std::nullopt, 40}}));
    const auto small = f.app.wallets().transferFee(f.equity, f.mpesa, 500);
    CHECK(small.fee == 15);
    CHECK(small.source == FeeSource::Link);
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 5000).fee == 40);
    CHECK(f.app.wallets().transferFee(f.mpesa, f.equity, 300).fee == 7);                  // the other direction: not linked

    const auto typed = f.app.wallets().transferFee(f.equity, f.mpesa, 500, 0);            // --fee 0 beats the link
    CHECK(typed.fee == 0);
    CHECK(typed.source == FeeSource::Override);
    CHECK_THROWS_AS((void) f.app.wallets().transferFee(f.equity, f.mpesa, 500, -1), Error);

    // an explicitly free link wins over the sending wallet's tariff
    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule{});
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 500).fee == 0);
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 500).source == FeeSource::Link);
    // removing the link falls back again
    f.app.wallets().removeLink(f.equity, f.mpesa);
    CHECK(f.app.wallets().transferFee(f.equity, f.mpesa, 500).fee == 30);
}

TEST_CASE("a transfer moves money between wallets, only the fee reduces earned, and it can be undone") {
    Fixture f;
    f.app.periods().addIncome(kToday, "Pay", 20000, f.equity);
    const auto before = f.earned();
    f.app.wallets().setLink(f.equity, f.mpesa, FeeSchedule::tiered({{0, 5000, 22}, {5001, std::nullopt, 50}}));

    const auto moved = f.app.wallets().transfer(kToday, f.equity, f.mpesa, 4000);
    CHECK(moved.fee == 22);
    CHECK(moved.feeSource == FeeSource::Link);
    CHECK(f.balance(f.equity) == 20000 - 4000 - 22);
    CHECK(f.balance(f.mpesa) == 4000);
    CHECK(f.earned() == before - 22);                                                      // not income, not spending
    CHECK(f.app.wallets().total(kToday) == f.earned());                                    // the invariant still holds
    CHECK(f.app.days().view(kToday).total() == 22);

    const auto fee = f.day()[0];
    CHECK(fee.name == "Fee: transfer Equity to M-Pesa");
    CHECK(fee.potId == f.equity);
    REQUIRE(f.app.wallets().transfers().size() == 1);
    CHECK(f.app.wallets().transfers()[0].amount == 4000);

    f.app.wallets().removeTransfer(moved.id);
    CHECK(f.earned() == before);
    CHECK(f.balance(f.mpesa) == 0);
    CHECK(f.day().empty());
    CHECK(f.app.wallets().transfers().empty());
    CHECK_THROWS_AS(f.app.wallets().removeTransfer(moved.id), Error);
}

TEST_CASE("transfer rules: no fee line when free, a typed fee, bad input, and nothing is blocked") {
    Fixture f;
    const auto free = f.app.wallets().transfer(kToday, f.mainWallet, f.equity, 500);       // Main wallet has no tariff
    CHECK(free.fee == 0);
    CHECK(f.day().empty());

    const auto typed = f.app.wallets().transfer(kToday, f.mainWallet, f.equity, 500, 12);
    CHECK(typed.feeSource == FeeSource::Override);
    CHECK(f.day().size() == 1);
    CHECK(f.day()[0].amount == 12);

    f.app.wallets().transfer(kToday, f.mainWallet, f.equity, 50000);                       // more than it holds: allowed
    CHECK(f.balance(f.mainWallet) < 0);
    CHECK(f.app.wallets().total(kToday) == f.earned());

    CHECK_THROWS_AS(f.app.wallets().transfer(kToday, f.equity, f.equity, 100), Error);
    CHECK_THROWS_AS(f.app.wallets().transfer(kToday, f.equity, f.mpesa, 0), Error);
    CHECK_THROWS_AS(f.app.wallets().transfer(kToday, f.equity, f.app.savings().mainPot(), 100), Error);
    CHECK_THROWS_AS(f.app.wallets().transfer(kToday.addDays(-30), f.equity, f.mpesa, 100), Error);   // before the period began

    Pesa bare(":memory:");
    CHECK_THROWS_AS(bare.wallets().transfer(kToday, bare.wallets().defaultWallet(), bare.wallets().add("X"), 10), Error);
}

TEST_CASE("a new period ignores transfers of the old one") {
    Fixture f;
    f.app.wallets().transfer(kToday, f.mainWallet, f.equity, 1000);
    f.app.periods().markPaid({.paidOn = kToday.addDays(1), .amount = 5000});
    const Date later = kToday.addDays(1);
    CHECK(f.app.wallets().find(f.equity, later)->balance == 0);
    CHECK(f.app.wallets().total(later) == f.app.periods().summary(later).earnedRemaining());
}

// ---------------- the inline band editor (logic) ----------------

TEST_CASE("the editor: arrows move and stop at the edges") {
    cli::TariffGrid grid("t", {{0, 100, 0}, {101, 500, 7}});
    CHECK(grid.row() == 0);
    CHECK(grid.column() == 0);
    grid.press(key(cli::Key::Up));
    grid.press(key(cli::Key::Left));
    CHECK(grid.row() == 0);
    CHECK(grid.column() == 0);
    grid.press(key(cli::Key::Down));
    grid.press(key(cli::Key::Down));
    grid.press(key(cli::Key::Right));
    grid.press(key(cli::Key::Right));
    grid.press(key(cli::Key::Right));
    CHECK(grid.row() == 1);
    CHECK(grid.column() == 2);
    grid.press(key(cli::Key::Left));
    grid.press(key(cli::Key::Up));
    CHECK(grid.row() == 0);
    CHECK(grid.column() == 1);
}

TEST_CASE("the editor: typing a digit starts editing, Enter commits, and the next band follows") {
    cli::TariffGrid grid("t", {{0, 100, 0}, {101, 500, 7}});
    grid.press(key(cli::Key::Right));                    // the To cell of band 1
    grid.press(ch('1'));
    CHECK(grid.editing());
    grid.press(ch('5'));
    grid.press(ch('0'));
    grid.press(key(cli::Key::Backspace));
    grid.press(ch('x'));                                 // letters are ignored while typing a number
    grid.press(ch('9'));
    grid.press(key(cli::Key::Enter));
    CHECK_FALSE(grid.editing());
    CHECK(grid.rows()[0].to == "159");
    CHECK(grid.rows()[1].from == "160");                 // the band after starts right after
    CHECK(contains(grid.message(), "160"));

    grid.press(key(cli::Key::Down));                     // the To cell of band 2: clear it for "and up"
    grid.press(key(cli::Key::Enter));
    for (int i = 0; i < 3; ++i) grid.press(key(cli::Key::Backspace));
    grid.press(key(cli::Key::Enter));
    CHECK(grid.rows()[1].to.empty());
    CHECK(contains(grid.render(false), "and up"));
}

TEST_CASE("the editor: an arrow key finishes the edit and moves on; Escape drops the edit") {
    cli::TariffGrid grid("t", {{0, 100, 0}, {101, 500, 7}});
    grid.press(key(cli::Key::Right));
    grid.press(key(cli::Key::Right));                    // the Fee cell
    grid.press(ch('4'));
    grid.press(key(cli::Key::Down));                     // commits "4", then moves down
    CHECK(grid.rows()[0].fee == "4");
    CHECK(grid.row() == 1);

    grid.press(ch('9'));
    grid.press(key(cli::Key::Escape));
    CHECK_FALSE(grid.editing());
    CHECK(grid.rows()[1].fee == "7");                    // unchanged
}

TEST_CASE("the editor: add and delete bands, and save refuses a bad table") {
    cli::TariffGrid grid("t", {{0, 100, 0}});
    CHECK(grid.press(ch('a')) == cli::TariffGrid::Result::Continue);
    REQUIRE(grid.rows().size() == 2);
    CHECK(grid.rows()[1].from == "101");                 // the new band begins after the one above
    CHECK(grid.row() == 1);

    std::string error;
    CHECK(grid.bands(error).has_value());                // 0-100, then 101-and up, fee 0: fine

    grid.press(key(cli::Key::Left));                     // to the From cell; make it 200 (the band above follows)
    grid.press(ch('2'));
    grid.press(ch('0'));
    grid.press(ch('0'));
    grid.press(key(cli::Key::Enter));
    CHECK(grid.rows()[0].to == "199");                   // joined up again: no gap is possible this way

    grid.press(ch('d'));
    CHECK(grid.rows().size() == 1);
    grid.press(ch('d'));
    CHECK(grid.rows().empty());
    CHECK(grid.press(ch('s')) == cli::TariffGrid::Result::Continue);   // no bands: cannot save
    CHECK(contains(grid.message(), "band"));
    grid.press(ch('a'));
    CHECK(grid.rows()[0].from == "0");
}

TEST_CASE("the editor: save, cancel, and the unsaved-changes guard") {
    {
        cli::TariffGrid grid("t", {{0, 100, 0}});
        CHECK(grid.press(ch('q')) == cli::TariffGrid::Result::Cancelled);        // nothing changed: leaves at once
    }
    {
        cli::TariffGrid grid("t", {{0, 100, 0}});
        grid.press(key(cli::Key::Right));
        grid.press(key(cli::Key::Right));
        grid.press(ch('8'));
        grid.press(key(cli::Key::Enter));
        CHECK(grid.press(ch('q')) == cli::TariffGrid::Result::Continue);         // asks first
        CHECK(contains(grid.message(), "Unsaved"));
        CHECK(grid.press(ch('q')) == cli::TariffGrid::Result::Cancelled);        // second q discards
    }
    {
        cli::TariffGrid grid("t", {{0, 100, 0}});
        grid.press(key(cli::Key::Right));
        grid.press(key(cli::Key::Right));
        grid.press(ch('8'));
        grid.press(key(cli::Key::Enter));
        grid.press(ch('q'));
        grid.press(key(cli::Key::Down));                                          // any other key disarms it
        CHECK(grid.press(ch('q')) == cli::TariffGrid::Result::Continue);
        CHECK(grid.press(ch('s')) == cli::TariffGrid::Result::Saved);
        std::string error;
        CHECK(grid.bands(error)->front().fee == 8);
    }
    cli::TariffGrid interrupted("t", {{0, 100, 0}});
    CHECK(interrupted.press(key(cli::Key::Interrupt)) == cli::TariffGrid::Result::Cancelled);
}

TEST_CASE("the editor draws the selected cell in brackets, and shows what is being typed") {
    cli::TariffGrid grid("Tariff for Cash", {{0, 100, 0}, {101, std::nullopt, 7}});
    const auto plain = grid.render(false);
    CHECK(contains(plain, "Tariff for Cash"));
    CHECK(contains(plain, "[        0]"));
    CHECK(contains(plain, "and up"));
    grid.press(key(cli::Key::Right));
    grid.press(ch('5'));
    CHECK(contains(grid.render(false), "[       5_]"));
    CHECK(contains(grid.render(true), "\x1b[7m["));                       // reverse video when colour is on
    CHECK_FALSE(contains(plain, "\x1b"));
}

TEST_CASE("key presses are decoded from the input: arrows, Delete, Enter, and a lone Escape") {
    std::istringstream in("\x1b[A\x1b[B\x1b[C\x1b[D\x1b[3~\n\x7f\x1b" "q");
    std::ostringstream out, err;
    cli::Console io(in, out, err, false);
    CHECK(io.readKey()->key == cli::Key::Up);
    CHECK(io.readKey()->key == cli::Key::Down);
    CHECK(io.readKey()->key == cli::Key::Right);
    CHECK(io.readKey()->key == cli::Key::Left);
    CHECK(io.readKey()->key == cli::Key::Delete);
    CHECK(io.readKey()->key == cli::Key::Enter);
    CHECK(io.readKey()->key == cli::Key::Backspace);
    CHECK(io.readKey()->key == cli::Key::Escape);                         // not followed by '[': a bare Escape
    const auto q = io.readKey();
    REQUIRE(q.has_value());
    CHECK(q->key == cli::Key::Char);
    CHECK(q->ch == 'q');                                                  // and the next key was not swallowed
    CHECK_FALSE(io.readKey().has_value());                                // the input ended
    CHECK_FALSE(io.isTerminal());
    CHECK(io.canEditInline());                                            // scripted input is fine for the editor
}

TEST_CASE("editTariff runs the editor from a script of keys") {
    std::istringstream in("\x1b[C\x1b[C" "5\n" "s");                      // To, Fee, type 5, Enter, save
    std::ostringstream out, err;
    cli::Console io(in, out, err, false);
    const auto bands = cli::editTariff(io, "Test", {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}});
    REQUIRE(bands.has_value());
    CHECK(bands->front().fee == 5);

    std::istringstream cancelIn("q");
    cli::Console io2(cancelIn, out, err, false);
    CHECK_FALSE(cli::editTariff(io2, "Test", {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}}).has_value());

    std::istringstream ended("");
    cli::Console io3(ended, out, err, false);
    CHECK_FALSE(cli::editTariff(io3, "Test", {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}}).has_value());
}

// ---------------- the command line ----------------

TEST_CASE("daily entries never ask about wallets or tariffs") {
    Session s("");                                                         // no answers at all: any question would cancel
    s.run("wallet add M-Pesa --preset mpesa --default --yes");
    s.out.str("");
    CHECK(s.run("entry oneoff today 250 Lunch") == 0);                     // default wallet + its tariff, automatically
    CHECK(contains(s.output(), "Fee: Lunch"));
    CHECK(contains(s.output(), "Spent 257"));
    s.run("wallet add Equity --type bank --yes");
    s.out.str("");
    CHECK(s.run("entry oneoff today 100 Fuel --wallet Equity") == 0);      // that wallet's tariff (none)
    CHECK_FALSE(contains(s.output(), "Fee: Fuel"));
    CHECK(s.run("entry oneoff today 250 Gift --wallet M-Pesa --fee 3") == 0);
    CHECK(contains(s.output(), "Fee: Gift"));
    CHECK(s.run("entry oneoff today 250 Gift2 --wallet M-Pesa --fee 0") == 0);
    CHECK_FALSE(contains(s.output(), "Fee: Gift2"));
    CHECK(s.run("entry oneoff today 250 X --savings --fee 3") == 1);
    CHECK(s.run("entry oneoff today 250 X --wallet M-Pesa --pot Equity") == 1);
    CHECK(s.errors().find("not both") != std::string::npos);
}

TEST_CASE("entry fee changes a typed fee, or goes back to the tariff") {
    Session s;
    s.run("wallet add M-Pesa --preset mpesa --default --yes");
    s.run("entry oneoff today 250 Lunch --fee 2");
    const auto lunch = s.app.days().view(Date::today()).entries[0].id;
    CHECK(s.run("entry fee " + std::to_string(lunch) + " 0") == 0);
    CHECK(s.app.days().view(Date::today()).entries.size() == 1);
    CHECK(s.run("entry fee " + std::to_string(lunch) + " auto") == 0);
    CHECK(s.app.days().view(Date::today()).entries[1].amount == 7);
}

TEST_CASE("wallet add: choose a preset, see the whole table, and accept with Enter") {
    Session t("Equity\n2\n2\n\n");                                         // name, type 2 = Bank, preset 2 = M-Pesa, Enter
    CHECK(t.run("wallet add") == 0);
    const auto equity = t.wallet("Equity");
    REQUIRE(equity.has_value());
    CHECK(equity->type == pesa::WalletType::Bank);
    CHECK(equity->fee.feeFor(2500) == 33);
    CHECK(contains(t.output(), "Preset 'M-Pesa' for Equity"));
    CHECK(contains(t.output(), "20,001"));                                 // the full table was shown before saving
    CHECK(contains(t.output(), "Accept (Enter or a)"));
}

TEST_CASE("wallet add: c cancels without saving, and no preset means no fee and no preview") {
    Session cancel("Equity\n2\n2\nc\n");
    CHECK(cancel.run("wallet add") == 1);
    CHECK(contains(cancel.output(), "Cancelled."));
    CHECK_FALSE(cancel.wallet("Equity").has_value());

    Session quit("Equity\n2\n2\nq\n");                                     // q cancels too
    CHECK(quit.run("wallet add") == 1);
    CHECK_FALSE(quit.wallet("Equity").has_value());

    Session none("Cash\n1\n1\n");                                          // type 1 = Cash, preset 1 = no fee
    CHECK(none.run("wallet add") == 0);
    CHECK(none.wallet("Cash")->fee.kind() == pesa::FeeKind::None);
    CHECK_FALSE(contains(none.output(), "Accept (Enter"));
}

TEST_CASE("wallet add: u updates the bands before saving, by CSV or with the editor") {
    TempDir dir("pesa_wallet_csv");
    writeText(dir.path / "mine.csv", "min_amount,max_amount,fee\n0,500,0\n501,,10\n");

    Session csv("Equity\n2\n2\nu\n2\n" + (dir.path / "mine.csv").string() + "\n\n");   // u, "import", the file, then Enter
    CHECK(csv.run("wallet add") == 0);
    REQUIRE(csv.wallet("Equity").has_value());
    CHECK(csv.wallet("Equity")->fee.tiers().size() == 2);
    CHECK(csv.wallet("Equity")->fee.feeFor(900) == 10);

    // u, "edit here", then keys: down, right, right, type 9, Enter, save; then Enter accepts
    Session edit("Equity\n2\n2\nu\n1\n\x1b[B\x1b[C\x1b[C" "9\ns\n");
    CHECK(edit.run("wallet add") == 0);
    CHECK(edit.wallet("Equity")->fee.feeFor(300) == 9);                    // M-Pesa's 101-500 band, changed from 7 to 9
    CHECK(edit.wallet("Equity")->fee.feeFor(1000) == 13);                  // the rest is as the preset

    Session bad("Equity\n2\n2\nu\n2\n" + (dir.path / "missing.csv").string() + "\nc\n");   // an unreadable file: nothing changes
    CHECK(bad.run("wallet add") == 1);
    CHECK(contains(bad.output(), "Could not open"));
    CHECK_FALSE(bad.wallet("Equity").has_value());
}

TEST_CASE("wallet add with my own bands opens the editor") {
    Session s("Digi\n4\n3\n\x1b[C\x1b[C" "6\ns");                         // type Digital, "Custom", editor: fee 6, save
    CHECK(s.run("wallet add") == 0);
    CHECK(s.wallet("Digi")->type == pesa::WalletType::Digital);
    CHECK(s.wallet("Digi")->fee.feeFor(100) == 6);
}

TEST_CASE("wallet add one-liners: --preset needs a known preset, and --yes skips the preview") {
    Session s;
    CHECK(s.run("wallet add Equity --type bank --preset mpesa --yes") == 0);
    CHECK(s.wallet("Equity")->fee.feeFor(300) == 7);
    CHECK(s.run("wallet add Wise --type digital --preset paypal --yes") == 1);
    CHECK(contains(s.errors(), "wallet preset list"));
    CHECK(s.run("wallet add Cash --type cash --preset none") == 0);
    CHECK(s.run("wallet add Odd --type crypto") == 1);
    CHECK(s.run("wallet add Equity") == 1);                                // the name is taken
    CHECK(s.run("wallet type Cash digital") == 0);
    CHECK(s.wallet("Cash")->type == pesa::WalletType::Digital);
    CHECK(s.run("wallet default Equity") == 0);
    CHECK(s.app.wallets().defaultWallet() == s.wallet("Equity")->id);
}

TEST_CASE("wallet tariff: show, set with a preview, edit with the arrow keys, export and import") {
    TempDir dir("pesa_wallet_tariff");
    Session s;
    s.run("wallet add Equity --type bank --yes");
    s.out.str("");
    CHECK(s.run("wallet tariff Equity") == 0);
    CHECK(contains(s.output(), "no fees"));

    CHECK(s.run("wallet tariff set Equity --preset mpesa --yes") == 0);
    CHECK(s.wallet("Equity")->fee.feeFor(300) == 7);

    CHECK(s.run("wallet tariff export Equity --dir " + dir.path.string()) == 0);
    CHECK(fs::exists(dir.path / "Equity_tariff.csv"));
    CHECK(s.run("wallet tariff export Equity --dir " + dir.path.string()) == 1);        // will not overwrite
    CHECK(s.run("wallet tariff export Equity --dir " + dir.path.string() + " --yes") == 0);

    writeText(dir.path / "new.csv", "0,1000,0\n1001,,20\n");
    CHECK(s.run("wallet tariff import Equity " + (dir.path / "new.csv").string() + " --yes") == 0);
    CHECK(s.wallet("Equity")->fee.feeFor(5000) == 20);
    CHECK(s.run("wallet tariff set Equity --csv " + (dir.path / "nope.csv").string() + " --yes") == 1);
    CHECK(s.wallet("Equity")->fee.feeFor(5000) == 20);                                  // unchanged

    CHECK(s.run("wallet tariff set Equity --flat 15 --percent 2 --yes") == 1);           // two kinds at once
    CHECK(s.run("wallet tariff set Equity") == 1);                                       // nothing to set
    CHECK(s.run("wallet tariff set Equity --clear") == 0);
    CHECK(s.wallet("Equity")->fee.kind() == pesa::FeeKind::None);
}

TEST_CASE("wallet tariff set asks to accept, and c leaves the tariff alone") {
    Session s("c\n");
    s.run("wallet add Equity --yes");
    CHECK(s.run("wallet tariff set Equity --preset mpesa") == 0);
    CHECK(contains(s.output(), "Nothing was changed"));
    CHECK(s.wallet("Equity")->fee.kind() == pesa::FeeKind::None);
}

TEST_CASE("wallet tariff edit changes the bands with the arrow keys") {
    Session s("\x1b[C\x1b[C" "5\ns");                                      // To, Fee, 5, Enter, save
    s.run("wallet add Cash --yes");
    CHECK(s.run("wallet tariff edit Cash") == 0);
    CHECK(s.wallet("Cash")->fee.feeFor(100) == 5);

    Session quit("q");
    quit.run("wallet add Cash --yes");
    CHECK(quit.run("wallet tariff edit Cash") == 0);
    CHECK(contains(quit.output(), "Nothing was changed"));
}

TEST_CASE("wallet link: by flags, by CSV template and import, guided, and removal") {
    TempDir dir("pesa_wallet_link");
    Session s;
    s.run("wallet add Equity --type bank --yes");
    s.run("wallet add Walle --type digital --yes");

    CHECK(s.run("wallet link Equity Walle --template --dir " + dir.path.string()) == 0);
    const auto tpl = dir.path / "Equity_to_Walle_template.csv";
    REQUIRE(fs::exists(tpl));
    CHECK(contains(readText(tpl), "min_amount,max_amount,fee"));
    CHECK(contains(s.output(), "--csv"));
    CHECK(s.run("wallet link Equity Walle --template --dir " + dir.path.string()) == 1);   // no silent overwrite

    writeText(tpl, "min_amount,max_amount,fee\n0,1000,15\n1001,,40\n");
    CHECK(s.run("wallet link Equity Walle --csv " + tpl.string() + " --yes") == 0);
    CHECK(s.app.wallets().findLink(s.wallet("Equity")->id, s.wallet("Walle")->id)->fee.feeFor(5000) == 40);
    s.out.str("");
    CHECK(s.run("wallet links") == 0);
    CHECK(contains(s.output(), "Equity"));
    CHECK(contains(s.output(), "Walle"));

    CHECK(s.run("wallet link Equity Walle --preset mpesa --yes") == 0);                    // replaced
    CHECK(s.app.wallets().links().size() == 1);
    CHECK(s.run("wallet link Equity Equity --preset mpesa --yes") == 1);
    CHECK(s.run("wallet link Equity Nowhere --preset mpesa --yes") == 1);
    CHECK(s.run("wallet link Equity Walle --remove") == 0);
    CHECK(s.app.wallets().links().empty());
    CHECK(s.run("wallet link Equity Walle --remove") == 1);

    // guided: pick the destination from the list, "Use a preset" (1), the first preset (1), Enter to accept
    Session g("1\n1\n1\n\n");
    g.run("wallet add Equity --yes");
    g.run("wallet add Walle --yes");
    CHECK(g.run("wallet link Equity") == 0);
    CHECK(contains(g.output(), "Transfers TO which wallet"));
    CHECK(g.app.wallets().links().size() == 1);
    CHECK(g.app.wallets().links()[0].toName != "Equity");
    CHECK(g.app.wallets().links()[0].fee.feeFor(300) == 7);

    // guided, "Generate a CSV template" (3)
    Session t("3\n");
    t.run("wallet add Equity --yes");
    t.run("wallet add Walle --yes");
    CHECK(t.run("wallet link Equity Walle --dir " + dir.path.string() + " --yes") == 0);
    CHECK(t.app.wallets().links().empty());                                // a template changes nothing
}

TEST_CASE("wallet link --edit uses the arrow-key editor, and 'make it free' is a real choice") {
    Session s("\x1b[C\x1b[C" "20\ns\n");
    s.run("wallet add Equity --yes");
    s.run("wallet add Walle --yes");
    CHECK(s.run("wallet link Equity Walle --edit --yes") == 0);
    CHECK(s.app.wallets().links()[0].fee.feeFor(100) == 20);

    Session f("5\n");                                                      // guided choice 5 = make it free
    f.run("wallet add Equity --preset mpesa --yes");
    f.run("wallet add Walle --yes");
    CHECK(f.run("wallet link Equity Walle --yes") == 0);
    CHECK(f.app.wallets().transferFee(f.wallet("Equity")->id, f.wallet("Walle")->id, 5000).fee == 0);
    CHECK(f.app.wallets().transferFee(f.wallet("Equity")->id, f.wallet("Walle")->id, 5000).source == FeeSource::Link);
}

TEST_CASE("wallet transfer: tells where the fee came from, takes --fee, and can be undone") {
    Session s;
    s.run("wallet add Equity --type bank --yes");
    s.run("wallet tariff set Equity --flat 30 --yes");
    s.run("wallet add M-Pesa --type mobile --preset mpesa --yes");
    s.out.str("");
    CHECK(s.run("wallet transfer 5,000 --from Equity --to M-Pesa") == 0);
    CHECK(contains(s.output(), "Moved KES 5,000 from Equity to M-Pesa"));
    CHECK(contains(s.output(), "Fee KES 30"));
    CHECK(contains(s.output(), "sending wallet's own tariff"));

    s.run("wallet link Equity M-Pesa --flat 12 --yes");
    s.out.str("");
    CHECK(s.run("wallet transfer 5000 --from Equity --to M-Pesa") == 0);
    CHECK(contains(s.output(), "Fee KES 12"));
    CHECK(contains(s.output(), "transfer tariff between these wallets"));
    s.out.str("");
    CHECK(s.run("wallet transfer 5000 --from Equity --to M-Pesa --fee 0") == 0);
    CHECK(contains(s.output(), "No fee."));
    CHECK(s.run("wallet transfer 5000 --from Equity --to Equity") == 1);
    CHECK(s.run("wallet transfer 5000 --from Equity --to Nowhere") == 1);

    s.out.str("");
    CHECK(s.run("wallet transfers") == 0);
    CHECK(contains(s.output(), "link"));
    CHECK(contains(s.output(), "override"));
    const auto id = s.app.wallets().transfers()[0].id;
    CHECK(s.run("wallet untransfer " + std::to_string(id)) == 0);
    CHECK(s.app.wallets().transfers().size() == 2);
    CHECK(s.run("wallet untransfer 9999") == 1);

    Session g("5,000\n2\n3\n");                                            // guided: amount, from, to
    g.run("wallet add Equity --yes");
    g.run("wallet add M-Pesa --yes");
    CHECK(g.run("wallet transfer") == 0);
    CHECK(g.app.wallets().transfers().size() == 1);
}

TEST_CASE("wallet preset: list, show, edit with the arrow keys, new, import and delete") {
    TempDir dir("pesa_wallet_preset");
    Session s;
    CHECK(s.run("wallet preset list") == 0);
    CHECK(contains(s.output(), "M-Pesa"));
    s.out.str("");
    CHECK(s.run("wallet preset show mpesa") == 0);
    CHECK(contains(s.output(), "20,001"));
    CHECK(s.run("wallet preset show paypal") == 1);

    Session e("\x1b[B\x1b[C\x1b[C" "9\ns");                                // M-Pesa band 2 fee 7 -> 9
    CHECK(e.run("wallet preset edit mpesa") == 0);
    CHECK(e.app.tariffPresets().find("mpesa")->fee.feeFor(300) == 9);
    CHECK(e.app.tariffPresets().find("mpesa")->type == "Mobile Money");     // the type is kept

    Session n("\x1b[C\x1b[C" "25\ns");
    CHECK(n.run("wallet preset new MyBank --type bank") == 0);
    CHECK(n.app.tariffPresets().find("mybank")->type == "Bank");
    CHECK(n.app.tariffPresets().find("mybank")->fee.feeFor(100) == 25);
    CHECK(n.run("wallet preset new MyBank --type bank") == 1);              // already there

    writeText(dir.path / "p.csv", "0,2000,0\n2001,,35\n");
    CHECK(s.run("wallet preset import Acme " + (dir.path / "p.csv").string() + " --type digital --yes") == 0);
    CHECK(s.app.tariffPresets().find("acme")->type == "Digital");
    CHECK(s.app.tariffPresets().find("acme")->fee.feeFor(9000) == 35);

    CHECK(s.run("wallet preset delete acme --yes") == 0);
    CHECK_FALSE(s.app.tariffPresets().find("acme").has_value());
    Session keep("n\n");
    CHECK(keep.run("wallet preset delete mpesa") == 0);
    CHECK(keep.app.tariffPresets().find("mpesa").has_value());
}

TEST_CASE("a wallet added from a preset keeps its own copy of the tariff") {
    Session s;
    s.run("wallet add Equity --preset mpesa --yes");
    s.run("wallet preset delete mpesa --yes");
    CHECK(s.wallet("Equity")->fee.feeFor(300) == 7);                       // deleting a preset changes no wallet

    Session t;
    t.run("wallet add Equity --preset mpesa --yes");
    t.app.tariffPresets().set({"M-Pesa", "Mobile Money", FeeSchedule::flat(1)});
    CHECK(t.wallet("Equity")->fee.feeFor(300) == 7);                       // nor does editing it
}

TEST_CASE("the old pot commands still understand --preset, now from the preset file") {
    Session s;
    CHECK(s.run("pot add Mp --preset mpesa") == 0);
    CHECK(s.wallet("Mp")->fee.feeFor(300) == 7);
    s.app.tariffPresets().set({"Flatty", "Bank", FeeSchedule::tiered({{0, std::nullopt, 4}})});
    CHECK(s.run("pot fee Mp --preset flatty") == 0);
    CHECK(s.wallet("Mp")->fee.feeFor(300) == 4);
    CHECK(s.run("pot fee Mp --preset nonesuch") == 1);
}