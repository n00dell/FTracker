// FTracker/cli/display.cpp
#include <cli/display.h>
#include <iomanip>
#include <cli/text.h>
#include <algorithm>
#include <array>
#include <ostream>

namespace cli {
    namespace {
        std::string paint(const std::string &text, Style style, bool color) {
            if (!color || style == Style::Normal || text.empty()) return text;
            const char *code = "";
            switch (style) {
                case Style::Bold: code = "\x1b[1m";
                    break;
                case Style::Dim: code = "\x1b[2m";
                    break;
                case Style::Yellow: code = "\x1b[33m";
                    break;
                case Style::Blue: code = "\x1b[34m";
                    break;
                case Style::Green: code = "\x1b[32m";
                    break;
                case Style::Cyan: code = "\x1b[36m";
                    break;
                case Style::Magenta: code = "\x1b[35m";
                    break;
                case Style::Red: code = "\x1b[31m";
                    break;
                case Style::Normal: break;
            }
            return code + text + "\x1b[0m";
        }

        // Words that stand next to a name when it is not in normal use.
        std::string statusWord(bool isActive, bool isDeleted, bool isSystem = false) {
            if (isDeleted) return "deleted";
            if (!isActive) return "paused";
            if (isSystem) return "built in";
            return "";
        }

        // Only names that are switched off look faded; "built in" is normal.
        Style statusStyle(bool isActive, bool isDeleted) {
            return (isActive && !isDeleted) ? Style::Normal : Style::Dim;
        }
        const pesa::BudgetStatus *findBudget(const std::vector<pesa::BudgetStatus> &budgets, pesa::CategoryId id) {
            const auto it = std::ranges::find(budgets, id, [](const pesa::BudgetStatus &b) { return b.category.id; });
            return it == budgets.end() ? nullptr : &*it;
        }

        // The words carry the meaning; the colour only helps.
        Style budgetStyle(pesa::BudgetState state) {
            switch (state) {
                case pesa::BudgetState::Exceeded: return Style::Red;
                case pesa::BudgetState::Approaching: return Style::Yellow;
                case pesa::BudgetState::OnTrack: return Style::Normal;
            }
            return Style::Normal;
        }
    } // namespace
    namespace {
        std::string withExpiry(std::string status, const std::optional<pesa::Date> &lastDay) {
            if (!lastDay) return status;
            return status + (status.empty() ? "" : ", ") + "until " + lastDay->toString();
        }

        Style logStyle(pesa::LogKind kind) {
            switch (kind) {
                case pesa::LogKind::Rule: return Style::Cyan;
                case pesa::LogKind::Manual: return Style::Blue;
                case pesa::LogKind::Edit: return Style::Yellow;
                case pesa::LogKind::Savings: return Style::Magenta;
                case pesa::LogKind::Skip: return Style::Dim;
                case pesa::LogKind::Issue: return Style::Red;
                case pesa::LogKind::Pay: return Style::Green;
            }
            return Style::Normal;
        }
    } // namespace

    void printLog(Console &io, const std::vector<pesa::LogEvent> &events, const pesa::Date &today) {
        if (events.empty()) {
            io.out() << "  No events match.\n";
            return;
        }

        Table table({{"Time"}, {"Type"}, {"What happened", Table::Align::Left, 100}});
        pesa::Date shown; // the day whose heading was printed last
        bool any = false;
        for (const pesa::LogEvent &e: events) {
            if (!any || e.date != shown) {
                shown = e.date;
                any = true;
                const std::string label = e.date == today
                                              ? "Today, "
                                              : e.date == today.previousDay()
                                                    ? "Yesterday, "
                                                    : "";
                table.addSection(label + weekdayName(e.date.weekday()) + " " + e.date.toString());
            }
            table.addRow({e.time, pesa::logKindName(e.kind), e.message}, logStyle(e.kind));
        }
        table.print(io);
    }

    std::string budgetStateName(pesa::BudgetState state) {
        switch (state) {
            case pesa::BudgetState::Exceeded: return "Exceeded budget";
            case pesa::BudgetState::Approaching: return "Approaching max budget";
            case pesa::BudgetState::OnTrack: return "On track";
        }
        return "";
    }

    std::string budgetDetail(const pesa::BudgetStatus &s) {
        if (s.state == pesa::BudgetState::Exceeded) return "+" + formatMoney(s.over()) + " over";
        return formatMoney(s.left()) + " left";
    }

    void printBudgetSummary(std::ostream &out, const std::vector<pesa::BudgetStatus> &budgets) {
        std::string line;
        for (const pesa::BudgetStatus &b: budgets) {
            if (!b.category.isActive || b.state == pesa::BudgetState::OnTrack) continue;
            line += (line.empty() ? "" : ", ") + b.category.name + " (" + budgetStateName(b.state) + ", " +
                    budgetDetail(b) + ")";
        }
        if (!line.empty()) out << "  Budgets: " << line << "\n";
    }

