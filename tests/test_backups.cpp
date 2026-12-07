//
// Created by lee on 12/3/26.
//
//
// FTracker/tests/test_backups.cpp
// Backups, automatic copies, restoring and CSV export.
#include <doctest/doctest.h>

#include <pesa/pesa.h>

#include "raw_sql.h"
#include "temp_db.h"

#include <filesystem>
#include <fstream>
#include <sstream>

using pesa::Date;
using pesa::Error;
using pesa::Pesa;
using pesa::TimeOfDay;
namespace fs = std::filesystem;

namespace {
    const Date kDay = Date::parse("2026-12-01");
    const TimeOfDay kNoon{12, 0};

    // A folder in the temp area that deletes itself.
    struct TempDir {
        fs::path path;
        explicit TempDir(const std::string &name) : path(fs::temp_directory_path() / name) { clean(); }
        ~TempDir() { clean(); }
        TempDir(const TempDir &) = delete;
        TempDir &operator=(const TempDir &) = delete;
    private:
        void clean() const { std::error_code ec; fs::remove_all(path, ec); }
    };

    // A real database file with its backups in a folder of its own.
    struct Fixture {
        TempDir dir{"pesa_bk_test"};
        Pesa app;
        Fixture() : app((fs::create_directories(dir.path), dir.path / "pesa.db")) {
            app.settings().setBackupFolder((dir.path / "copies").string());
        }
    };

    std::string readAll(const fs::path &file) {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream s;
        s << in.rdbuf();
        return s.str();
    }
}

TEST_CASE("an in-memory database has nothing to back up") {
    Pesa app(":memory:");
    CHECK_FALSE(app.backups().available());
    CHECK_THROWS_AS((void)app.backups().backUp(kDay, kNoon), Error);
    CHECK_FALSE(app.backups().autoBackupIfDue(kDay).has_value());
    CHECK(app.backups().list().empty());
}

TEST_CASE("a backup is a complete copy that opens as a Pesa file") {
    Fixture f;
    f.app.categories().add("Food");
    const auto file = f.app.backups().backUp(kDay, kNoon);
    CHECK(fs::exists(file));
    CHECK(file.filename().string() == "pesa-2026-12-01-1200.db");

    const auto second = f.app.backups().backUp(kDay, kNoon);       // the same minute: it never overwrites
    CHECK(second != file);
    CHECK(f.app.backups().list().size() == 2);

    Pesa copy(file);
    bool hasFood = false;
    for (const auto &c: copy.categories().list()) hasFood = hasFood || c.name == "Food";
    CHECK(hasFood);
}

TEST_CASE("an automatic copy is made once a day, and only the newest seven are kept") {
    Fixture f;
    CHECK(f.app.backups().autoBackupIfDue(kDay).has_value());
    CHECK_FALSE(f.app.backups().autoBackupIfDue(kDay).has_value());   // already made today

    for (int i = 1; i <= 9; ++i) f.app.backups().autoBackupIfDue(kDay.addDays(i));
    f.app.backups().backUp(kDay, kNoon);                                // a copy by hand is never pruned

    int automatic = 0, manual = 0;
    for (const auto &b: f.app.backups().list()) {
        (b.kind == pesa::BackupKind::Automatic ? automatic : manual)++;
    }
    CHECK(automatic == 7);
    CHECK(manual == 1);
    CHECK_FALSE(fs::exists(f.dir.path / "copies" / "pesa-auto-2026-12-01.db"));   // the oldest went
    CHECK(fs::exists(f.dir.path / "copies" / "pesa-auto-2026-12-10.db"));

    f.app.settings().setAutoBackupEnabled(false);
    CHECK_FALSE(f.app.backups().autoBackupIfDue(kDay.addDays(20)).has_value());
}

