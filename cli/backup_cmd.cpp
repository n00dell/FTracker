//
// Created by lee on 12/3/26.
//
// FTracker/cli/backup_cmd.cpp
// Backups: a copy now, the list, restoring one, and CSV export.
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>

#include <filesystem>

namespace cli {
    int runBackup(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &backups = ctx.app.backups();

        Args rest = args;
        const bool yes = takeFlag(rest, "--yes");
        const std::string sub = rest.size() >= 2
                                    ? rest[1]
                                    : chooseSubcommand(io, "Backups", {
                                                           {"Back up now", "now"}, {"List backups", "list"},
                                                           {"Restore from a backup", "restore"},
                                                           {"Export to CSV (for a spreadsheet)", "export"}
                                                       });
        ArgReader reader(rest, 2);
        const pesa::Date today = pesa::Date::today();

        if (sub == "now") {
            const auto file = backups.backUp(today, pesa::TimeOfDay::now());
            io.out() << "Backed up to " << file.string() << "\n";
            return 0;
        }
        if (sub == "list") {
            io.out() << "Backups in " << backups.folder().string() << ":\n";
            printBackups(io, backups.list());
            return 0;
        }
        if (sub == "restore") {
            const auto files = backups.list();
            std::filesystem::path chosen;
            if (const auto text = reader.rest()) {
                // A number from 'backup list', or a path to any backup file.
                const auto number = parseInt(*text);
                if (number && *number >= 1 && *number <= static_cast<std::int64_t>(files.size())) {
                    chosen = files[static_cast<std::size_t>(*number - 1)].path;
                } else {
                    chosen = *text;
                }
            } else {
                if (files.empty()) throw pesa::Error("There are no backups to choose from. Try: backup now");
                std::vector<std::string> names;
                for (const auto &f: files) names.push_back(f.name);
                chosen = files[io.askChoice("Restore which backup", names)].path;
            }

            io.out() << "Restoring " << chosen.filename().string() << " replaces EVERYTHING in Pesa with what is in it.\n"
                     << "Pesa saves a copy of your current data first, so you can go back.\n";
            if (!yes && !io.askYesNo("Go ahead?", false)) {
                io.out() << "Nothing was changed.\n";
                return 0;
            }
            const auto done = backups.restore(chosen, today, pesa::TimeOfDay::now());
            io.out() << "Restored " << done.name << ".\n";
            if (done.backupVersion < done.currentVersion) {
                io.out() << "It was made by an older Pesa (data version " << done.backupVersion
                         << ") and has been upgraded to version " << done.currentVersion << ".\n";
            }
            io.out() << "To undo this: 'backup restore " << done.safetyCopy.string() << "'.\n";
            return 0;
        }
        if (sub == "export") {
            const auto done = backups.exportCsv(today, pesa::TimeOfDay::now());
            io.out() << "Exported " << done.files.size() << " files to " << done.folder.string() << "\n"
                     << "CSV files are not locked. Keep them somewhere private, and use them for reading in a\n"
                        "spreadsheet. They are not a backup: to restore, use a file from 'backup list'.\n";
            return 0;
        }
        printUsage(io);
        return 2;
    }
} // namespace cli
