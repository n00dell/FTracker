//
// Created by lee on 12/3/26.
//
// FTracker/core/src/backups.cpp
#include <pesa/backups.h>

#include "db.h"
#include "log_sql.h"
#include "migrations.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>

namespace pesa {
    namespace fs = std::filesystem;

    namespace {
        constexpr int kKeepAutomatic = 7;
        constexpr const char *kAutoPrefix = "pesa-auto-";
        constexpr const char *kBeforeRestorePrefix = "pesa-before-restore-";

        std::string two(int n) {
            char text[8];
            std::snprintf(text, sizeof text, "%02d", n);
            return text;
        }

        std::string stamp(const Date &today, TimeOfDay now) {
            return today.toString() + "-" + two(now.hour) + two(now.minute);
        }

        // name.ext, or name-2.ext, name-3.ext ... when that already exists.
        fs::path uniquePath(const fs::path &folder, const std::string &name, const std::string &ext) {
            fs::path candidate = folder / (name + ext);
            for (int n = 2; fs::exists(candidate); ++n) candidate = folder / (name + "-" + std::to_string(n) + ext);
            return candidate;
        }

        BackupKind kindOf(const std::string &name) {
            if (name.starts_with(kAutoPrefix)) return BackupKind::Automatic;
            if (name.starts_with(kBeforeRestorePrefix)) return BackupKind::BeforeRestore;
            return BackupKind::Manual;
        }

