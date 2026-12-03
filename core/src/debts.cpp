//
// Created by lee on 12/3/26.
//
// FTracker/core/src/debts.cpp
#include <pesa/debts.h>

#include <pesa/entries.h>
#include <pesa/savings.h>

#include "db.h"
#include "log_sql.h"
#include "money_sql.h"
#include "util.h"

#include <algorithm>
#include <utility>

namespace pesa {

namespace {

constexpr const char* kSelectDebt =
    "SELECT d.id, d.direction, d.who, d.total_amount, d.paid_amount, d.usual_payment, d.frequency, "
    "d.next_due, d.snoozed_on, d.default_pot_id, p.name, d.status, d.created_on "
    "FROM debts d LEFT JOIN pots p ON p.id = d.default_pot_id ";

Debt readDebt(const detail::Statement& st) {
    Debt d;
    d.id        = st.integer(0);
    d.direction = static_cast<DebtDirection>(st.integer(1));
    d.who       = st.text(2);
    d.total     = st.integer(3);
    d.paid      = st.integer(4);
    if (!st.isNull(5)) d.usualPayment = st.integer(5);
    d.frequency = static_cast<Frequency>(st.integer(6));
    if (!st.isNull(7)) d.nextDue   = Date::parse(st.text(7));
    if (!st.isNull(8)) d.snoozedOn = Date::parse(st.text(8));
    if (!st.isNull(9)) d.defaultPot = st.integer(9);
    d.defaultPotName = st.isNull(9) ? "Earned" : st.text(10);
    d.status    = static_cast<DebtStatus>(st.integer(11));
    d.createdOn = Date::parse(st.text(12));
    return d;
}

std::string noDebt(DebtId id) { return "No debt with id " + std::to_string(id) + "."; }

std::string kes(Money amount) { return "KES " + formatMoney(amount); }

void bindOptionalDate(detail::Statement& st, int index, const std::optional<Date>& date) {
    if (date) st.bind(index, date->toString()); else st.bindNull(index);
}

void bindOptionalInt(detail::Statement& st, int index, const std::optional<std::int64_t>& value) {
    if (value) st.bind(index, *value); else st.bindNull(index);
}

// Same idea as in income.cpp: keep the usual day of the month, and step on until the date is after
// `today`, so a late payment never leaves the next date in the past.
Date nextDueAfter(const Date& expected, Frequency frequency, const Date& today) {
    int step = 0;
    switch (frequency) {
        case Frequency::Monthly:   step = 1;  break;
        case Frequency::Quarterly: step = 3;  break;
        case Frequency::Yearly:    step = 12; break;
        case Frequency::OneOff:
        case Frequency::WithPay:   break;
    }
    if (step <= 0) throw Error("That debt does not repeat.");
    Date next = expected.addMonths(step);
    while (next <= today) next = next.addMonths(step);
    return next;
}

PeriodId openPeriod(detail::Database& db) {
    auto st = db.prepare("SELECT id FROM periods WHERE end_date IS NULL");
    if (!st.step()) throw Error("There is no open period. Run 'setup' first.");
    return st.integer(0);
}

// kEarnedPot means "earned", the same as no pot at all.
std::optional<PotId> normalisePot(std::optional<PotId> pot) {
    if (pot && *pot == kEarnedPot) return std::nullopt;
    return pot;
}

// Where a payment goes: the pot you named, else the debt's own pot, else earned.
std::optional<PotId> placeFor(const Debt& debt, std::optional<PotId> chosen) {
    if (chosen) return normalisePot(chosen);
    return debt.defaultPot;
}

// Money arrives: into this period's earned (a line of income) or into a pot (a ledger line).
// Returns the name of the place it went to.
std::string moneyIn(detail::Database& db, const Date& date, std::optional<PotId> pot,
                    std::string_view label, Money amount) {
    if (pot) {
        const std::string name = detail::requirePot(db, *pot);
        detail::insertLedger(db, date, *pot, amount, LedgerKind::DebtIn, label);
        return name;
    }
    detail::insertIncome(db, openPeriod(db), date, label, amount);
    return "Earned";
}

// Money leaves: from earned (a one-off entry that day) or from a pot (a ledger line).
std::string moneyOut(detail::Database& db, const Date& date, std::optional<PotId> pot,
                     std::string_view label, Money amount) {
    if (pot) {
        const std::string name = detail::requirePot(db, *pot);
        detail::insertLedger(db, date, *pot, -amount, LedgerKind::DebtOut, label);
        return name;
    }
    Entries entries(db);
    entries.addOneOff(date, label, amount);
    return "Earned";
}

struct Applied {
    Money               left = 0;
    bool                settled = false;
    std::optional<Date> nextDue;
};

// Writes one payment into the history and moves the debt on: more paid, maybe settled, next date.
Applied recordPayment(detail::Database& db, const Debt& debt, Money amount, std::optional<PotId> pot,
                      const Date& today, std::string_view note) {
    // pot_id may be NULL (earned), so the statement is built step by step.
    auto insert = db.prepare("INSERT INTO debt_payments(debt_id, date, amount, pot_id, note) VALUES (?, ?, ?, ?, ?)");
    insert.bind(1, debt.id).bind(2, today.toString()).bind(3, amount).bind(5, note);
    bindOptionalInt(insert, 4, pot);
    insert.run();

    Applied out;
    const Money paid = debt.paid + amount;
    out.left = debt.total - paid;
    out.settled = out.left == 0;

    if (!out.settled && debt.nextDue && debt.frequency != Frequency::OneOff) {
        out.nextDue = nextDueAfter(*debt.nextDue, debt.frequency, today);   // the plan repeats
    }   // a one-off date has done its job; a settled debt needs no date

    auto update = db.prepare("UPDATE debts SET paid_amount = ?, status = ?, next_due = ?, snoozed_on = NULL WHERE id = ?");
    update.bind(1, paid).bind(2, static_cast<std::int64_t>(out.settled ? DebtStatus::Settled : DebtStatus::Active));
    bindOptionalDate(update, 3, out.nextDue);
    update.bind(4, debt.id);
    update.run();
    return out;
}

// Loads a debt that can take a payment: it exists, is not deleted, is not settled, goes the right way.
Debt requireOpenDebt(const Debts& debts, DebtId id, DebtDirection direction) {
    const auto debt = debts.find(id);
    if (!debt) throw Error(noDebt(id));
    if (debt->direction != direction) {
        throw Error(direction == DebtDirection::OwedToYou
                        ? "'" + debt->who + "' is a debt you owe. Use 'debt pay' for it."
                        : "'" + debt->who + "' is a debt owed to you. Use 'debt got' for it.");
    }
    if (debt->isSettled()) throw Error("'" + debt->who + "' is already settled.");
    return *debt;
}

// The amount a payment is for: what was typed, else the usual payment, else everything that is left.
Money paymentAmount(const Debt& debt, std::optional<Money> typed) {
    const Money left = debt.balanceLeft();
    const Money amount = typed.value_or(std::min(debt.usualPayment.value_or(left), left));
    detail::requirePositive(amount);
    if (amount > left) {
        throw Error("Only " + kes(left) + " is left on '" + debt.who + "'. Pay that or less.");
    }
    return amount;
}

} // namespace

// ---------------- creating ----------------

DebtId Debts::add(const NewDebt& debt, const Date& today) {
    const std::string who = detail::cleanName(debt.who, "Say who the debt is with.");
    detail::requirePositive(debt.total);
    if (debt.usualPayment) detail::requirePositive(*debt.usualPayment);
    if (debt.frequency == Frequency::WithPay) throw Error("A debt cannot come 'with my pay'. Use once, monthly, 3months or yearly.");
    const std::optional<PotId> pot = normalisePot(debt.defaultPot);

    detail::Transaction tx(db_);   // the debt and the money it moves are saved together, or not at all
    if (pot) detail::requirePot(db_, *pot);

    auto insert = db_.prepare(
        "INSERT INTO debts(direction, who, total_amount, usual_payment, frequency, next_due, default_pot_id, created_on) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    insert.bind(1, static_cast<std::int64_t>(debt.direction)).bind(2, who).bind(3, debt.total);
    bindOptionalInt(insert, 4, debt.usualPayment);
    insert.bind(5, static_cast<std::int64_t>(debt.frequency));
    bindOptionalDate(insert, 6, debt.nextDue);
    bindOptionalInt(insert, 7, pot);
    insert.bind(8, today.toString());
    insert.run();
    const DebtId id = db_.lastInsertId();   // read it straight after the INSERT

    const bool owedToYou = debt.direction == DebtDirection::OwedToYou;
    std::string moved;
    if (debt.moveMoneyNow) {
        if (owedToYou) moved = ". Lent today: " + kes(debt.total) + " taken from " +
                               moneyOut(db_, today, pot, "Lent to " + who, debt.total);
        else           moved = ". Received today: " + kes(debt.total) + " added to " +
                               moneyIn(db_, today, pot, "Borrowed from " + who, debt.total);
    }
    detail::writeLog(db_, LogKind::Pay, std::string(owedToYou ? "Owed to you: " : "You owe: ") + who + ", " +
                                            kes(debt.total) + moved);
    tx.commit();
    return id;
}

// ---------------- payments ----------------

DebtPaid Debts::received(DebtId id, std::optional<Money> amountTyped, std::optional<PotId> pot, const Date& today) {
    detail::Transaction tx(db_);
    const Debt debt = requireOpenDebt(*this, id, DebtDirection::OwedToYou);
    const Money amount = paymentAmount(debt, amountTyped);
    const std::optional<PotId> place = placeFor(debt, pot);

    const std::string where = moneyIn(db_, today, place, "Payment from " + debt.who, amount);
    const Applied done = recordPayment(db_, debt, amount, place, today, "");
    detail::writeLog(db_, LogKind::Pay, debt.who + " paid back " + kes(amount) + " into " + where + ". " +
                                            (done.settled ? "Settled." : kes(done.left) + " still owed."));
    tx.commit();
    return DebtPaid{debt.who, amount, where, done.left, done.settled, done.nextDue};
}

DebtPaid Debts::pay(DebtId id, std::optional<Money> amountTyped, std::optional<PotId> pot, const Date& today) {
    detail::Transaction tx(db_);
    const Debt debt = requireOpenDebt(*this, id, DebtDirection::YouOwe);
    const Money amount = paymentAmount(debt, amountTyped);
    const std::optional<PotId> place = placeFor(debt, pot);

    const std::string where = moneyOut(db_, today, place, "Payment to " + debt.who, amount);
    const Applied done = recordPayment(db_, debt, amount, place, today, "");
    detail::writeLog(db_, LogKind::Pay, "Paid " + debt.who + " " + kes(amount) + " from " + where + ". " +
                                            (done.settled ? "Settled." : kes(done.left) + " still to pay."));
    tx.commit();
    return DebtPaid{debt.who, amount, where, done.left, done.settled, done.nextDue};
}

PassThroughResult Debts::passThrough(DebtId owedToYou, DebtId youOwe, Money received,
                                     std::optional<Money> routedTyped, std::optional<PotId> remainderPot,
                                     const Date& today) {
    detail::requirePositive(received);
    detail::Transaction tx(db_);
    const Debt from = requireOpenDebt(*this, owedToYou, DebtDirection::OwedToYou);
    const Debt to   = requireOpenDebt(*this, youOwe, DebtDirection::YouOwe);

    if (received > from.balanceLeft()) {
        throw Error("'" + from.who + "' only owes you " + kes(from.balanceLeft()) + ".");
    }
    const Money routed = routedTyped.value_or(std::min(received, to.balanceLeft()));
    detail::requirePositive(routed);
    if (routed > received) throw Error("You cannot pass on more than the " + kes(received) + " that arrived.");
    if (routed > to.balanceLeft()) {
        throw Error("Only " + kes(to.balanceLeft()) + " is left on '" + to.who + "'.");
    }
    const Money remainder = received - routed;

    PassThroughResult result;
    result.from = from.who;
    result.to = to.who;
    result.received = received;
    result.routed = routed;
    result.remainder = remainder;

    // The routed part never touches earned or a pot: it goes straight from one debt to the other.
    // Only what you keep is real money arriving.
    if (remainder > 0) {
        result.remainderGoesTo = moneyIn(db_, today, normalisePot(remainderPot), "Remainder of " + from.who + "'s payment",
                                         remainder);
    }
    const Applied fromDone = recordPayment(db_, from, received, std::nullopt, today, "passed on to " + to.who);
    const Applied toDone   = recordPayment(db_, to, routed, std::nullopt, today, "from " + from.who + "'s payment");
    result.fromSettled = fromDone.settled;
    result.toSettled = toDone.settled;

    detail::writeLog(db_, LogKind::Pay, from.who + " paid " + kes(received) + ", and " + kes(routed) + " went on to " +
                                            to.who + (remainder > 0 ? "; " + kes(remainder) + " kept in " + result.remainderGoesTo : ""));
    tx.commit();
    return result;
}

// ---------------- the plan: skip, not yet, remove ----------------

Date Debts::skip(DebtId id, const Date& today) {
    detail::Transaction tx(db_);
    const auto debt = find(id);
    if (!debt) throw Error(noDebt(id));
    if (debt->isSettled()) throw Error("'" + debt->who + "' is already settled.");
    if (debt->frequency == Frequency::OneOff) {
        throw Error("Skipping is for payments that repeat. Use 'debt delete' if you no longer expect it.");
    }
    if (!debt->nextDue) throw Error("No payment is expected from '" + debt->who + "', so there is nothing to skip.");

    const Date next = nextDueAfter(*debt->nextDue, debt->frequency, today);
    db_.prepare("UPDATE debts SET next_due = ?, snoozed_on = NULL WHERE id = ?")
        .bind(1, next.toString()).bind(2, id).run();
    detail::writeLog(db_, LogKind::Pay, "Skipped the payment with " + debt->who + " this time; next expected " + next.toString());
    tx.commit();
    return next;
}

void Debts::notYet(DebtId id, const Date& today) {
    db_.prepare("UPDATE debts SET snoozed_on = ? WHERE id = ? AND is_deleted = 0")
        .bind(1, today.toString()).bind(2, id).run();
    if (db_.changes() == 0) throw Error(noDebt(id));
}

void Debts::remove(DebtId id) {
    db_.prepare("UPDATE debts SET is_deleted = 1 WHERE id = ? AND is_deleted = 0").bind(1, id).run();
    if (db_.changes() == 0) throw Error(noDebt(id));
}

// ---------------- reading ----------------

std::optional<Debt> Debts::find(DebtId id) const {
    auto st = db_.prepare(std::string(kSelectDebt) + "WHERE d.id = ? AND d.is_deleted = 0");
    st.bind(1, id);
    if (!st.step()) return std::nullopt;
    return readDebt(st);
}

std::vector<Debt> Debts::list(DebtFilter filter) const {
    std::string sql = std::string(kSelectDebt) + "WHERE d.is_deleted = 0 ";
    if (filter == DebtFilter::Active)  sql += "AND d.status = 0 ";
    if (filter == DebtFilter::Settled) sql += "AND d.status = 1 ";
    sql += "ORDER BY d.status, d.direction, d.next_due IS NULL, d.next_due, d.id";

    auto st = db_.prepare(sql);
    std::vector<Debt> out;
    while (st.step()) out.push_back(readDebt(st));
    return out;
}

std::vector<Debt> Debts::due(const Date& today) const {
    auto st = db_.prepare(std::string(kSelectDebt) +
                          "WHERE d.is_deleted = 0 AND d.status = 0 AND d.next_due IS NOT NULL "
                          "AND d.next_due <= ?1 AND (d.snoozed_on IS NULL OR d.snoozed_on < ?1) "
                          "ORDER BY d.next_due, d.id");
    st.bind(1, today.toString());
    std::vector<Debt> out;
    while (st.step()) out.push_back(readDebt(st));
    return out;
}

std::vector<DebtPayment> Debts::payments(DebtId id) const {
    auto st = db_.prepare("SELECT x.id, x.debt_id, x.date, x.amount, x.pot_id, p.name, x.note "
                          "FROM debt_payments x LEFT JOIN pots p ON p.id = x.pot_id "
                          "WHERE x.debt_id = ? ORDER BY x.date, x.id");
    st.bind(1, id);
    std::vector<DebtPayment> out;
    while (st.step()) {
        DebtPayment p;
        p.id     = st.integer(0);
        p.debtId = st.integer(1);
        p.date   = Date::parse(st.text(2));
        p.amount = st.integer(3);
        if (!st.isNull(4)) p.potId = st.integer(4);
        p.potName = st.isNull(4) ? "Earned" : st.text(5);
        p.note   = st.text(6);
        out.push_back(std::move(p));
    }
    return out;
}

DebtPosition Debts::position() const {
    auto st = db_.prepare(
        "SELECT COALESCE(SUM(CASE WHEN direction = 0 THEN total_amount - paid_amount END), 0), "
        "       COALESCE(SUM(CASE WHEN direction = 1 THEN total_amount - paid_amount END), 0) "
        "FROM debts WHERE is_deleted = 0 AND status = 0");
    st.step();
    return DebtPosition{st.integer(0), st.integer(1)};
}

} // namespace pesa