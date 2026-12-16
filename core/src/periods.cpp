//
// Created by lee on 11/25/26.
//
// FTracker/core/src/periods.cpp
#include <pesa/periods.h>
#include <pesa/income.h>
#include <pesa/entries.h>
#include <algorithm>
#include "corrections_sql.h"
#include "log_sql.h"
#include "db.h"
#include "entry_sql.h"
#include "money_sql.h"
#include "util.h"
#include "wallet_sql.h"

namespace pesa {
    namespace {
        constexpr const char *kSelectPeriod =
                "SELECT id, start_date, end_date, expected_payday, remainder FROM periods ";

        std::optional<Date> optionalDate(const detail::Statement &st, int column) {
            if (st.isNull(column)) return std::nullopt;
            return Date::parse(st.text(column));
        }

        void bindOptionalDate(detail::Statement &st, int index, const std::optional<Date> &date) {
            if (date) st.bind(index, date->toString());
            else st.bindNull(index);
        }

        Period readPeriod(const detail::Statement &st) {
            Period p;
            p.id = st.integer(0);
            p.start = Date::parse(st.text(1));
            p.end = optionalDate(st, 2);
            p.expectedPayday = optionalDate(st, 3);
            if (!st.isNull(4)) p.remainder = st.integer(4);
            return p;
        }

