// FTracker/cli/include/cli/tariff_editor.h
// An inline editor for a tariff's bands: a small grid you move around with the arrow keys.
#pragma once

#include <cli/console.h>

#include <pesa/pesa.h>

#include <optional>
#include <string>
#include <vector>

namespace cli {
    // The editor itself: it takes key presses and holds the grid. It never touches the terminal, so tests can
    // drive it with a list of keys. (editTariff below connects it to a real terminal.)
    class TariffGrid {
    public:
        enum class Result { Continue, Saved, Cancelled };

        struct Row {
            std::string from;
            std::string to; // empty = "and up"
            std::string fee;
        };

        TariffGrid(std::string title, const std::vector<pesa::FeeTier> &tiers);

        Result press(const KeyPress &key);

        // The picture of the grid, one line per row. `color` highlights the selected cell.
        [[nodiscard]] std::string render(bool color) const;

        // The bands in the grid, checked the same way every tariff is. On a mistake: empty, with `error` set.
        [[nodiscard]] std::optional<std::vector<pesa::FeeTier> > bands(std::string &error) const;

        [[nodiscard]] const std::vector<Row> &rows() const { return rows_; }
        [[nodiscard]] std::size_t row() const { return row_; }
        [[nodiscard]] std::size_t column() const { return col_; }
        [[nodiscard]] bool editing() const { return editing_; }
        [[nodiscard]] const std::string &message() const { return message_; }

    private:
        std::string &cell(std::size_t r, std::size_t c);
        void beginEdit(const std::string &start);
        bool commitEdit(); // false (with a message) when what was typed is not a number
        Result pressEditing(const KeyPress &key);
        void move(int dRow, int dCol);

        std::string title_;
        std::vector<Row> rows_;
        std::size_t row_ = 0;
        std::size_t col_ = 0;
        bool editing_ = false;
        std::string buffer_;
        bool modified_ = false;
        bool quitArmed_ = false;
        std::string message_;
    };

    // Opens the editor on `start` and returns the bands when the person saves (s), or nothing if they cancel (q).
    // Needs single keys: a real terminal on Linux/macOS (or scripted input). Otherwise it throws a friendly Error.
    std::optional<std::vector<pesa::FeeTier> > editTariff(Console &io, const std::string &title,
                                                         const std::vector<pesa::FeeTier> &start);

    // Bands to begin from when a tariff is not tiered yet: a flat fee becomes one open band, anything else
    // starts as a single free band the person can build on.
    std::vector<pesa::FeeTier> startingBands(const pesa::FeeSchedule &fee);
} // namespace cli