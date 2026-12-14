// FTracker/core/include/pesa/tariff_presets.h
// Named tariff schedules ("M-Pesa", "Equity" ...) kept in a plain CSV file you can edit by hand, plus the
// CSV reading and writing that wallet tariffs and transfer links use.
#pragma once

#include <pesa/wallets.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {
    struct TariffPreset {
        std::string name; // "M-Pesa"
        std::string type; // "Mobile Money": a hint for which kind of wallet it suits (free text, may be empty)
        FeeSchedule fee;
    };

    // "M-Pesa", "m pesa" and "mpesa" are the same preset.
    [[nodiscard]] std::string normalizePresetName(std::string_view name);

    // One file, one row per band:   preset,type,min_amount,max_amount,fee
    // An empty max_amount means "and up". Lines starting with # are comments. The file is read fresh on every
    // call, so edits made by hand (or by another Pesa window) are picked up straight away.
    //
    // With no file (tests, or an in-memory database) the presets live in memory and start with the built-in ones.
    class TariffPresets {
    public:
        explicit TariffPresets(std::filesystem::path file = {});

        [[nodiscard]] const std::filesystem::path &file() const { return file_; }

        // The presets in file order. A missing file is created first, holding the built-in presets.
        // A mistake in the file throws an Error that names the line.
        [[nodiscard]] std::vector<TariffPreset> list() const;
        [[nodiscard]] std::optional<TariffPreset> find(std::string_view name) const;

        void set(const TariffPreset &preset); // adds it, or replaces the one with the same name
        bool remove(std::string_view name); // false when there was no such preset

        // What a new file contains: the built-in presets, with a few comment lines on how to edit it.
        [[nodiscard]] static std::vector<TariffPreset> builtIn();
        [[nodiscard]] static std::string fileText(const std::vector<TariffPreset> &presets);

    private:
        [[nodiscard]] std::vector<TariffPreset> read() const;
        void write(const std::vector<TariffPreset> &presets) const;

        std::filesystem::path file_;
        std::vector<TariffPreset> memory_; // used when there is no file
    };

    // ---- CSV for one tariff:  min_amount,max_amount,fee ----

    // A file to fill in: the header and a few placeholder rows (fees of 0 to be replaced).
    [[nodiscard]] std::string tariffCsvTemplate();
    // The bands of a tariff as CSV. A flat fee is one open band; a percentage cannot be written as bands (Error).
    [[nodiscard]] std::string tariffToCsv(const FeeSchedule &fee);
    // Reads that CSV back. The header and # comments are optional. Throws an Error that names the line.
    [[nodiscard]] FeeSchedule parseTariffCsv(std::string_view text);
} // namespace pesa