//
// Created by lee on 12/10/26.
//

// FTracker/core/src/wallet_sql.h
// (PRIVATE) SQL shared by Wallets and Entries: finding wallets, their balances, and the fee line of an entry.
#pragma once

#include <pesa/wallets.h>

#include "db.h"

#include <string>

namespace pesa::detail {
    // The wallet that is used when you do not name one.
    PotId defaultWalletId(Database &db);

    // Throws unless `id` is an earned wallet (a savings pot is refused). Returns its name.
    std::string requireWallet(Database &db, PotId id);

    // The fee setup stored on a wallet.
    FeeSchedule loadFee(Database &db, PotId wallet);

    // What is left in a wallet this period: income into it minus earned entries paid from it, up to `today`.
    Money walletBalance(Database &db, PotId wallet, const Date &today);

    // Makes the fee line of one entry match the entry, the same way syncExpenseCover does for savings:
    // the old fee line is removed, and a new one is added when the entry is paid from a wallet that charges.
    // Returns the fee (0 = none). Entries a rule posted never get a fee, and a fee never gets a fee.
    Money syncFee(Database &db, EntryId entry);
} // namespace pesa::detail