        // Opens a backup file read-only (it is never changed) and checks it is a healthy Pesa file.
        // Returns its data version.
        int inspectBackup(const fs::path &file) {
            if (!fs::exists(file)) throw Error("There is no file at " + file.string() + ".");

            sqlite3 *raw = nullptr;
            const int rc = sqlite3_open_v2(file.string().c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
            std::unique_ptr<sqlite3, detail::DbCloser> db(raw);
            if (rc != SQLITE_OK) throw Error("That file could not be opened as a database.");

            // 1. Is it healthy? ("ok" is the only good answer.)
            std::string verdict;
            auto onRow = [](void *out, int columns, char **values, char **) -> int {
                if (columns > 0 && values[0] && static_cast<std::string *>(out)->empty()) {
                    *static_cast<std::string *>(out) = values[0];
                }
                return 0;
            };
            if (sqlite3_exec(db.get(), "PRAGMA integrity_check;", onRow, &verdict, nullptr) != SQLITE_OK) {
                throw Error("That file is not a Pesa backup (it is not a readable database).");
            }
            if (verdict != "ok") throw Error("That backup is damaged, so it was not restored.");

            // 2. Is it Pesa's? Pesa files have a meta table with a schema version.
            std::string version;
            if (sqlite3_exec(db.get(), "SELECT value FROM meta WHERE key = 'schema_version';", onRow, &version,
                             nullptr) != SQLITE_OK || version.empty()) {
                throw Error("That file is not a Pesa backup.");
            }
            try {
                return std::stoi(version);
            } catch (...) {
                throw Error("That file is not a Pesa backup.");
            }
        }

        // CSV: a field with a comma, quote or line break is wrapped in quotes, and quotes are doubled.
        std::string csvField(const std::string &text) {
            if (text.find_first_of(",\"\r\n") == std::string::npos) return text;
            std::string out = "\"";
            for (const char c: text) {
                if (c == '"') out += '"';
                out += c;
            }
            return out + "\"";
        }

        struct CsvTable {
            const char *file;
            const char *sql;
        };

        // What each file holds. Written as readable SELECTs, with names instead of ids.
        constexpr CsvTable kTables[] = {
            {"entries.csv",
                "SELECT e.date AS date, COALESCE(c.name, 'One-off') AS category, e.name AS name, e.amount AS amount, "
                "CASE e.kind WHEN 0 THEN 'auto' WHEN 1 THEN 'edited' WHEN 2 THEN 'added' ELSE 'skipped' END AS state, "
                "CASE e.funded_from WHEN 0 THEN 'earned' ELSE 'savings' END AS paid_from, "
                "e.original_amount AS original_amount "
                "FROM entries e LEFT JOIN categories c ON c.id = e.category_id ORDER BY e.date, e.id"},
            {"ledger.csv",
                "SELECT l.date AS date, p.name AS pot, l.amount AS amount, "
                "CASE l.kind WHEN 0 THEN 'Opening balance' WHEN 1 THEN 'Period remainder' WHEN 2 THEN 'Added to savings' "
                "WHEN 3 THEN 'Moved to earned' WHEN 4 THEN 'Expense cover' ELSE 'Goal purchase' END AS movement, "
                "l.note AS note FROM ledger l JOIN pots p ON p.id = l.pot_id ORDER BY l.date, l.id"},
            {"pots.csv",
                "SELECT p.name AS pot, CASE p.kind WHEN 0 THEN 'open' WHEN 1 THEN 'locked' ELSE 'tied' END AS kind, "
                "COALESCE((SELECT SUM(l.amount) FROM ledger l WHERE l.pot_id = p.id), 0) AS balance "
                "FROM pots p WHERE p.pool = 0 ORDER BY p.is_main DESC, p.sort_order, p.id"},
            {"income.csv",
                "SELECT i.date AS date, i.label AS label, i.amount AS amount, p.start_date AS period_start "
                "FROM income i JOIN periods p ON p.id = i.period_id ORDER BY i.date, i.id"},
            {"periods.csv",
                "SELECT start_date, end_date, expected_payday, remainder FROM periods ORDER BY start_date"},
            {"pay_history.csv", "SELECT amount, from_date, to_date FROM pay_history ORDER BY from_date"},
            {"income_sources.csv",
                "SELECT s.name AS name, s.usual_amount AS usual_amount, "
                "CASE s.frequency WHEN 0 THEN 'one-off' WHEN 1 THEN 'with pay' WHEN 2 THEN 'monthly' "
                "WHEN 3 THEN 'every 3 months' ELSE 'yearly' END AS how_often, s.next_expected AS next_expected, "
                "COALESCE(p.name, 'Earned') AS goes_to FROM income_sources s LEFT JOIN pots p ON p.id = s.pot_id "
                "WHERE s.is_deleted = 0 ORDER BY s.id"},
            {"items.csv",
                "SELECT c.name AS category, i.name AS item, i.default_amount AS default_amount, "
                "i.is_active AS active, i.expires_on AS last_day FROM items i JOIN categories c ON c.id = i.category_id "
                "WHERE i.is_deleted = 0 ORDER BY c.sort_order, i.id"},
            {"rules.csv",
                "SELECT name, CASE kind WHEN 0 THEN 'charge' ELSE 'adjust' END AS kind, effective_from, effective_to, "
                "extra, is_active AS active FROM rules WHERE is_deleted = 0 ORDER BY id"},
            {"goals.csv",
                "SELECT name, amount, priority, due_date, CASE funded_from WHEN 0 THEN 'earned' ELSE 'savings' END AS "
                "paid_from, donated, is_estimate, bought_on, paid_amount FROM goals WHERE is_deleted = 0 "
                "ORDER BY bought_on IS NOT NULL, priority, id"},
            {"funds.csv",
                "SELECT f.name AS name, f.target AS target, p.name AS pot, f.target_date AS target_date, "
                "COALESCE((SELECT SUM(l.amount) FROM ledger l WHERE l.pot_id = f.pot_id), 0) AS saved "
                "FROM funds f JOIN pots p ON p.id = f.pot_id WHERE f.is_deleted = 0 ORDER BY f.id"},
            {"log.csv",
                "SELECT created_at, CASE kind WHEN 0 THEN 'Rule' WHEN 1 THEN 'Manual' WHEN 2 THEN 'Edit' "
                "WHEN 3 THEN 'Savings' WHEN 4 THEN 'Skipped' WHEN 5 THEN 'Issue' ELSE 'Pay' END AS kind, message "
                "FROM log ORDER BY id"},
        };
    } // namespace

    Backups::Backups(detail::Database &db, const Settings &settings, fs::path dbFile)
        : db_(db), settings_(settings), dbFile_(std::move(dbFile)) {
    }

    bool Backups::available() const {
        const std::string name = dbFile_.string();
        return !name.empty() && name != ":memory:";
    }

    fs::path Backups::folder() const {
        if (const auto chosen = settings_.backupFolder()) return fs::path(*chosen);
        const fs::path parent = dbFile_.has_parent_path() ? dbFile_.parent_path() : fs::path(".");
        return parent / "backups";
    }

