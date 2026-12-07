//
// Created by lee on 12/3/26.
//

// FTracker/core/include/pesa/backups.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/settings.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pesa {
    enum class BackupKind { Manual, Automatic, BeforeRestore };

    struct BackupFile {
        std::filesystem::path path;
        std::string name;
        std::uintmax_t bytes = 0;
        BackupKind kind = BackupKind::Manual;
    };

    struct BackupRestore {
        std::string name;                      // the backup that was restored
        int backupVersion = 0;                 // its data version
        int currentVersion = 0;                // the data version now (older backups are upgraded)
        std::filesystem::path safetyCopy;      // your data as it was just before, so the restore can be undone
    };

    struct ExportResult {
        std::filesystem::path folder;
        std::vector<std::string> files;
    };

    // Created and owned by Pesa. Use it through app.backups().
    //
    // A backup is a complete copy of the database file, made while the app is open. Automatic copies
    // are made once a day (the first time Pesa opens), and only the newest 7 are kept. CSV exports are
    // for reading in a spreadsheet: they are NOT locked, and they are not a way to restore.
    class Backups {
    public:
        Backups(detail::Database &db, const Settings &settings, std::filesystem::path dbFile);

        // False for an in-memory database (tests): there is no file to copy.
        [[nodiscard]] bool available() const;

        // The folder backups go in: the one you chose in settings, else "backups" next to the database.
        [[nodiscard]] std::filesystem::path folder() const;

        // Makes a copy now. Returns the file.
        std::filesystem::path backUp(const Date &today, TimeOfDay now);

        // Once a day, on launch. Returns the file when it made one, nothing when it was not needed
        // (already made today, switched off, or no database file). Prunes to the newest 7.
        std::optional<std::filesystem::path> autoBackupIfDue(const Date &today);

        [[nodiscard]] std::vector<BackupFile> list() const;   // newest first

        // Replaces everything with a backup. Refuses a damaged file, one that is not Pesa's, or one made
        // by a NEWER Pesa. Saves a copy of your current data first. Upgrades an older backup.
        BackupRestore restore(const std::filesystem::path &file, const Date &today, TimeOfDay now);

        // Writes the tables as CSV files into a new folder inside the backup folder.
        ExportResult exportCsv(const Date &today, TimeOfDay now);

    private:
        detail::Database &db_;
        const Settings &settings_;
        std::filesystem::path dbFile_;
    };
} // namespace pesa