    void printCategories(Console &io, const std::vector<pesa::Category> &categories,
                         const std::vector<pesa::BudgetStatus> &budgets) {
        if (categories.empty()) {
            io.out() << "  No categories.\n";
            return;
        }
        const bool anyBudget = std::ranges::any_of(categories, [&](const pesa::Category &c) {
            return findBudget(budgets, c.id) != nullptr;
        });

        std::vector<Table::Column> columns{{"ID", Table::Align::Right}, {"Category"}, {"Status"}};
        if (anyBudget) {
            columns.push_back({"Spent / Budget", Table::Align::Right});
            columns.push_back({"Warns at", Table::Align::Right});
            columns.push_back({"Budget status", Table::Align::Left, 48});
        }
        Table table(std::move(columns));

        for (const pesa::Category &c: categories) {
            std::vector<std::string> cells{
                std::to_string(c.id), c.name, withExpiry(statusWord(c.isActive, c.isDeleted, c.isSystem), c.expiresOn)
            };
            Style style = statusStyle(c.isActive, c.isDeleted);
            if (anyBudget) {
                if (const pesa::BudgetStatus *b = findBudget(budgets, c.id)) {
                    cells.push_back(formatMoney(b->spent) + " / " + formatMoney(b->budget));
                    cells.push_back(std::to_string(b->approachingPercent) + "%");
                    cells.push_back(budgetStateName(b->state) + " (" + budgetDetail(*b) + ")");
                    if (style == Style::Normal) style = budgetStyle(b->state);   // a paused category stays dim
                } else {
                    cells.insert(cells.end(), 3, std::string());                  // unbudgeted: nothing to say
                }
            }
            table.addRow(std::move(cells), style);
        }
        table.print(io);
    }