    fs::path Backups::backUp(const Date &today, TimeOfDay now) {
        if (!available()) throw Error("This database has no file, so there is nothing to back up.");
        fs::create_directories(folder());
        const fs::path file = uniquePath(folder(), "pesa-" + stamp(today, now), ".db");
        db_.backupTo(file);
        return file;
    }

    std::optional<fs::path> Backups::autoBackupIfDue(const Date &today) {
        if (!available() || !settings_.autoBackupEnabled()) return std::nullopt;

        fs::create_directories(folder());
        const fs::path file = folder() / (std::string(kAutoPrefix) + today.toString() + ".db");
        if (fs::exists(file)) return std::nullopt;   // today's copy is already there
        db_.backupTo(file);

        // Keep the newest 7 automatic copies. The names start with the date, so name order is date order.
        std::vector<fs::path> autos;
        for (const BackupFile &b: list()) {
            if (b.kind == BackupKind::Automatic) autos.push_back(b.path);
        }
        std::ranges::sort(autos, std::greater<>{});
        for (std::size_t i = kKeepAutomatic; i < autos.size(); ++i) {
            std::error_code ec;   // the no-throw version: a file we cannot delete is not worth stopping for
            fs::remove(autos[i], ec);
        }
        return file;
    }

    std::vector<BackupFile> Backups::list() const {
        std::vector<BackupFile> out;
        std::error_code ec;
        if (!fs::is_directory(folder(), ec)) return out;

        std::vector<std::pair<fs::file_time_type, BackupFile>> found;
        for (const auto &entry: fs::directory_iterator(folder(), ec)) {
            const std::string name = entry.path().filename().string();
            if (!entry.is_regular_file() || entry.path().extension() != ".db" || !name.starts_with("pesa-")) continue;
            BackupFile b;
            b.path = entry.path();
            b.name = name;
            b.bytes = entry.file_size();
            b.kind = kindOf(name);
            found.emplace_back(entry.last_write_time(), std::move(b));
        }
        std::ranges::sort(found, [](const auto &a, const auto &b) {
            return a.first != b.first ? a.first > b.first : a.second.name > b.second.name;
        });
        for (auto &item: found) out.push_back(std::move(item.second));
        return out;
    }

    BackupRestore Backups::restore(const fs::path &file, const Date &today, TimeOfDay now) {
        if (!available()) throw Error("This database has no file, so it cannot be restored.");

        // Check the backup BEFORE touching anything.
        const int version = inspectBackup(file);
        if (version > detail::latestSchemaVersion()) {
            throw Error("That backup was made by a newer Pesa (data version " + std::to_string(version) +
                        "). Please update Pesa first.");
        }

        // Save the current data, so this can be undone.
        fs::create_directories(folder());
        BackupRestore result;
        result.safetyCopy = uniquePath(folder(), std::string(kBeforeRestorePrefix) + stamp(today, now), ".db");
        db_.backupTo(result.safetyCopy);

        db_.restoreFrom(file);
        detail::migrate(db_);   // an older backup is upgraded step by step

        result.name = file.filename().string();
        result.backupVersion = version;
        result.currentVersion = detail::currentSchemaVersion(db_);
        detail::writeLog(db_, LogKind::Edit, "Restored from backup " + result.name);
        return result;
    }

    ExportResult Backups::exportCsv(const Date &today, TimeOfDay now) {
        if (!available()) throw Error("This database has no file, so there is nowhere to put an export.");

        ExportResult result;
        fs::create_directories(folder());
        result.folder = uniquePath(folder(), "pesa-export-" + stamp(today, now), "");
        fs::create_directories(result.folder);

        for (const CsvTable &table: kTables) {
            std::ofstream out(result.folder / table.file, std::ios::binary);
            if (!out) throw Error(std::string("Could not write ") + table.file + ".");

            auto st = db_.prepare(table.sql);
            const int columns = st.columnCount();
            for (int c = 0; c < columns; ++c) out << (c ? "," : "") << csvField(st.columnName(c));
            out << "\r\n";
            while (st.step()) {
                for (int c = 0; c < columns; ++c) out << (c ? "," : "") << csvField(st.isNull(c) ? "" : st.text(c));
                out << "\r\n";
            }
            result.files.emplace_back(table.file);
        }
        return result;
    }
} // namespace pesa