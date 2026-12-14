//
// Created by lee on 12/14/26.
//
// FTracker/cli/tariff_editor.cpp
#include <cli/tariff_editor.h>

#include <cli/text.h>

#include <algorithm>
#include <cctype>

namespace cli {
    namespace {
        constexpr std::size_t kWidth = 9; // characters per cell
        constexpr std::size_t kMaxDigits = 12;

        std::optional<pesa::Money> number(const std::string &text) {
            if (text.empty() || text.size() > kMaxDigits) return std::nullopt;
            pesa::Money value = 0;
            for (const char c: text) {
                if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
                value = value * 10 + (c - '0');
            }
            return value;
        }

        std::string padLeft(const std::string &text, std::size_t width) {
            return text.size() >= width ? text : std::string(width - text.size(), ' ') + text;
        }
    } // namespace

    std::vector<pesa::FeeTier> startingBands(const pesa::FeeSchedule &fee) {
        if (fee.kind() == pesa::FeeKind::Tiered) return fee.tiers();
        if (fee.kind() == pesa::FeeKind::Flat) return {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = fee.flatFee()}};
        return {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}};
    }

    TariffGrid::TariffGrid(std::string title, const std::vector<pesa::FeeTier> &tiers) : title_(std::move(title)) {
        for (const pesa::FeeTier &t: tiers) {
            rows_.push_back(Row{std::to_string(t.from), t.to ? std::to_string(*t.to) : std::string(), std::to_string(t.fee)});
        }
    }

    std::string &TariffGrid::cell(std::size_t r, std::size_t c) {
        Row &row = rows_[r];
        return c == 0 ? row.from : c == 1 ? row.to : row.fee;
    }

    void TariffGrid::beginEdit(const std::string &start) {
        if (rows_.empty()) return;
        editing_ = true;
        buffer_ = start;
    }

    void TariffGrid::move(int dRow, int dCol) {
        if (rows_.empty()) return;
        if (dRow < 0 && row_ > 0) --row_;
        if (dRow > 0 && row_ + 1 < rows_.size()) ++row_;
        if (dCol < 0 && col_ > 0) --col_;
        if (dCol > 0 && col_ < 2) ++col_;
    }

    bool TariffGrid::commitEdit() {
        const std::string typed = buffer_;
        if (col_ == 1 && typed.empty()) {
            // "to" may be empty: the band goes on for ever
        } else if (!number(typed)) {
            message_ = col_ == 0 ? "From must be a whole number." : col_ == 1 ? "To must be a whole number, or empty for 'and up'."
                                                                              : "Fee must be a whole number.";
            return false;
        }
        if (cell(row_, col_) != typed) modified_ = true;
        cell(row_, col_) = typed;
        editing_ = false;

        // Keep the bands joined up: the band after this one starts right after it ends, and the band before ends
        // right before this one starts.
        if (col_ == 1 && !typed.empty() && row_ + 1 < rows_.size()) {
            rows_[row_ + 1].from = std::to_string(*number(typed) + 1);
            message_ = "The next band now starts at " + rows_[row_ + 1].from + ".";
        }
        if (col_ == 0 && row_ > 0 && !rows_[row_ - 1].to.empty() && *number(typed) >= 1) {
            rows_[row_ - 1].to = std::to_string(*number(typed) - 1);
            message_ = "The band above now ends at " + rows_[row_ - 1].to + ".";
        }
        return true;
    }

    TariffGrid::Result TariffGrid::pressEditing(const KeyPress &key) {
        switch (key.key) {
            case Key::Char:
                if (std::isdigit(static_cast<unsigned char>(key.ch)) && buffer_.size() < kMaxDigits) buffer_ += key.ch;
                break; // anything else (letters, commas) is ignored while typing a number
            case Key::Backspace:
                if (!buffer_.empty()) buffer_.pop_back();
                break;
            case Key::Enter:
                commitEdit();
                break;
            case Key::Tab:
                if (commitEdit()) move(0, 1);
                break;
            case Key::Up: if (commitEdit()) move(-1, 0); break;
            case Key::Down: if (commitEdit()) move(1, 0); break;
            case Key::Left: if (commitEdit()) move(0, -1); break;
            case Key::Right: if (commitEdit()) move(0, 1); break;
            case Key::Escape:
            case Key::Interrupt:
                editing_ = false;
                message_ = "Edit cancelled.";
                break;
            case Key::Delete: break;
        }
        return Result::Continue;
    }

    TariffGrid::Result TariffGrid::press(const KeyPress &key) {
        const bool wasArmed = quitArmed_;
        quitArmed_ = false;
        message_.clear();
        if (editing_) return pressEditing(key);

        switch (key.key) {
            case Key::Up: move(-1, 0); break;
            case Key::Down: move(1, 0); break;
            case Key::Left: move(0, -1); break;
            case Key::Right: move(0, 1); break;
            case Key::Tab:
                if (col_ < 2) move(0, 1);
                else if (row_ + 1 < rows_.size()) { col_ = 0; ++row_; }
                break;
            case Key::Enter: beginEdit(rows_.empty() ? "" : cell(row_, col_)); break;
            case Key::Delete: // fall through: Delete removes the band, like 'd'
            case Key::Backspace:
                if (!rows_.empty()) {
                    rows_.erase(rows_.begin() + static_cast<std::ptrdiff_t>(row_));
                    if (row_ >= rows_.size() && row_ > 0) --row_;
                    modified_ = true;
                    message_ = "Band removed.";
                }
                break;
            case Key::Interrupt: return Result::Cancelled;
            case Key::Escape: break;
            case Key::Char: {
                const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(key.ch)));
                if (std::isdigit(static_cast<unsigned char>(c)) && !rows_.empty()) {
                    beginEdit(std::string(1, c)); // typing a digit starts the cell afresh
                } else if (c == 'e') {
                    beginEdit(rows_.empty() ? "" : cell(row_, col_));
                } else if (c == 'a') {
                    Row fresh{"", "", "0"};
                    if (!rows_.empty() && !rows_[row_].to.empty()) fresh.from = std::to_string(*number(rows_[row_].to) + 1);
                    else if (rows_.empty()) fresh.from = "0";
                    const std::size_t at = rows_.empty() ? 0 : row_ + 1;
                    rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(at), fresh);
                    row_ = at;
                    col_ = fresh.from.empty() ? 0 : 1;
                    modified_ = true;
                    message_ = "New band added: fill it in.";
                } else if (c == 'd') {
                    if (!rows_.empty()) {
                        rows_.erase(rows_.begin() + static_cast<std::ptrdiff_t>(row_));
                        if (row_ >= rows_.size() && row_ > 0) --row_;
                        modified_ = true;
                        message_ = "Band removed.";
                    }
                } else if (c == 's') {
                    std::string error;
                    if (bands(error)) return Result::Saved;
                    message_ = error;
                } else if (c == 'q') {
                    if (!modified_ || wasArmed) return Result::Cancelled;
                    quitArmed_ = true;
                    message_ = "Unsaved changes. Press q again to discard them, or s to save.";
                }
                break;
            }
        }
        return Result::Continue;
    }

    std::optional<std::vector<pesa::FeeTier> > TariffGrid::bands(std::string &error) const {
        std::vector<pesa::FeeTier> out;
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto from = number(rows_[i].from);
            const auto fee = number(rows_[i].fee);
            if (!from || !fee) {
                error = "Band " + std::to_string(i + 1) + " is not finished: it needs a From and a Fee.";
                return std::nullopt;
            }
            pesa::FeeTier tier{.from = *from, .to = std::nullopt, .fee = *fee};
            if (!rows_[i].to.empty()) tier.to = number(rows_[i].to);
            out.push_back(tier);
        }
        try {
            (void) pesa::FeeSchedule::tiered(out); // the same checks every tariff gets: no gaps, no overlaps ...
        } catch (const pesa::Error &e) {
            error = e.what();
            return std::nullopt;
        }
        return out;
    }

    std::string TariffGrid::render(bool color) const {
        const auto show = [&](std::size_t r, std::size_t c) {
            const bool here = r == row_ && c == col_;
            std::string text;
            if (here && editing_) text = buffer_ + "_";
            else text = c == 1 && rows_[r].to.empty() ? "and up" : (c == 0 ? rows_[r].from : c == 1 ? rows_[r].to : rows_[r].fee);
            std::string padded = padLeft(text, kWidth);
            if (!here) return " " + padded + " ";
            if (color) return "\x1b[7m[" + padded + "]\x1b[0m";
            return "[" + padded + "]";
        };

        std::string out = "  " + title_ + "\n";
        out += "  Arrows move  |  Enter or a digit edits a cell  |  a add band  d delete band  |  s save  q cancel\n\n";
        out += "     " + padLeft("From", kWidth + 2) + padLeft("To", kWidth + 2) + padLeft("Fee", kWidth + 2) + "\n";
        if (rows_.empty()) out += "  (no bands: press a to add one)\n";
        for (std::size_t r = 0; r < rows_.size(); ++r) {
            out += "  " + padLeft(std::to_string(r + 1), 2) + " " + show(r, 0) + show(r, 1) + show(r, 2) + "\n";
        }
        out += "  " + message_ + "\n";
        return out;
    }

    std::optional<std::vector<pesa::FeeTier> > editTariff(Console &io, const std::string &title,
                                                         const std::vector<pesa::FeeTier> &start) {
        if (!io.canEditInline()) {
            throw pesa::Error("The inline editor needs a terminal on Linux or macOS. Use a CSV file instead: "
                              "'wallet tariff export' / 'wallet tariff set --csv <file>'.");
        }
        TariffGrid grid(title, start);
        Console::RawInput raw(io); // keys arrive one by one until this goes out of scope

        std::size_t lastLines = 0; // lines of the previous picture, so a real terminal can draw over it
        const auto draw = [&] {
            if (io.isTerminal() && lastLines > 0) io.out() << "\x1b[" << lastLines << "A\r\x1b[J";
            const std::string picture = grid.render(io.color());
            io.out() << picture << std::flush;
            lastLines = static_cast<std::size_t>(std::ranges::count(picture, '\n'));
        };

        while (true) {
            draw();
            const auto key = io.readKey();
            if (!key) return std::nullopt; // the input ended
            const auto result = grid.press(*key);
            if (result == TariffGrid::Result::Cancelled) return std::nullopt;
            if (result == TariffGrid::Result::Saved) {
                std::string ignored;
                return grid.bands(ignored);
            }
        }
    }
} // namespace cli