    void printItems(Console &io, const std::vector<pesa::Item> &items) {
        if (items.empty()) {
            io.out() << "  No items.\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Category"}, {"Item"},
            {"Amount", Table::Align::Right}, {"Status"}
        });
        for (const pesa::Item &i: items) {
            table.addRow({
                             std::to_string(i.id), i.categoryName, i.name, formatMoney(i.defaultAmount),
                             withExpiry(statusWord(i.isActive, i.isDeleted), i.expiresOn)
                         },
                         statusStyle(i.isActive, i.isDeleted));
        }
        table.print(io);
    }

    void printCatalog(Console &io, const std::vector<pesa::Category> &categories,
                      const std::vector<pesa::Item> &items) {
        Table table({{"ID", Table::Align::Right}, {"Item"}, {"Amount", Table::Align::Right}, {"Status"}});
        for (const pesa::Category &c: categories) {
            const std::string status = withExpiry(statusWord(c.isActive, c.isDeleted, c.isSystem), c.expiresOn);
            table.addSection(c.name + "   (category " + std::to_string(c.id) + ")" +
                             (status.empty() ? "" : "  " + status));
            bool any = false;
            for (const pesa::Item &i: items) {
                if (i.categoryId != c.id) continue;
                any = true;
                const std::string itemStatus = withExpiry(statusWord(i.isActive, i.isDeleted), i.expiresOn);
                table.addRow({std::to_string(i.id), i.name, formatMoney(i.defaultAmount), itemStatus},
                             i.isActive && !i.isDeleted ? Style::Normal : Style::Dim);
            }
            if (!any) table.addRow({"", "(no items)", "", ""}, Style::Dim);
        }
        table.print(io);
        if (items.empty()) io.out() << "\n  No items yet. Try: catalog add\n";
    }

    void printFunds(Console &io, const std::vector<pesa::Fund> &funds, const pesa::Date &today) {
        if (funds.empty()) {
            io.out() << "  No funds. Try: fund add 200,000 Emergency fund --pot <pot> --date <date>\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Fund"}, {"Pot"}, {"Saved", Table::Align::Right},
            {"Target", Table::Align::Right}, {"Done", Table::Align::Right}, {"Date"},
            {"Needed a month", Table::Align::Right}, {"Status"}
        });
        for (const pesa::Fund &f: funds) {
            const pesa::FundProgress p = pesa::fundProgress(f, today);
            const pesa::Money percent = std::clamp<pesa::Money>(f.balance * 100 / f.target, 0, 100);
            const std::string status = p.reached
                                           ? "reached"
                                           : p.overdue
                                                 ? "overdue by " + std::to_string(-p.daysLeft) + " days"
                                                 : f.targetDate
                                                       ? std::to_string(p.daysLeft) + " days left"
                                                       : "";
            table.addRow({
                             std::to_string(f.id), f.name, f.potName, formatMoney(f.balance), formatMoney(f.target),
                             std::to_string(percent) + "%", f.targetDate ? f.targetDate->toString() : "-",
                             p.neededPerMonth > 0 ? formatMoney(p.neededPerMonth) : "-", status
                         },
                         p.reached ? Style::Green : p.overdue ? Style::Red : Style::Normal);
        }
        table.print(io);
    }

    void printPayHistory(Console &io, const std::vector<pesa::PayRate> &rates) {
        if (rates.empty()) {
            io.out() << "  No pay set yet. Try: income pay 70,000\n";
            return;
        }
        Table table({{"From"}, {"To"}, {"Pay", Table::Align::Right}});
        for (const pesa::PayRate &r: rates) {
            table.addRow({r.from.toString(), r.to ? r.to->toString() : "onwards", formatMoney(r.amount)});
        }
        table.print(io);
    }

    void printSources(Console &io, const std::vector<pesa::IncomeSource> &sources, const pesa::Date &today) {
        if (sources.empty()) {
            io.out() <<
                    "  No expected income. Try: income source add 4,500 Dividends --often yearly --next 2026-12-15\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"From"}, {"Usual", Table::Align::Right}, {"Often"}, {"Next"}, {"Goes to"}
        });
        for (const pesa::IncomeSource &s: sources) {
            const bool due = s.frequency != pesa::Frequency::WithPay && s.nextExpected && *s.nextExpected <= today;
            table.addRow({
                             std::to_string(s.id), s.name, formatMoney(s.usualAmount), pesa::frequencyName(s.frequency),
                             s.frequency == pesa::Frequency::WithPay
                                 ? "with my pay"
                                 : s.nextExpected
                                       ? s.nextExpected->toString()
                                       : "no plan yet",
                             s.goesTo
                         },
                         due ? Style::Yellow : Style::Normal);
        }
        table.print(io);
    }

    // ---------------- Table ----------------

    Table::Table(std::vector<Column> columns) : columns_(std::move(columns)) {
    }

    void Table::addRow(std::vector<std::string> cells, Style style) {
        cells.resize(columns_.size());
        for (std::size_t i = 0; i < cells.size(); ++i) cells[i] = truncate(cells[i], columns_[i].maxWidth);
        rows_.push_back(Row{.isSection = false, .cells = std::move(cells), .style = style});
    }

    void Table::addSection(std::string title) {
        rows_.push_back(Row{.isSection = true, .cells = {std::move(title)}, .style = Style::Bold});
    }

    std::string Table::render(bool color) const {
        std::vector<std::size_t> widths(columns_.size());
        for (std::size_t c = 0; c < columns_.size(); ++c) widths[c] = displayWidth(columns_[c].title);
        for (const Row &row: rows_) {
            if (row.isSection) continue;
            for (std::size_t c = 0; c < columns_.size(); ++c)
                widths[c] = std::max(
                    widths[c], displayWidth(row.cells[c]));
        }

        auto line = [&](const std::vector<std::string> &cells) {
            std::string s = "  ";
            for (std::size_t c = 0; c < columns_.size(); ++c) {
                const std::string pad(widths[c] - displayWidth(cells[c]), ' ');
                s += columns_[c].align == Align::Right ? pad + cells[c] : cells[c] + pad;
                if (c + 1 < columns_.size()) s += "  ";
            }
            while (!s.empty() && s.back() == ' ') s.pop_back();
            return s;
        };

        std::vector<std::string> titles;
        std::vector<std::string> rules;
        for (std::size_t c = 0; c < columns_.size(); ++c) {
            titles.push_back(columns_[c].title);
            rules.emplace_back(widths[c], '-');
        }

        std::string out = paint(line(titles), Style::Bold, color) + "\n" + line(rules) + "\n";
        bool firstRow = true;
        for (const Row &row: rows_) {
            if (row.isSection) {
                out += std::string(firstRow ? "" : "\n") + paint(row.cells[0], row.style, color) + "\n";
            } else {
                out += paint(line(row.cells), row.style, color) + "\n";
            }
            firstRow = false;
        }
        return out;
    }

    void Table::print(Console &io) const { io.out() << render(io.color()); }

    // ---------------- helpers for entries ----------------

    std::string weekdayName(pesa::Weekday day) {
        static constexpr std::array<const char *, 7> names = {
            "Monday", "Tuesday", "Wednesday", "Thursday",
            "Friday", "Saturday", "Sunday"
        };
        return names[static_cast<std::size_t>(day)];
    }

    std::string entryStateText(const pesa::Entry &e) {
        switch (e.kind) {
            case pesa::EntryKind::AutoPosted: return "auto";
            case pesa::EntryKind::Edited: return "edited (was " + formatMoney(e.originalAmount.value_or(0)) + ")";
            case pesa::EntryKind::Added: return e.isOneOff() ? "added (one-off)" : "added";
            case pesa::EntryKind::Skipped: return e.skipName.empty()
                                                      ? "skipped (not counted)"
                                                      : "skipped: " + e.skipName;
        }
        return "";
    }

    std::string entryCategoryText(const pesa::Entry &e) {
        return e.isOneOff() ? "One-off" : e.categoryName;
    }

    std::string entryFundText(const pesa::Entry &e) {
        if (e.fund == pesa::FundedFrom::Savings) return "savings";
        return e.potName.empty() ? "earned" : e.potName;
    }

    // ---------------- screens ----------------

    void printDay(Console &io, const pesa::DayView &day) {
        io.out() << weekdayName(day.date.weekday()) << ' ' << day.date.toString() << "\n";

        if (day.entries.empty()) {
            io.out() << "  No entries.\n";
        } else {
            Table table({
                {"ID", Table::Align::Right}, {"Category"}, {"Entry"},
                {"Amount", Table::Align::Right}, {"From"}, {"State"}
            });
            for (const pesa::Entry &e: day.entries) {
                Style style = Style::Cyan; // auto-posted by a rule
                switch (e.kind) {
                    case pesa::EntryKind::AutoPosted: style = Style::Cyan;
                        break;
                    case pesa::EntryKind::Edited: style = Style::Yellow;
                        break;
                    case pesa::EntryKind::Added: style = e.isOneOff() ? Style::Magenta : Style::Blue;
                        break;
                    case pesa::EntryKind::Skipped: style = Style::Dim;
                        break;
                }
                table.addRow({
                                 std::to_string(e.id), entryCategoryText(e), e.name, formatMoney(e.amount),
                                 entryFundText(e), e.isFee() ? "fee" : entryStateText(e)
                             },
                             style);
            }
            table.print(io);
            if (io.color()) {
                io.out() << "  " << paint("auto-posted", Style::Cyan, true) << "  " << paint(
                            "edited", Style::Yellow, true)
                        << "  " << paint("added", Style::Blue, true) << "  " << paint("one-off", Style::Magenta, true)
                        << "  " << paint("skipped", Style::Dim, true) << "\n";
            }
        }
        io.out() << "  Spent " << formatMoney(day.total()) << "  (earned " << formatMoney(day.earnedTotal)
                << ", savings " << formatMoney(day.savingsTotal) << ")\n";
    }


    void printRules(Console &io, const std::vector<pesa::Rule> &rules) {
        if (rules.empty()) {
            io.out() << "  No rules.\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Rule"}, {"Repeats"}, {"From"}, {"To"},
            {"Items", Table::Align::Left, 52}, {"Status"}
        });
        for (const pesa::Rule &r: rules) {
            std::string items;
            if (r.categoryId) {
                // A category rule: say so, and name what it leaves out.
                items = "All of " + r.categoryName;
                std::string except;
                for (const auto &item: r.exclusions) except += (except.empty() ? "" : ", ") + item.name;
                if (!except.empty()) items += " except " + except;
            } else {
                for (const auto &item: r.items) items += (items.empty() ? "" : ", ") + item.name;
                if (items.empty()) items = "(none)";
            }
            const std::string repeats = r.kind == pesa::RuleKind::Adjust
                                            ? std::string("adjust ") + (r.extra > 0 ? "+" : "") + std::to_string(
                                                  r.extra)
                                            : r.schedule.toString();
            table.addRow({
                             std::to_string(r.id), r.name, repeats, r.effectiveFrom.toString(),
                             r.effectiveTo ? r.effectiveTo->toString() : "never", items,
                             statusWord(r.isActive, r.isDeleted)
                         },
                         statusStyle(r.isActive, r.isDeleted));
        }
        table.print(io);
    }

    void printPreview(std::ostream &out, const pesa::CorrectionPreview &p, const std::string &headline) {
        out << "  " << headline << ": " << p.entries << (p.entries == 1 ? " entry" : " entries") << " across "
                << p.days << (p.days == 1 ? " day" : " days");
        if (p.entries > 0) out << " (KES " << formatMoney(p.before) << " -> " << formatMoney(p.after) << ")";
        out << "\n";
        for (const pesa::ChangedEntry &s: p.sample) {
            out << "    " << weekdayName(s.date.weekday()).substr(0, 3) << ' ' << s.date.toString() << "  " << s.name
                    << "  " << formatMoney(s.before)
                    << (s.after > 0 ? " -> " + formatMoney(s.after) : std::string(" -> no longer counted")) << "\n";
        }
        if (p.entries > static_cast<int>(p.sample.size())) {
            out << "    and " << (p.entries - static_cast<int>(p.sample.size())) << " more\n";
        }
        if (p.keptEdited > 0)
            out << "  " << p.keptEdited << " you edited by hand " << (
                p.keptEdited == 1 ? "is" : "are") << " left alone.\n";
        if (p.keptAdded > 0)
            out << "  " << p.keptAdded << " you added by hand " << (p.keptAdded == 1 ? "is" : "are") <<
                    " left alone.\n";
    }

    void printSkips(Console &io, const std::vector<pesa::Skip> &skips) {
        if (skips.empty()) {
            io.out() << "  No skips.\n";
            return;
        }
        Table table({{"ID", Table::Align::Right}, {"Skip"}, {"From"}, {"To"}, {"Skips", Table::Align::Left, 52}});
        for (const pesa::Skip &s: skips) {
            std::string what;
            for (const auto &t: s.targets) what += (what.empty() ? "" : ", ") + t.name + (t.itemId ? " (item)" : "");
            table.addRow({std::to_string(s.id), s.name, s.from.toString(), s.to.toString(), what});
        }
        table.print(io);
    }

    void printRestorePoints(Console &io, const std::vector<pesa::RestorePoint> &points) {
        if (points.empty()) {
            io.out() <<
                    "  No restore points yet. Pesa saves one before every past-dated rule, skip, wipe and restore.\n";
            return;
        }
        Table table({{"ID", Table::Align::Right}, {"Saved"}, {"What"}, {"Days"}, {"Entries", Table::Align::Right}});
        for (const pesa::RestorePoint &p: points) {
            table.addRow({
                std::to_string(p.id), p.date.toString() + " " + p.time, p.label,
                p.from.toString() + " to " + p.to.toString(), std::to_string(p.entries)
            });
        }
        table.print(io);
    }

    void printStatus(std::ostream &out, const pesa::PeriodSummary &s, pesa::Money savingsTotal, pesa::IncomeMode mode) {
        auto line = [&](const char *label, pesa::Money value) {
            out << "  " << std::left << std::setw(20) << label << std::right << std::setw(12) << formatMoney(value) <<
                    "\n";
        };

        out << "Period since " << s.period.start.toString();
        if (s.period.expectedPayday) out << ", payday expected about " << s.period.expectedPayday->toString();
        else if (mode == pesa::IncomeMode::Irregular) out << " (irregular income: no payday to track)";
        out << "\n";
        line("Earned remaining", s.earnedRemaining());
        line("Income", s.income);
        line("Spent from earned", s.spentFromEarned);
        line("Paid from savings", s.spentFromSavings);
        line("Savings", savingsTotal);

        if (s.daysLate) {
            out << "  Payday is " << *s.daysLate << (*s.daysLate == 1 ? " day" : " days")
                    << " late. 'paid' records it; 'delay' moves the date.\n";
        }
        if (s.earnedRemaining() < 0) {
            out << "  Earned is below zero. That is allowed. Your options: 'income add' (money arrived),\n"
                    "  'savings cover <entry id>' (pay entries from savings), 'settings autocover on' (do that\n"
                    "  automatically), or leave it: 'settings shortfall' decides what happens at payday.\n";
        }
    }

    void printSafeToSpend(std::ostream &out, const pesa::SafeToSpend &s, pesa::Horizon chosen) {
        out << "Safe to spend, ";
        if (!s.fixedWindow) out << s.days << (s.days == 1 ? " day" : " days") << " until payday\n";
        else out << "next " << s.days << " days ("
                 << (s.late ? "payday has passed, so there is no countdown" : "no payday to count down to") << ")\n";

        auto line = [&](pesa::Horizon h, const std::string &label, pesa::Money value) {
            out << (h == chosen ? "  > " : "    ") << std::left << std::setw(16) << label << std::right
                << std::setw(12) << formatMoney(value) << "\n";
        };
        line(pesa::Horizon::Day, "Per day", s.perDay);
        line(pesa::Horizon::Week, "Per week", s.perWeek);
        line(pesa::Horizon::Period, s.fixedWindow ? "Next " + std::to_string(s.days) + " days" : "Whole period",
             s.perPeriod);

        out << "    Earned remaining " << formatMoney(s.earnedRemaining) << ", already committed "
            << formatMoney(s.committed);
        if (s.committed > 0) {
            out << " (rules " << formatMoney(s.committedRules) << ", your entries " << formatMoney(s.committedEntries)
                << ", goals due " << formatMoney(s.committedGoals) << ")";
        }
        out << "\n";
        if (s.overBy > 0) {
            out << "    What is committed is KES " << formatMoney(s.overBy) << " more than you have left.\n";
        }
        out << "    Spent today so far " << formatMoney(s.spentToday) << " ('settings horizon' changes the > line)\n";
    }

    void printBackups(Console &io, const std::vector<pesa::BackupFile> &backups) {
        if (backups.empty()) {
            io.out() << "  No backups yet. Try: backup now\n";
            return;
        }
        Table table({{"#", Table::Align::Right}, {"File", Table::Align::Left, 60}, {"Kind"}, {"Size", Table::Align::Right}});
        int n = 0;
        for (const pesa::BackupFile &b: backups) {
            const char *kind = b.kind == pesa::BackupKind::Automatic ? "automatic"
                               : b.kind == pesa::BackupKind::BeforeRestore ? "before a restore" : "by hand";
            table.addRow({std::to_string(++n), b.name, kind, std::to_string((b.bytes + 1023) / 1024) + " KB"});
        }
        table.print(io);
    }

    void printPaid(std::ostream &out, const pesa::PaidResult &r) {
        out << "Paid on " << r.paidOn.toString() << ": closed the period that started "
                << r.periodStart.toString() << ".\n";
        out << "  Pay added to the new period: " << formatMoney(r.pay) << "\n";
        for (const pesa::PaidExtra &extra: r.withPay) {
            out << "  " << extra.name << " (KES " << formatMoney(extra.amount) << ") added with this pay"
                    << (extra.goesTo == "Earned" ? std::string() : ", into " + extra.goesTo) << ".\n";
        }
        if (r.movedToSavings > 0) {
            out << "  Leftover " << formatMoney(r.movedToSavings) << " moved to " << r.leftoverPot << ".\n";
        } else if (r.settledFromSavings > 0) {
            out << "  Earned ran " << formatMoney(r.shortfall) << " over; "
                    << formatMoney(r.settledFromSavings) << " was taken from Main savings.\n";
        } else if (r.carriedForward > 0) {
            out << "  Earned ran " << formatMoney(r.shortfall) << " over; it is the first expense of the new period"
                    << " (\"Overspent last period\").\n";
        } else if (r.shortfall > 0) {
            out << "  Earned ran " << formatMoney(r.shortfall)
                    << " over. Nothing was taken from savings ('settings shortfall' changes that).\n";
        } else {
            out << "  Nothing was left over.\n";
        }
        if (r.nextPayday) out << "  Next payday about " << r.nextPayday->toString() << ".\n";
        if (r.incomeMoved > 0) {
            out << "  " << r.incomeMoved << (r.incomeMoved == 1 ? " income line" : " income lines")
                    << " that arrived on or after this day moved into the new period.\n";
        }
    }

    void printPeriods(Console &io, const std::optional<pesa::Period> &current, const std::vector<pesa::Period> &past) {
        if (!current && past.empty()) {
            io.out() << "  No periods yet. Run 'setup' first.\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Starts"}, {"Ends"}, {"Payday expected"},
            {"Leftover", Table::Align::Right}, {"Status"}
        });
        if (current) {
            table.addRow({
                             std::to_string(current->id), current->start.toString(), "-",
                             current->expectedPayday ? current->expectedPayday->toString() : "-", "-", "open"
                         },
                         Style::Green);
        }
        for (const pesa::Period &p: past) {   // newest first, as history() gives them
            table.addRow({
                std::to_string(p.id), p.start.toString(), p.end ? p.end->toString() : "-", "-",
                p.remainder ? formatMoney(*p.remainder) : "-", "closed"
            });
        }
        table.print(io);
    }

    void printPeriodMove(std::ostream &out, const pesa::PeriodMove &m, const std::string &headline) {
        out << "  " << headline << ": the period starts on " << m.newStart.toString() << " instead of "
                << m.oldStart.toString() << ".\n";
        const bool earlier = m.newStart < m.oldStart;
        out << "    " << m.entries << (m.entries == 1 ? " entry" : " entries") << " (KES " << formatMoney(m.entriesTotal)
                << " from earned) " << (m.entries == 1 ? "moves" : "move") << " "
                << (earlier ? "into the current period" : "back into the earlier period") << ".\n";
        out << "    " << m.incomeLines << (m.incomeLines == 1 ? " income line" : " income lines") << " change period.\n";
        if (m.earlierBefore && m.earlierAfter && *m.earlierBefore != *m.earlierAfter) {
            out << "    The earlier period's leftover goes from KES " << formatMoney(*m.earlierBefore) << " to KES "
                    << formatMoney(*m.earlierAfter) << " (savings are corrected to match).\n";
        }
    }
    void printUndoPaid(std::ostream &out, const pesa::UndoPaidResult &u, const std::string &headline) {
        out << "  " << headline << ": the \"I got paid\" of " << u.paidOn.toString()
                << " is reversed, and the period that started " << u.periodStart.toString() << " is open again.\n";
        out << "    Takes KES " << formatMoney(u.payRemoved) << " of pay out of the new period.\n";
        if (u.remainderReversed > 0) {
            out << "    Takes KES " << formatMoney(u.remainderReversed)
                    << " back out of savings (the leftover that was moved).\n";
        } else if (u.remainderReversed < 0) {
            out << "    Puts KES " << formatMoney(-u.remainderReversed)
                    << " back into savings (the overspend that was taken).\n";
        }
        if (u.potLinesRemoved > 0) {
            out << "    " << u.potLinesRemoved << (u.potLinesRemoved == 1 ? " line" : " lines")
                    << " of \"with my pay\" money that went into a pot " << (u.potLinesRemoved == 1 ? "is" : "are")
                    << " removed.\n";
        }
        if (u.carriedForwardRemoved) out << "    The \"Overspent last period\" entry is removed.\n";
        if (u.addedSinceKept > 0) {
            out << "    " << u.addedSinceKept << " income or savings " << (u.addedSinceKept == 1 ? "move" : "moves")
                    << " you made since stay, and count in the reopened period.\n";
        }
    }

    void printPots(Console &io, const std::vector<pesa::Pot> &pots) {
        Table table({{"ID", Table::Align::Right}, {"Pot"}, {"Kind"}, {"Balance", Table::Align::Right}});
        pesa::Money total = 0;
        for (const pesa::Pot &p: pots) {
            const char *kind = p.kind == pesa::PotKind::Locked
                                   ? "locked"
                                   : p.kind == pesa::PotKind::Tied
                                         ? "contributions only"
                                         : "spendable";
            table.addRow({std::to_string(p.id), p.name, kind, formatMoney(p.balance)});
            total += p.balance;
        }
        table.print(io);
        io.out() << "  Total savings " << formatMoney(total) << "\n";
    }

    void printWallets(Console &io, const std::vector<pesa::Wallet> &wallets) {
        Table table({{"ID", Table::Align::Right}, {"Wallet"}, {"Default"}, {"Fee", Table::Align::Left, 48},
                     {"Balance", Table::Align::Right}});
        pesa::Money total = 0;
        for (const pesa::Wallet &w: wallets) {
            table.addRow({std::to_string(w.id), w.name, w.isDefault ? "yes" : "", w.fee.describe(), formatMoney(w.balance)},
                         w.balance < 0 ? Style::Red : Style::Normal);
            total += w.balance;
        }
        table.print(io);
        io.out() << "  Total earned " << formatMoney(total) << "\n";
    }

    void printFeeTiers(Console &io, const pesa::FeeSchedule &fee) {
        if (fee.kind() != pesa::FeeKind::Tiered) return;
        Table table({{"From", Table::Align::Right}, {"To", Table::Align::Right}, {"Fee", Table::Align::Right}});
        for (const pesa::FeeTier &t: fee.tiers()) {
            table.addRow({formatMoney(t.from), t.to ? formatMoney(*t.to) : "and up", t.fee == 0 ? "free" : formatMoney(t.fee)});
        }
        table.print(io);
    }

    void printWalletBalances(std::ostream &out, const std::vector<pesa::Wallet> &wallets) {
        if (wallets.size() < 2) return; // one wallet says nothing the totals do not
        out << "  By wallet:\n";
        for (const pesa::Wallet &w: wallets) {
            out << "    " << std::left << std::setw(18) << w.name << std::right << std::setw(12) << formatMoney(w.balance) << "\n";
        }
    }

    void printLedger(Console &io, const std::vector<pesa::LedgerLine> &lines) {
        if (lines.empty()) {
            io.out() << "  No movements yet.\n";
            return;
        }
        Table table({{"Date"}, {"Movement"}, {"Pot"}, {"Amount", Table::Align::Right}});
        for (const pesa::LedgerLine &l: lines) {
            table.addRow({
                l.date.toString(), pesa::ledgerKindName(l.kind) + (l.note.empty() ? "" : " - " + l.note),
                l.potName, formatMoney(l.amount)
            });
        }
        table.print(io);
    }

    void printIncome(Console &io, const std::vector<pesa::IncomeLine> &lines) {
        if (lines.empty()) {
            io.out() << "  No income recorded this period.\n";
            return;
        }
        Table table({{"Date"}, {"From"}, {"Amount", Table::Align::Right}});
        pesa::Money total = 0;
        for (const pesa::IncomeLine &l: lines) {
            table.addRow({l.date.toString(), l.label, formatMoney(l.amount)});
            total += l.amount;
        }
        table.print(io);
        io.out() << "  Total " << formatMoney(total) << "\n";
    }

    void printGoals(Console &io, const std::vector<pesa::GoalStatus> &goals) {
        if (goals.empty()) {
            io.out() << "  No goals to buy. Try: goal add\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Priority", Table::Align::Right}, {"Goal"},
            {"Price", Table::Align::Right}, {"Date"}, {"From"}, {"Status"}
        });
        for (const pesa::GoalStatus &s: goals) {
            const pesa::Goal &g = s.goal;
            std::string status = g.donated
                                     ? std::string("gift, nothing deducted")
                                     : s.covered
                                           ? std::string("covered")
                                           : "short by " + formatMoney(s.shortBy);
            if (g.autoBuy) status += ", buys itself on its date";

            table.addRow({
                             std::to_string(g.id), std::to_string(g.priority), g.name,
                             (g.isEstimate ? "~" : "") + formatMoney(g.amount),
                             g.dueDate ? g.dueDate->toString() : "-",
                             g.fundedFrom == pesa::FundedFrom::Earned ? "earned" : "savings", status
                         },
                         g.donated ? Style::Normal : s.covered ? Style::Green : Style::Yellow);
        }
        table.print(io);
        io.out() << "  Goals are counted in priority order against the money they are paid from.\n";
    }

    void printBoughtGoals(Console &io, const std::vector<pesa::Goal> &goals) {
        if (goals.empty()) {
            io.out() << "  Nothing bought yet.\n";
            return;
        }
        Table table({{"Bought"}, {"Goal"}, {"Paid", Table::Align::Right}, {"Estimated", Table::Align::Right}, {"How"}});
        for (const pesa::Goal &g: goals) {
            const char *how = g.donated
                                  ? "gift"
                                  : !g.boughtHow
                                        ? "-"
                                        : *g.boughtHow == pesa::BuyMethod::FromSavings
                                              ? "savings"
                                              : *g.boughtHow == pesa::BuyMethod::MoveToEarned
                                                    ? "moved to earned"
                                                    : "earned";
            table.addRow({g.boughtOn->toString(), g.name, formatMoney(g.paidAmount.value_or(g.amount)),
                      g.isEstimate ? "~" + formatMoney(g.amount) : "-", how});
        }
        table.print(io);
    }

    void printFunds(Console &io, const std::vector<pesa::Fund> &funds) {
        if (funds.empty()) {
            io.out() << "  No funds. Try: fund add 200,000 Emergency fund --pot <pot>\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Fund"}, {"Pot"}, {"Saved", Table::Align::Right},
            {"Target", Table::Align::Right}, {"Done", Table::Align::Right}
        });
        for (const pesa::Fund &f: funds) {
            const pesa::Money percent = std::clamp<pesa::Money>(f.balance * 100 / f.target, 0, 100);
            table.addRow({
                std::to_string(f.id), f.name, f.potName, formatMoney(f.balance), formatMoney(f.target),
                std::to_string(percent) + "%"
            });
        }
        table.print(io);
    }

    void printDebts(Console &io, const std::vector<pesa::Debt> &debts) {
        if (debts.empty()) {
            io.out() << "  No debts. Try: debt add owed 10,000 Joe --lent-now\n";
            return;
        }
        Table table({
            {"ID", Table::Align::Right}, {"Kind"}, {"Who"}, {"Total", Table::Align::Right},
            {"Paid", Table::Align::Right}, {"Left", Table::Align::Right}, {"Plan"}, {"Status"}
        });
        for (const pesa::Debt &d: debts) {
            std::string plan = "no plan";
            if (d.nextDue || d.usualPayment) {
                plan = pesa::frequencyName(d.frequency);
                if (d.usualPayment) plan += ", " + formatMoney(*d.usualPayment);
                if (d.nextDue) plan += ", next " + d.nextDue->toString();
            }
            table.addRow({
                             std::to_string(d.id),
                             d.direction == pesa::DebtDirection::OwedToYou ? "owed to you" : "you owe",
                             d.who, formatMoney(d.total), formatMoney(d.paid), formatMoney(d.balanceLeft()),
                             d.isSettled() ? "-" : plan, d.isSettled() ? "settled" : ""
                         },
                         d.isSettled() ? Style::Dim
                         : d.direction == pesa::DebtDirection::OwedToYou ? Style::Green : Style::Yellow);
        }
        table.print(io);
    }

    void printDebtPosition(Console &io, const pesa::DebtPosition &p) {
        if (p.owedToYou == 0 && p.youOwe == 0) return;
        io.out() << "  Owed to you " << formatMoney(p.owedToYou) << ", you owe " << formatMoney(p.youOwe)
                << ": net " << (p.net() > 0 ? "+" : "") << formatMoney(p.net())
                << ". (Information only: it is not counted in earned or savings until money moves.)\n";
    }

    void printDebtPayments(Console &io, const std::vector<pesa::DebtPayment> &payments) {
        if (payments.empty()) {
            io.out() << "  No payments yet.\n";
            return;
        }
        Table table({{"Date"}, {"Amount", Table::Align::Right}, {"Pot"}, {"Note"}});
        for (const pesa::DebtPayment &p: payments) {
            table.addRow({p.date.toString(), formatMoney(p.amount), p.potName, p.note});
        }
        table.print(io);
    }
} // namespace cli