// FTracker/cli/include/cli/display.h
// Turning data into readable tables.
#pragma once

#include <cli/console.h>

#include <pesa/pesa.h>

#include <string>
#include <vector>

namespace cli {
    enum class Style { Normal, Bold, Dim, Yellow, Blue, Green, Cyan, Magenta, Red };
    // Wraps text in a colour/style code when `color` is true, otherwise returns it unchanged.
    std::string paintText(const std::string &text, Style style, bool color);
    // A text table whose columns size themselves to the content.
    class Table {
    public:
        enum class Align { Left, Right };

        struct Column {
            std::string title;
            Align align = Align::Left;
            std::size_t maxWidth = 36; // longer cells are cut with "..."
        };

        explicit Table(std::vector<Column> columns);

        void addRow(std::vector<std::string> cells, Style style = Style::Normal);

        void addSection(std::string title); // a heading line between groups of rows

        [[nodiscard]] std::string render(bool color) const;

        void print(Console &io) const;

    private:
        struct Row {
            bool isSection = false;
            std::vector<std::string> cells; // for a section: cells[0] is the title
            Style style = Style::Normal;
        };

        std::vector<Column> columns_;
        std::vector<Row> rows_;
    };

    std::string weekdayName(pesa::Weekday day); // "Monday"
    std::string entryStateText(const pesa::Entry &entry); // "auto", "edited (was 50)", ...
    std::string entryCategoryText(const pesa::Entry &entry); // the category, or "One-off"
    std::string entryFundText(const pesa::Entry &entry); // the wallet it was paid from, or "savings"

    void printDay(Console &io, const pesa::DayView &day);

    // With budgets, the table gains "Spent / Budget", "Warns at" and "Budget status" columns
    // (only when at least one listed category has a budget).
    void printCategories(Console &io, const std::vector<pesa::Category> &categories,
                         const std::vector<pesa::BudgetStatus> &budgets = {});

    std::string budgetStateName(pesa::BudgetState state);          // "Approaching max budget"
    std::string budgetDetail(const pesa::BudgetStatus &status);    // "+1,200 over" or "450 left"
    // "  Budgets: Food (Exceeded budget, +1,200 over), ..." for active categories that are exceeded or
    // approaching. Prints nothing when none are.
    void printBudgetSummary(std::ostream &out, const std::vector<pesa::BudgetStatus> &budgets);

    void printItems(Console &io, const std::vector<pesa::Item> &items);

    void printRules(Console &io, const std::vector<pesa::Rule> &rules);

    void printCatalog(Console &io, const std::vector<pesa::Category> &categories,
                      const std::vector<pesa::Item> &items);

    void printStatus(std::ostream &out, const pesa::PeriodSummary &summary, pesa::Money savingsTotal,
                     pesa::IncomeMode mode);

    void printPaid(std::ostream &out, const pesa::PaidResult &result);

    void printPeriods(Console &io, const std::optional<pesa::Period> &current, const std::vector<pesa::Period> &past);

    void printPeriodMove(std::ostream &out, const pesa::PeriodMove &move, const std::string &headline);
    void printUndoPaid(std::ostream &out, const pesa::UndoPaidResult &undo, const std::string &headline);
    void printSafeToSpend(std::ostream &out, const pesa::SafeToSpend &safe, pesa::Horizon chosen);

    void printBackups(Console &io, const std::vector<pesa::BackupFile> &backups);

    void printPots(Console &io, const std::vector<pesa::Pot> &pots);

    void printWallets(Console &io, const std::vector<pesa::Wallet> &wallets);

    void printFeeTiers(Console &io, const pesa::FeeSchedule &fee); // the bands of a tiered fee

    void printWalletBalances(std::ostream &out, const std::vector<pesa::Wallet> &wallets); // a few lines for 'status'

    void printLedger(Console &io, const std::vector<pesa::LedgerLine> &lines);

    void printIncome(Console &io, const std::vector<pesa::IncomeLine> &lines);

    void printLog(Console &io, const std::vector<pesa::LogEvent> &events, const pesa::Date &today);

    void printPreview(std::ostream &out, const pesa::CorrectionPreview &preview, const std::string &headline);

    void printSkips(Console &io, const std::vector<pesa::Skip> &skips);

    void printRestorePoints(Console &io, const std::vector<pesa::RestorePoint> &points);
    void printGoals(Console& io, const std::vector<pesa::GoalStatus>& goals);
    void printBoughtGoals(Console& io, const std::vector<pesa::Goal>& goals);
    void printFunds(Console& io, const std::vector<pesa::Fund>& funds, const pesa::Date& today);   // replaces the old one
    void printPayHistory(Console& io, const std::vector<pesa::PayRate>& rates);
    void printSources(Console& io, const std::vector<pesa::IncomeSource>& sources, const pesa::Date& today);
    void printDebts(Console& io, const std::vector<pesa::Debt>& debts);
    void printDebtPosition(Console& io, const pesa::DebtPosition& position);
    void printDebtPayments(Console& io, const std::vector<pesa::DebtPayment>& payments);

    // Savings pots that live in a wallet, and the money set aside into them.
    void printSetAsideResult(Console& io, const pesa::SetAsideResult& result);
    void printSetAsides(Console& io, const std::vector<pesa::SetAside>& asides);
    // Each pot's balance shared out over its goals, with the urgency badge and any missed-deadline warnings.
    void printWaterfalls(Console& io, const std::vector<pesa::PotWaterfall>& pots);
    // Reports and the target calculator (display_reports.cpp).
    void printReport(Console& io, const pesa::ReportSummary& summary);
    void printTargetPlan(Console& io, const pesa::TargetPlan& plan);
} // namespace cli