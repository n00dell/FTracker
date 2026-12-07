//
// Created by lee on 12/3/26.
//
//
// FTracker/tests/test_cli_safety.cpp
// The CLI side of safe to spend, undo for "I got paid", and backups.
#include <doctest/doctest.h>

#include <cli/commands.h>

#include "temp_db.h"

#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace {
    // A pretend terminal on an in-memory database.
    struct Session {
        pesa::Pesa app{":memory:"};
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        cli::Console io;
        cli::Context ctx;

        explicit Session(const std::string &input = "") : in(input), io(in, out, err, false), ctx{app, io} {}

        int run(const std::string &line) { return cli::runGuarded(ctx, cli::splitLine(line)); }
        [[nodiscard]] std::string output() const { return out.str(); }
        [[nodiscard]] std::string errors() const { return err.str(); }
    };

    // The same, on a real file, so backups can be made. The folder and its copies delete themselves.
    struct FileSession {
        fs::path dir;
        std::unique_ptr<pesa::Pesa> app;
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        cli::Console io;
        cli::Context ctx;

        explicit FileSession(const std::string &input = "", const std::string &name = "pesa_cli_safety")
            : dir(make(name)), app(std::make_unique<pesa::Pesa>(dir / "pesa.db")), in(input),
              io(in, out, err, false), ctx{*app, io} {}

        ~FileSession() {
            app.reset();
            std::error_code ec;
            fs::remove_all(dir, ec);
        }

        int run(const std::string &line) { return cli::runGuarded(ctx, cli::splitLine(line)); }
        [[nodiscard]] std::string output() const { return out.str(); }
        [[nodiscard]] std::string errors() const { return err.str(); }

    private:
        static fs::path make(const std::string &name) {
            const fs::path p = fs::temp_directory_path() / name;
            std::error_code ec;
            fs::remove_all(p, ec);
            fs::create_directories(p);
            return p;
        }
    };

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
}

TEST_CASE("status shows safe to spend, and the horizon decides which figure leads") {
    Session s;
    const auto today = pesa::Date::today();
    s.app.completeSetup({.mode = pesa::IncomeMode::Regular, .pay = 70000, .payday = today.addDays(10),
                         .startingBalance = 40000}, today.addDays(-4));

    CHECK(s.run("status") == 0);
    CHECK(contains(s.output(), "Safe to spend, 10 days until payday"));
    CHECK(contains(s.output(), "> Per day"));                            // the default leads
    CHECK(contains(s.output(), "4,000"));
    CHECK(contains(s.output(), "40,000"));

    s.out.str("");
    CHECK(s.run("status --horizon week") == 0);
    CHECK(contains(s.output(), "> Per week"));
    CHECK_FALSE(contains(s.output(), "> Per day"));
    CHECK(s.app.settings().safeHorizon() == pesa::Horizon::Day);         // --horizon is for this once only

    CHECK(s.run("settings horizon period") == 0);
    CHECK(s.app.settings().safeHorizon() == pesa::Horizon::Period);
    s.out.str("");
    CHECK(s.run("status") == 0);
    CHECK(contains(s.output(), "> Whole period"));

    CHECK(s.run("status --horizon fortnight") == 1);
    CHECK(contains(s.errors(), "Use day, week or period"));
    CHECK(s.run("settings horizon fortnight") == 1);
}

TEST_CASE("status says so when committed spending is more than is left, and with no payday") {
    Session s;
    s.app.completeSetup({.mode = pesa::IncomeMode::Irregular, .startingBalance = 1000}, pesa::Date::today());
    s.app.entries().addOneOff(pesa::Date::today().addDays(3), "Rent", 5000);
    CHECK(s.run("status") == 0);
    CHECK(contains(s.output(), "no payday to count down to"));
    CHECK(contains(s.output(), "Next 30 days"));
    CHECK(contains(s.output(), "more than you have left"));
}

TEST_CASE("paid --undo shows what changes, asks, and then reverses the latest pay") {
    Session s("n\n");
    const auto today = pesa::Date::today();
    s.app.completeSetup({.mode = pesa::IncomeMode::Regular, .pay = 70000, .payday = today.addDays(10),
                         .startingBalance = 12000}, today.addDays(-20));
    CHECK(s.run("paid --undo") == 1);                                    // nothing recorded by Pesa to undo yet
    CHECK(contains(s.errors(), "no \"I got paid\" that Pesa can undo"));

    CHECK(s.run("paid --amount 70,000") == 0);
    const auto paidStart = s.app.periods().current()->start;
    s.out.str("");
    CHECK(s.run("paid --undo") == 0);                                    // the answer is "n"
    CHECK(contains(s.output(), "Takes KES 12,000 back out of savings"));
    CHECK(contains(s.output(), "Nothing was changed."));
    CHECK(s.app.periods().current()->start == paidStart);

    s.out.str("");
    CHECK(s.run("paid --undo --yes") == 0);
    CHECK(contains(s.output(), "Undone."));
    CHECK(s.app.periods().current()->start == today.addDays(-20));
    CHECK(s.app.savings().total() == 0);
}

TEST_CASE("backups need a database file, and say so in plain words") {
    Session s;
    CHECK(s.run("backup now") == 1);
    CHECK(contains(s.errors(), "no file"));
}

TEST_CASE("backup now, list, restore and export work from the command line") {
    FileSession s;
    s.app->categories().add("Food");
    s.app->settings().setBackupFolder((s.dir / "copies").string());

    CHECK(s.run("backup now") == 0);
    CHECK(contains(s.output(), "Backed up to"));
    s.out.str("");
    CHECK(s.run("backup list") == 0);
    CHECK(contains(s.output(), "by hand"));

    s.app->categories().add("Transport");
    s.out.str("");
    CHECK(s.run("backup restore 1 --yes") == 0);                          // number 1 from the list
    CHECK(contains(s.output(), "Restored"));
    CHECK(contains(s.output(), "To undo this"));
    CHECK(s.app->categories().list().size() == 2);                        // Food and Misc: Transport is gone

    s.out.str("");
    CHECK(s.run("backup restore") == 1);                                  // no answer given: the end of the input cancels
    CHECK(contains(s.output(), "Cancelled."));
    CHECK(s.run("backup restore 99 --yes") == 1);                         // not a number in the list: treated as a path
    CHECK(contains(s.errors(), "no file at"));

    s.out.str("");
    CHECK(s.run("backup export") == 0);
    CHECK(contains(s.output(), "Exported 12 files"));
    CHECK(contains(s.output(), "not locked"));
}

TEST_CASE("opening Pesa makes one automatic copy a day, and the setting can switch it off") {
    FileSession s("", "pesa_cli_safety_auto");
    s.app->settings().setBackupFolder((s.dir / "copies").string());

    cli::runStartup(s.ctx, false);                                        // not set up yet: nothing to protect
    CHECK(s.app->backups().list().empty());

    s.app->completeSetup({.mode = pesa::IncomeMode::Irregular}, pesa::Date::today());
    cli::runStartup(s.ctx, false);
    REQUIRE(s.app->backups().list().size() == 1);
    CHECK(s.app->backups().list()[0].kind == pesa::BackupKind::Automatic);
    CHECK(s.err.str().empty());                                           // quiet when it works

    cli::runStartup(s.ctx, false);
    CHECK(s.app->backups().list().size() == 1);                           // the same day: no second copy

    CHECK(s.run("settings autobackup off") == 0);
    CHECK_FALSE(s.app->settings().autoBackupEnabled());
    CHECK(s.run("settings backupfolder default") == 0);
    CHECK_FALSE(s.app->settings().backupFolder().has_value());
}