TEST_CASE("restoring brings the old data back and saves the current data first") {
    Fixture f;
    f.app.categories().add("Food");
    const auto backup = f.app.backups().backUp(kDay, kNoon);
    f.app.categories().add("Transport");

    const auto done = f.app.backups().restore(backup, kDay, {13, 30});
    CHECK(done.name == backup.filename().string());
    CHECK(done.backupVersion == done.currentVersion);
    CHECK(fs::exists(done.safetyCopy));

    std::vector<std::string> names;
    for (const auto &c: f.app.categories().list()) names.push_back(c.name);
    CHECK(names == std::vector<std::string>{"Food", "Misc"});          // Transport is gone
    CHECK(f.app.log().list().front().message.find("Restored from backup") != std::string::npos);

    // The safety copy still has what was lost, so the restore can be undone.
    f.app.backups().restore(done.safetyCopy, kDay, {13, 31});
    names.clear();
    for (const auto &c: f.app.categories().list()) names.push_back(c.name);
    CHECK(names == std::vector<std::string>{"Food", "Transport", "Misc"});
    CHECK(f.app.schemaVersion() == done.currentVersion);               // and the file still works afterwards
    CHECK_NOTHROW(f.app.categories().add("Home"));
}

TEST_CASE("a damaged file, a file that is not Pesa's, and a backup from a newer Pesa are refused untouched") {
    Fixture f;
    f.app.categories().add("Food");

    CHECK_THROWS_AS(f.app.backups().restore(f.dir.path / "nothing.db", kDay, kNoon), Error);

    const auto text = f.dir.path / "notes.db";
    std::ofstream(text) << "this is not a database at all, just some text that is long enough to look like a file";
    CHECK_THROWS_AS(f.app.backups().restore(text, kDay, kNoon), Error);

    const auto other = f.dir.path / "other.db";                          // a real database, but not Pesa's
    rawSql(other, "CREATE TABLE t (a INTEGER); INSERT INTO t VALUES (1);");
    CHECK_THROWS_AS(f.app.backups().restore(other, kDay, kNoon), Error);

    const auto newer = f.dir.path / "newer.db";
    rawSql(newer, "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL); "
                  "INSERT INTO meta VALUES ('schema_version', '999');");
    try {
        f.app.backups().restore(newer, kDay, kNoon);
        FAIL("a backup from a newer Pesa must be refused");
    } catch (const Error &e) {
        CHECK(std::string(e.what()).find("newer Pesa") != std::string::npos);
    }

    CHECK(f.app.backups().list().empty());                               // nothing was saved: nothing was started
    CHECK(f.app.categories().list().size() == 2);                        // and the data is untouched
}

TEST_CASE("an older backup is upgraded when it is restored") {
    Fixture f;
    const auto old = f.dir.path / "old_v1.db";
    rawSql(old, R"sql(
        CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
        CREATE TABLE categories (
            id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE,
            sort_order INTEGER NOT NULL, is_active INTEGER NOT NULL DEFAULT 1);
        INSERT INTO categories(name, sort_order) VALUES ('Food', 1);
        INSERT INTO meta VALUES ('schema_version', '1');
    )sql");

    const auto done = f.app.backups().restore(old, kDay, kNoon);
    CHECK(done.backupVersion == 1);
    CHECK(done.currentVersion > 1);
    CHECK(f.app.schemaVersion() == done.currentVersion);
    const auto categories = f.app.categories().list();
    REQUIRE(categories.size() == 2);                                     // Food, plus the built-in Misc
    CHECK(categories[0].name == "Food");
    CHECK(categories[1].isSystem);
}

TEST_CASE("a CSV export writes readable files and quotes awkward text") {
    Fixture f;
    const auto cat = f.app.categories().add("Food");
    f.app.items().add({.categoryId = cat, .name = "Beans", .defaultAmount = 120});
    f.app.entries().addOneOff(kDay, "Beans, \"2kg\"", 240);
    f.app.entries().addFromItem(kDay, 1);

    const auto done = f.app.backups().exportCsv(kDay, kNoon);
    CHECK(done.files.size() == 12);
    CHECK(fs::exists(done.folder / "entries.csv"));
    CHECK(fs::exists(done.folder / "ledger.csv"));

    const std::string entries = readAll(done.folder / "entries.csv");
    CHECK(entries.starts_with("date,category,name,amount,state,paid_from,original_amount\r\n"));
    CHECK(entries.find("2026-12-01,One-off,\"Beans, \"\"2kg\"\"\",240,added,earned,") != std::string::npos);
    CHECK(entries.find("2026-12-01,Food,Beans,120,added,earned,") != std::string::npos);

    const auto again = f.app.backups().exportCsv(kDay, kNoon);           // same minute: a new folder, nothing overwritten
    CHECK(again.folder != done.folder);
}