        // Entries paid from `fund`, dated from `from` up to (not including) `before`. Skipped ones don't count.
        Money spent(detail::Database &db, FundedFrom fund, const Date &from, const Date &before) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM entries "
                "WHERE funded_from = ? AND kind != 3 AND date >= ? AND date < ?");
            st.bind(1, static_cast<std::int64_t>(fund)).bind(2, from.toString()).bind(3, before.toString());
            st.step();
            return st.integer(0);
        }

        Money incomeOf(detail::Database &db, PeriodId period) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM income WHERE period_id = ?");
            st.bind(1, period);
            st.step();
            return st.integer(0);
        }

        // Income of a period dated BEFORE a day: what counts when that day closes the period.
        Money incomeBefore(detail::Database &db, PeriodId period, const Date &before) {
            auto st = db.prepare("SELECT COALESCE(SUM(amount), 0) FROM income WHERE period_id = ? AND date < ?");
            st.bind(1, period).bind(2, before.toString());
            st.step();
            return st.integer(0);
        }

        // Keeps the usual day of the month (the one that was expected), one month on. If pay came
        // very late, keep stepping until the date is in the future.
        Date nextPaydayAfter(const Period &closing, const Date &paidOn) {
            Date next = closing.expectedPayday.value_or(paidOn).addMonths(1);
            while (next <= paidOn) next = next.addMonths(1);
            return next;
        }
    } // namespace

    Period Periods::requireCurrent() const {
        const auto period = current();
        if (!period) throw Error("There is no open period. Run 'setup' first.");
        return *period;
    }

    std::optional<Period> Periods::current() const {
        auto st = db_.prepare(std::string(kSelectPeriod) + "WHERE end_date IS NULL");
        if (!st.step()) return std::nullopt;
        return readPeriod(st);
    }

    std::vector<Period> Periods::history() const {
        auto st = db_.prepare(std::string(kSelectPeriod) + "WHERE end_date IS NOT NULL ORDER BY start_date DESC");
        std::vector<Period> out;
        while (st.step()) out.push_back(readPeriod(st));
        return out;
    }

    bool Periods::ensureOpen(const Date &today, Money startingBalance) {
        detail::Transaction tx(db_);
        if (current()) {
            tx.commit();
            return false;
        }

        db_.prepare("INSERT INTO periods(start_date) VALUES (?)").bind(1, today.toString()).run();
        const PeriodId id = db_.lastInsertId();
        if (startingBalance > 0) detail::insertIncome(db_, id, today, "Starting balance", startingBalance);
        detail::writeLog(db_, LogKind::Pay, "First period opened on " + today.toString() +
                                            (startingBalance > 0 ? " with KES " + formatMoney(startingBalance) : ""));
        tx.commit();
        return true;
    }

    void Periods::setExpectedPayday(std::optional<Date> payday) {
        const Period period = requireCurrent();
        auto st = db_.prepare("UPDATE periods SET expected_payday = ? WHERE id = ?");
        bindOptionalDate(st, 1, payday);
        st.bind(2, period.id);
        st.run();
    }

    PeriodSummary Periods::summary(const Date &today) const {
        PeriodSummary s;
        s.period = requireCurrent();
        const Date before = today.nextDay(); // entries dated after today have not happened yet
        s.income = incomeOf(db_, s.period.id);
        s.spentFromEarned = spent(db_, FundedFrom::Earned, s.period.start, before);
        s.spentFromSavings = spent(db_, FundedFrom::Savings, s.period.start, before);
        if (settings_.incomeMode() == IncomeMode::Regular && s.period.expectedPayday &&
            today > *s.period.expectedPayday) {
            s.daysLate = s.period.expectedPayday->daysUntil(today);
        }
        return s;
    }

    IncomeId Periods::addIncome(const Date &date, std::string_view rawLabel, Money amount,
                                std::optional<PotId> wallet) {
        const std::string label = detail::cleanName(rawLabel, "Say who the income is from.");
        detail::requirePositive(amount);
        const Period period = requireCurrent();

        detail::Transaction tx(db_);
        const std::string into = wallet ? detail::requireWallet(db_, *wallet) : std::string();
        detail::insertIncome(db_, period.id, date, label, amount, false, wallet);
        const IncomeId id = db_.lastInsertId();
        detail::writeLog(db_, LogKind::Pay, "Income: " + label + ", KES " + formatMoney(amount) +
                                            (wallet ? " into " + into : ""));
        tx.commit();

        return id;
    }

    std::vector<IncomeLine> Periods::income() const {
        const Period period = requireCurrent();
        auto st = db_.prepare("SELECT id, period_id, date, label, amount FROM income "
            "WHERE period_id = ? ORDER BY date, id");
        st.bind(1, period.id);
        std::vector<IncomeLine> out;
        while (st.step()) {
            out.push_back(IncomeLine{
                st.integer(0), st.integer(1), Date::parse(st.text(2)),
                st.text(3), st.integer(4)
            });
        }
        return out;
    }

    Date Periods::estimateNextPayday(const Date &paidOn) const {
        return nextPaydayAfter(requireCurrent(), paidOn);
    }

    PaidResult Periods::markPaid(const PaidOptions &options) {
        detail::Transaction tx(db_); // all of it, or none of it
        const Period closing = requireCurrent();
        if (options.paidOn <= closing.start) {
            throw Error("The current period started on " + closing.start.toString() +
                        ", so pay cannot be dated on or before that. If pay really arrived earlier, "
                        "move the start back with 'period move'. Otherwise pick a later date.");
        }

        if (options.wallet) detail::requireWallet(db_, *options.wallet);
        Income payPlan(db_, settings_);
        std::optional<Money> pay = options.amount;
        if (!pay && settings_.incomeMode() == IncomeMode::Regular) pay = payPlan.payOn(options.paidOn); // the pay of THAT day
        if (!pay) throw Error("Say how much you were paid.");
        detail::requirePositive(*pay);

        std::optional<Date> nextPayday;
        if (settings_.incomeMode() == IncomeMode::Regular) {
            nextPayday = options.nextPayday.value_or(nextPaydayAfter(closing, options.paidOn));
            if (*nextPayday <= options.paidOn) {
                throw Error("The next payday must be after " + options.paidOn.toString() + ".");
            }
        }

        // 1. The numbers of the period that is closing.
        // Only income dated before the pay day counts here: money that arrived on or after it (when you press
        // "I got paid" late) belongs to the new period and is moved over in step 4.
        const Money remainder = incomeBefore(db_, closing.id, options.paidOn) -
                                spent(db_, FundedFrom::Earned, closing.start, options.paidOn);

        // 2. Close it. (This comes before opening the next one: only one period may be open.)
        auto close = db_.prepare("UPDATE periods SET end_date = ?, remainder = ? WHERE id = ?");
        close.bind(1, options.paidOn.toString()).bind(2, remainder).bind(3, closing.id);
        close.run();

        PaidResult result;
        result.paidOn = options.paidOn;
        result.periodStart = closing.start;
        result.pay = *pay;
        result.remainder = remainder;
        result.nextPayday = nextPayday;

        // 3. A leftover goes straight into savings. A shortfall is only recorded.
        if (remainder > 0) {
            const PotId pot = options.leftoverPot.value_or(detail::mainPotId(db_));
            result.leftoverPot = detail::requirePot(db_, pot);
            detail::insertLedger(db_, options.paidOn, pot, remainder, LedgerKind::PeriodRemainder,
                                 "Paid on " + options.paidOn.toString(), closing.id);
            result.movedToSavings = remainder;
        } else if (remainder < 0) {
            result.shortfall = -remainder;
            if (settings_.shortfallPolicy() == ShortfallPolicy::TakeFromSavings) {
                detail::insertLedger(db_, options.paidOn, detail::mainPotId(db_), remainder, LedgerKind::PeriodRemainder,
                                     "Overspent in the period that started " + closing.start.toString(), closing.id);
                result.settledFromSavings = -remainder;
            }
        }

        // 4. The new period starts on the pay day, with the pay as its first income.
        auto open = db_.prepare("INSERT INTO periods(start_date, expected_payday, paid_undoable) VALUES (?, ?, 1)");
        open.bind(1, options.paidOn.toString());
        bindOptionalDate(open, 2, nextPayday);
        open.run();
        const PeriodId newPeriod = db_.lastInsertId(); // straight after the INSERT
        { // Pressed late? Income that arrived since the pay day moves to the new period (entries follow their dates).
            auto late = db_.prepare("UPDATE income SET period_id = ?1 WHERE period_id = ?2 AND date >= ?3");
            late.bind(1, newPeriod).bind(2, closing.id).bind(3, options.paidOn.toString());
            late.run();
            result.incomeMoved = db_.changes();
        }
        detail::insertIncome(db_, newPeriod, options.paidOn, "Pay", *pay, true, options.wallet);
        result.withPay = payPlan.postWithPay(options.paidOn, newPeriod); // "with my pay" income comes along

        // 5. "Carry forward": the new period starts owing what the old one overspent.
        if (remainder < 0 && settings_.shortfallPolicy() == ShortfallPolicy::CarryForward) {
            Entries entries(db_);
            entries.addOneOff(options.paidOn, "Overspent last period", -remainder); // dated on the pay day: the NEW period
            result.carriedForward = -remainder;
        }
        detail::writeLog(db_, LogKind::Pay,
                         std::string(options.automatic ? "Payday arrived (auto-pay) on " : "Got paid on ") +
                         options.paidOn.toString() + ": KES " + formatMoney(*pay) + " added, new period started");
        if (result.movedToSavings > 0) {
            detail::writeLog(db_, LogKind::Savings, "Leftover KES " + formatMoney(result.movedToSavings) +
                                                    " moved to " + result.leftoverPot);
        } else if (result.shortfall > 0) {
            detail::writeLog(db_, LogKind::Pay,
                             "Earned ran KES " + formatMoney(result.shortfall) + " over; " +
                                 (result.settledFromSavings > 0 ? "taken from Main savings"
                                  : result.carriedForward > 0   ? "carried into the new period"
                                                                : "nothing was taken from savings"));
        }

        tx.commit();
        return result;
    }

    std::vector<PaidResult> Periods::autoPayIfDue(const Date &today) {
        std::vector<PaidResult> done;
        if (settings_.incomeMode() != IncomeMode::Regular || !settings_.autoPayEnabled() ||
            !settings_.expectedPay()) {
            return done;
        }

        detail::Transaction tx(db_); // every missed payday, or none
        for (int guard = 0; guard < 24; ++guard) {
            // two years of missed paydays at most
            const auto period = current();
            if (!period || !period->expectedPayday) break;
            const Date due = *period->expectedPayday;
            if (due > today || due <= period->start) break;
            done.push_back(markPaid({.paidOn = due, .automatic = true}));
        }
        tx.commit();
        return done;
    }

    AutoCoverResult Periods::autoCoverIfNeeded(const Date &today) {
        AutoCoverResult result;
        if (!settings_.autoCoverEnabled() || !current()) return result;

        detail::Transaction tx(db_);
        const PeriodSummary s = summary(today);
        Money remaining = s.earnedRemaining();

        std::vector<EntryId> ids;
        if (remaining < 0) {
            // Newest spending first: it is what pushed earned below zero.
            // A fee line follows its entry: covering the entry from savings removes the fee too, so earned gets
            // back both (column 2). `total` counts only what is charged to savings (column 1).
            auto st = db_.prepare("SELECT id, amount, amount + COALESCE((SELECT f.amount FROM entries f "
                                  "WHERE f.fee_for = entries.id), 0) FROM entries "
                                  "WHERE funded_from = 0 AND kind != 3 AND fee_for IS NULL "
                                  "AND id NOT IN (SELECT entry_id FROM set_asides WHERE entry_id IS NOT NULL) "
                                  "AND date >= ? AND date <= ? ORDER BY date DESC, id DESC");
            st.bind(1, s.period.start.toString()).bind(2, today.toString());
            while (remaining < 0 && st.step()) {
                ids.push_back(st.integer(0));
                remaining += st.integer(2);
                result.total += st.integer(1);
            }
        }
        if (!ids.empty()) {
            Entries entries(db_);
            entries.coverFromSavings(ids);
            result.entries = static_cast<int>(ids.size());
            const Savings savings(db_);
            result.savingsAfter = savings.findPot(savings.mainPot())->balance;
            detail::writeLog(db_, LogKind::Savings, "Auto-cover: earned ran out, so " + std::to_string(result.entries) +
                                                        (result.entries == 1 ? " entry" : " entries") + " (KES " +
                                                        formatMoney(result.total) + ") moved to Main savings");
        }
        tx.commit();
        return result;
    }

    UndoPaidResult Periods::undoLastPaid(Mode mode) {
        detail::requireOwnTransactionForPreview(db_, mode);
        detail::Transaction tx(db_); // Preview: never committed, so everything below is rolled back

        const auto open = current();
        if (!open) throw Error("There is no open period.");
        {
            auto st = db_.prepare("SELECT paid_undoable FROM periods WHERE id = ?");
            st.bind(1, open->id);
            st.step();
            if (st.integer(0) == 0) {
                throw Error("There is no \"I got paid\" that Pesa can undo. Only the latest pay recorded by this "
                            "version of Pesa can be undone.");
            }
        }
        // The period that was closed is the one that ended on the day this one started.
        std::optional<Period> closing;
        {
            auto st = db_.prepare(std::string(kSelectPeriod) + "WHERE end_date = ? ORDER BY id DESC LIMIT 1");
            st.bind(1, open->start.toString());
            if (st.step()) closing = readPeriod(st);
        }
        if (!closing) throw Error("Could not find the period that was closed, so nothing was undone.");

        UndoPaidResult result;
        result.paidOn = open->start;
        result.periodStart = closing->start;
        const auto kind = [](LedgerKind k) { return static_cast<std::int64_t>(k); };

        { // what the pay added to earned
            auto st = db_.prepare("SELECT COALESCE(SUM(amount), 0) FROM income WHERE period_id = ? AND from_paid = 1");
            st.bind(1, open->id);
            st.step();
            result.payRemoved = st.integer(0);
        }
        { // the leftover that moved to savings (+), or the overspend taken from savings (-)
            auto st = db_.prepare("SELECT COALESCE(SUM(amount), 0) FROM ledger WHERE period_id = ? AND kind = ?");
            st.bind(1, closing->id).bind(2, kind(LedgerKind::PeriodRemainder));
            st.step();
            result.remainderReversed = st.integer(0);
        }

        // 1. "With my pay" money that went into pots, and the leftover line.
        db_.prepare("DELETE FROM ledger WHERE period_id = ? AND kind = ?")
                .bind(1, open->id).bind(2, kind(LedgerKind::AddedToSavings)).run();
        result.potLinesRemoved = db_.changes();
        db_.prepare("DELETE FROM ledger WHERE period_id = ? AND kind = ?")
                .bind(1, closing->id).bind(2, kind(LedgerKind::PeriodRemainder)).run();

        // 2. The "Overspent last period" entry, if carrying forward made one.
        {
            std::vector<EntryId> carried;
            auto st = db_.prepare("SELECT id FROM entries WHERE date = ? AND item_id IS NULL AND name = ?");
            st.bind(1, open->start.toString()).bind(2, "Overspent last period");
            while (st.step()) carried.push_back(st.integer(0));
            for (const EntryId id: carried) {
                detail::dropExpenseCover(db_, id);
                db_.prepare("DELETE FROM entries WHERE id = ?").bind(1, id).run();
            }
            result.carriedForwardRemoved = !carried.empty();
            if (!carried.empty()) detail::recalculateDay(db_, open->start);
        }

        // 3. The pay itself, then whatever you added since moves back to the reopened period.
        db_.prepare("DELETE FROM income WHERE period_id = ? AND from_paid = 1").bind(1, open->id).run();
        db_.prepare("UPDATE income SET period_id = ? WHERE period_id = ?").bind(1, closing->id).bind(2, open->id).run();
        result.addedSinceKept = db_.changes();
        db_.prepare("UPDATE ledger SET period_id = ? WHERE period_id = ?").bind(1, closing->id).bind(2, open->id).run();
        result.addedSinceKept += db_.changes();

        // 4. Remove the new period FIRST (only one period may be open), then reopen the old one.
        db_.prepare("DELETE FROM periods WHERE id = ?").bind(1, open->id).run();
        db_.prepare("UPDATE periods SET end_date = NULL, remainder = NULL WHERE id = ?").bind(1, closing->id).run();

        detail::writeLog(db_, LogKind::Pay, "Undid \"I got paid\" of " + result.paidOn.toString() +
                                            ": the period that started " + result.periodStart.toString() +
                                            " is open again");
        if (mode == Mode::Apply) tx.commit();
        return result;
    }

    PeriodMove Periods::movePeriodStart(const Date &newStart, const Date &today, Mode mode) {
        detail::requireOwnTransactionForPreview(db_, mode);
        detail::Transaction tx(db_); // Preview: never committed, so everything below is rolled back

        const Period cur = requireCurrent();
        if (newStart == cur.start) throw Error("The period already starts on " + newStart.toString() + ".");
        if (newStart > today) throw Error("A period cannot start in the future.");

        // The period that ended on the day this one started (none for the very first period).
        std::optional<Period> prev;
        {
            auto st = db_.prepare(std::string(kSelectPeriod) + "WHERE end_date = ?");
            st.bind(1, cur.start.toString());
            if (st.step()) prev = readPeriod(st);
        }
        if (prev && newStart <= prev->start) {
            throw Error("The earlier period started on " + prev->start.toString() + ", so pick a day after that.");
        }
        if (!prev && newStart > cur.start) {
            throw Error("Nothing comes before the first period, so it can only start earlier than " +
                        cur.start.toString() + ".");
        }

        PeriodMove result;
        result.oldStart = cur.start;
        result.newStart = newStart;

        // Entries belong to a period by their date, so they follow the new boundary by themselves. Count them.
        {
            const Date low = std::min(cur.start, newStart);
            const Date high = std::max(cur.start, newStart);
            auto st = db_.prepare("SELECT COUNT(*), COALESCE(SUM(amount), 0) FROM entries "
                                  "WHERE funded_from = 0 AND kind != 3 AND date >= ? AND date < ?");
            st.bind(1, low.toString()).bind(2, high.toString());
            st.step();
            result.entries = static_cast<int>(st.integer(0));
            result.entriesTotal = st.integer(1);
        }

        // Income lines are stored with a period, so they have to be sorted again. First the lines that sit on the
        // old start day (the pay, "with my pay" lines, a starting balance) move with the boundary ...
        db_.prepare("UPDATE income SET date = ?1 WHERE period_id = ?2 AND date = ?3")
                .bind(1, newStart.toString()).bind(2, cur.id).bind(3, cur.start.toString()).run();

        if (prev) {
            // ... then every line of the two periods goes to the one its date falls in. The CASE expression picks
            // the earlier period for dates before the boundary; the second condition skips lines that stay put.
            auto sort = db_.prepare(
                "UPDATE income SET period_id = CASE WHEN date < ?1 THEN ?2 ELSE ?3 END "
                "WHERE period_id IN (?2, ?3) AND period_id != CASE WHEN date < ?1 THEN ?2 ELSE ?3 END");
            sort.bind(1, newStart.toString()).bind(2, prev->id).bind(3, cur.id);
            sort.run();
            result.incomeLines = db_.changes();

            db_.prepare("UPDATE periods SET end_date = ? WHERE id = ?")
                    .bind(1, newStart.toString()).bind(2, prev->id).run();
        }
        db_.prepare("UPDATE periods SET start_date = ? WHERE id = ?")
                .bind(1, newStart.toString()).bind(2, cur.id).run();

        if (prev) {
            // The earlier period ended on a different day, so its leftover changes. Whatever closing it did
            // (money into a pot, a shortfall taken from savings, a shortfall carried forward) is undone and redone.
            const Money oldRemainder = prev->remainder.value_or(0);
            const Money newRemainder = incomeOf(db_, prev->id) - spent(db_, FundedFrom::Earned, prev->start, newStart);

            std::optional<PotId> leftoverPot; // where a positive leftover went
            bool tookFromSavings = false;
            {
                auto st = db_.prepare("SELECT pot_id, amount FROM ledger WHERE period_id = ? AND kind = ?");
                st.bind(1, prev->id).bind(2, static_cast<std::int64_t>(LedgerKind::PeriodRemainder));
                while (st.step()) {
                    if (st.integer(1) > 0) leftoverPot = st.integer(0);
                    else tookFromSavings = true;
                }
            }
            std::vector<EntryId> carried; // "Overspent last period" entries, dated on the old start
            {
                auto st = db_.prepare("SELECT id FROM entries WHERE date = ? AND item_id IS NULL "
                                      "AND name = 'Overspent last period'");
                st.bind(1, cur.start.toString());
                while (st.step()) carried.push_back(st.integer(0));
            }

            db_.prepare("DELETE FROM ledger WHERE period_id = ? AND kind = ?")
                    .bind(1, prev->id).bind(2, static_cast<std::int64_t>(LedgerKind::PeriodRemainder)).run();
            for (const EntryId id: carried) {
                detail::dropExpenseCover(db_, id);
                db_.prepare("DELETE FROM entries WHERE id = ?").bind(1, id).run();
            }
            if (!carried.empty()) detail::recalculateDay(db_, cur.start);

            if (newRemainder > 0) {
                const PotId pot = leftoverPot.value_or(detail::mainPotId(db_));
                detail::insertLedger(db_, newStart, pot, newRemainder, LedgerKind::PeriodRemainder,
                                     "Paid on " + newStart.toString(), prev->id);
            } else if (newRemainder < 0) {
                // Keep the way this period was settled when it closed; if nothing was done, use today's setting.
                const ShortfallPolicy policy = tookFromSavings ? ShortfallPolicy::TakeFromSavings
                                               : !carried.empty() ? ShortfallPolicy::CarryForward
                                               : oldRemainder < 0 ? ShortfallPolicy::Record
                                                                  : settings_.shortfallPolicy();
                if (policy == ShortfallPolicy::TakeFromSavings) {
                    detail::insertLedger(db_, newStart, detail::mainPotId(db_), newRemainder,
                                         LedgerKind::PeriodRemainder,
                                         "Overspent in the period that started " + prev->start.toString(), prev->id);
                } else if (policy == ShortfallPolicy::CarryForward) {
                    Entries entries(db_);
                    entries.addOneOff(newStart, "Overspent last period", -newRemainder);
                }
            }
            db_.prepare("UPDATE periods SET remainder = ? WHERE id = ?").bind(1, newRemainder).bind(2, prev->id).run();
            result.earlierBefore = oldRemainder;
            result.earlierAfter = newRemainder;
        }

        detail::writeLog(db_, LogKind::Pay, "Period start moved from " + cur.start.toString() + " to " +
                                            newStart.toString() + ": " + std::to_string(result.entries) +
                                            (result.entries == 1 ? " entry" : " entries") + " and " +
                                            std::to_string(result.incomeLines) +
                                            (result.incomeLines == 1 ? " income line" : " income lines") +
                                            " changed period");
        if (mode == Mode::Apply) tx.commit();
        return result;
    }

    void Periods::delayPayday(const Date &newPayday, const Date &today) {
        if (settings_.incomeMode() != IncomeMode::Regular) {
            throw Error("Your income is irregular, so there is no payday to delay.");
        }
        const Period period = requireCurrent();
        if (newPayday <= today) throw Error("Pick a payday after today. If the pay arrived, use 'paid'.");
        if (newPayday <= period.start) throw Error("The payday must be after " + period.start.toString() + ".");
        detail::Transaction tx(db_);
        setExpectedPayday(newPayday);
        detail::writeLog(db_, LogKind::Pay, "Salary delayed: expected payday moved from " +
                                            period.expectedPayday.value_or(newPayday).toString() + " to " +
                                            newPayday.toString());
        tx.commit();
    }
} // namespace pesa