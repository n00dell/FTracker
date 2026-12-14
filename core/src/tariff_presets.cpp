//
// Created by lee on 12/14/26.
//
// FTracker/core/src/tariff_presets.cpp
#include <pesa/tariff_presets.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>

namespace pesa {
    namespace {
        std::string trim(std::string_view s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return std::string(s);
        }

        std::vector<std::string> splitCommas(const std::string &line) {
            std::vector<std::string> out;
            std::size_t start = 0;
            while (true) {
                const auto comma = line.find(',', start);
                out.push_back(trim(std::string_view(line).substr(start, comma == std::string::npos ? std::string::npos : comma - start)));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            return out;
        }

        // A whole number, nothing else ("1500", not "1,500" or "15 00").
        std::optional<Money> whole(const std::string &text) {
            if (text.empty()) return std::nullopt;
            Money value = 0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || end != text.data() + text.size() || value < 0) return std::nullopt;
            return value;
        }

        bool skippable(const std::string &line) { return line.empty() || line.front() == '#'; }

        // "min,max,fee" fields -> a band. `where` names the line for the error message.
        FeeTier readBand(const std::string &from, const std::string &to, const std::string &fee, const std::string &where) {
            const auto f = whole(from);
            const auto c = whole(fee);
            if (!f) throw Error(where + ": min_amount must be a whole number, got '" + from + "'.");
            if (!c) throw Error(where + ": fee must be a whole number, got '" + fee + "'.");
            FeeTier tier{.from = *f, .to = std::nullopt, .fee = *c};
            if (!to.empty()) {
                const auto t = whole(to);
                if (!t) throw Error(where + ": max_amount must be a whole number or empty, got '" + to + "'.");
                tier.to = *t;
            }
            return tier;
        }

        std::vector<std::string> linesOf(std::string_view text) {
            std::vector<std::string> out;
            std::istringstream in{std::string(text)};
            std::string line;
            while (std::getline(in, line)) out.push_back(trim(line));
            return out;
        }

        std::vector<FeeTier> bandsOf(const FeeSchedule &fee) {
            if (fee.kind() == FeeKind::Tiered) return fee.tiers();
            if (fee.kind() == FeeKind::Flat) return {FeeTier{.from = 0, .to = std::nullopt, .fee = fee.flatFee()}};
            if (fee.kind() == FeeKind::None) return {FeeTier{.from = 0, .to = std::nullopt, .fee = 0}};
            throw Error("A percentage fee cannot be written as bands.");
        }
    } // namespace

    std::string normalizePresetName(std::string_view name) {
        std::string out;
        for (const char c: name) {
            if (std::isalnum(static_cast<unsigned char>(c))) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
    }

    // ---------------- CSV for one tariff ----------------

    std::string tariffCsvTemplate() {
        return "# One row per band. Leave max_amount empty for \"and up\". Bands must follow each other with no gaps.\n"
               "# The fees below are placeholders (0): replace them with the real tariff, then import this file.\n"
               "min_amount,max_amount,fee\n"
               "0,100,0\n"
               "101,500,0\n"
               "501,,0\n";
    }

    std::string tariffToCsv(const FeeSchedule &fee) {
        std::string out = "min_amount,max_amount,fee\n";
        for (const FeeTier &t: bandsOf(fee)) {
            out += std::to_string(t.from) + "," + (t.to ? std::to_string(*t.to) : std::string()) + "," +
                   std::to_string(t.fee) + "\n";
        }
        return out;
    }

    FeeSchedule parseTariffCsv(std::string_view text) {
        std::vector<FeeTier> tiers;
        bool sawHeader = false;
        int number = 0;
        for (const std::string &line: linesOf(text)) {
            ++number;
            if (skippable(line)) continue;
            const auto fields = splitCommas(line);
            const std::string where = "Line " + std::to_string(number);
            if (!sawHeader && tiers.empty() && !fields.empty() && normalizePresetName(fields[0]) == "minamount") {
                sawHeader = true;
                continue;
            }
            if (fields.size() != 3) throw Error(where + ": expected min_amount,max_amount,fee.");
            tiers.push_back(readBand(fields[0], fields[1], fields[2], where));
        }
        if (tiers.empty()) throw Error("The file has no bands. Expected rows like 0,100,0.");
        return FeeSchedule::tiered(std::move(tiers));
    }

    // ---------------- the presets file ----------------

    std::vector<TariffPreset> TariffPresets::builtIn() {
        return {TariffPreset{"M-Pesa", "Mobile Money", FeeSchedule::mpesaSendMoney()}};
    }

    std::string TariffPresets::fileText(const std::vector<TariffPreset> &presets) {
        std::string out =
            "# Pesa tariff presets. One row per band:  preset,type,min_amount,max_amount,fee\n"
            "# Leave max_amount empty for \"and up\". Bands of one preset must follow each other with no gaps.\n"
            "# Edit this file by hand, or run:  wallet preset edit <name>\n"
            "# To add your own, copy the rows of an existing preset and change the name. For example:\n"
            "#   MyBank,Bank,0,1000,0\n"
            "#   MyBank,Bank,1001,,25\n"
            "# Safaricom changes the M-Pesa tariff now and then: check the rows below against safaricom.co.ke.\n";
        for (const TariffPreset &p: presets) {
            for (const FeeTier &t: bandsOf(p.fee)) {
                out += p.name + "," + p.type + "," + std::to_string(t.from) + "," +
                       (t.to ? std::to_string(*t.to) : std::string()) + "," + std::to_string(t.fee) + "\n";
            }
        }
        return out;
    }

    TariffPresets::TariffPresets(std::filesystem::path file) : file_(std::move(file)) {
        if (file_.empty()) memory_ = builtIn();
    }

    std::vector<TariffPreset> TariffPresets::read() const {
        if (file_.empty()) return memory_;

        std::error_code ec;
        if (!std::filesystem::exists(file_, ec)) {
            auto defaults = builtIn();
            try { write(defaults); } catch (const Error &) {} // no folder to write in: just use the built-in ones
            return defaults;
        }
        std::ifstream in(file_);
        if (!in) throw Error("Could not read " + file_.string() + ".");
        std::stringstream all;
        all << in.rdbuf();

        struct Group { TariffPreset preset; std::vector<FeeTier> tiers; int firstLine = 0; };
        std::vector<Group> groups;
        int number = 0;
        bool sawHeader = false;
        for (const std::string &line: linesOf(all.str())) {
            ++number;
            if (skippable(line)) continue;
            const auto fields = splitCommas(line);
            const std::string where = file_.filename().string() + " line " + std::to_string(number);
            if (!sawHeader && !fields.empty() && normalizePresetName(fields[0]) == "preset") {
                sawHeader = true;
                continue;
            }
            if (fields.size() != 5) throw Error(where + ": expected preset,type,min_amount,max_amount,fee.");
            if (fields[0].empty()) throw Error(where + ": the preset needs a name.");
            const std::string key = normalizePresetName(fields[0]);
            auto it = std::ranges::find_if(groups, [&](const Group &g) { return normalizePresetName(g.preset.name) == key; });
            if (it == groups.end()) {
                groups.push_back(Group{TariffPreset{fields[0], fields[1], {}}, {}, number});
                it = groups.end() - 1;
            }
            it->tiers.push_back(readBand(fields[2], fields[3], fields[4], where));
        }

        std::vector<TariffPreset> out;
        for (Group &g: groups) {
            try {
                g.preset.fee = FeeSchedule::tiered(std::move(g.tiers));
            } catch (const Error &e) {
                throw Error(file_.filename().string() + ", preset '" + g.preset.name + "' (from line " +
                            std::to_string(g.firstLine) + "): " + e.what());
            }
            out.push_back(std::move(g.preset));
        }
        return out;
    }

    void TariffPresets::write(const std::vector<TariffPreset> &presets) const {
        if (file_.empty()) return;
        if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path());
        std::ofstream out(file_, std::ios::trunc);
        if (!out) throw Error("Could not write " + file_.string() + ".");
        out << fileText(presets);
    }

    std::vector<TariffPreset> TariffPresets::list() const { return read(); }

    std::optional<TariffPreset> TariffPresets::find(std::string_view name) const {
        const std::string key = normalizePresetName(name);
        for (TariffPreset &p: read()) {
            if (normalizePresetName(p.name) == key) return std::move(p);
        }
        return std::nullopt;
    }

    void TariffPresets::set(const TariffPreset &preset) {
        if (normalizePresetName(preset.name).empty()) throw Error("A preset needs a name.");
        if (preset.name.find(',') != std::string::npos || preset.type.find(',') != std::string::npos) {
            throw Error("A preset name or type cannot contain a comma.");
        }
        auto all = read();
        const std::string key = normalizePresetName(preset.name);
        const auto it = std::ranges::find_if(all, [&](const TariffPreset &p) { return normalizePresetName(p.name) == key; });
        if (it != all.end()) *it = preset;
        else all.push_back(preset);
        if (file_.empty()) memory_ = std::move(all);
        else write(all);
    }

    bool TariffPresets::remove(std::string_view name) {
        auto all = read();
        const std::string key = normalizePresetName(name);
        const auto it = std::ranges::remove_if(all, [&](const TariffPreset &p) { return normalizePresetName(p.name) == key; });
        if (it.begin() == all.end()) return false;
        all.erase(it.begin(), all.end());
        if (file_.empty()) memory_ = std::move(all);
        else write(all);
        return true;
    }
} // namespace pesa