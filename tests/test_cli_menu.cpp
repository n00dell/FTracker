//
// Created by lee on 12/11/26.
//
// FTracker/tests/test_cli_menu.cpp
// The grouped menu: navigation, the pause after readouts, shortcuts, and typed commands inside it.
#include <doctest/doctest.h>

#include <cli/commands.h>

#include <sstream>

namespace {
    // A pretend terminal: `input` is every line the person types, in order.
    struct Session {
        pesa::Pesa app{":memory:"};
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        cli::Console io;
        cli::Context ctx;

        explicit Session(const std::string &input = "") : in(input), io(in, out, err, false), ctx{app, io} {
            app.completeSetup({.mode = pesa::IncomeMode::Irregular, .startingBalance = 10000}, pesa::Date::today());
        }

        int run(const std::string &line) { return cli::runGuarded(ctx, cli::splitLine(line)); }
        [[nodiscard]] std::string output() const { return out.str(); }
        [[nodiscard]] std::string errors() const { return err.str(); }
    };

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

    std::size_t count(const std::string &text, const std::string &part) {
        std::size_t n = 0;
        for (auto pos = text.find(part); pos != std::string::npos; pos = text.find(part, pos + part.size())) ++n;
        return n;
    }

    const std::string kPause = "[Enter] menu \xC2\xB7 [r] refresh \xC2\xB7 [<] back \xC2\xB7 [q] leave menu (or type a command): ";
} // namespace

TEST_CASE("the main menu has six groups with the commands they hold") {
    Session s("q\n");
    CHECK(s.run("menu") == 0);
    const auto text = s.output();
    CHECK(contains(text, "1) Today & entries"));
    CHECK(contains(text, "2) Status, pay & periods"));
    CHECK(contains(text, "3) Savings, wallets & fees"));
    CHECK(contains(text, "4) Goals, funds & debts"));
    CHECK(contains(text, "5) Catalog, rules & skips"));
    CHECK(contains(text, "6) Log, backups & settings"));
    CHECK_FALSE(contains(text, "7) "));
    CHECK(contains(text, "[day, entry]"));
}

TEST_CASE("choosing a group shows its items, each with a command hint") {
    Session s("1\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Where I stand") == false);       // that belongs to group 2
    CHECK(contains(s.output(), "See today"));
    CHECK(contains(s.output(), "[day]"));
    CHECK(contains(s.output(), "[day <date>]"));
    CHECK(contains(s.output(), "[entry oneoff]"));

    Session two("2\nq\n");
    two.run("menu");
    const auto text = two.output();
    const auto start = text.find("Where I stand");
    REQUIRE(start != std::string::npos);
    const auto line = text.substr(start, text.find('\n', start) - start);
    CHECK(contains(line, "[status]"));
}

TEST_CASE("hints are dim only when the terminal supports colour") {
    Session plain("q\n");
    plain.run("menu");
    CHECK_FALSE(contains(plain.output(), "\x1b"));

    pesa::Pesa app{":memory:"};
    std::istringstream in("q\n");
    std::ostringstream out, err;
    cli::Console io(in, out, err, true);
    cli::Context ctx{app, io};
    CHECK(cli::runGuarded(ctx, cli::Args{"menu"}) == 0);
    CHECK(contains(out.str(), "\x1b[2m[day, entry]\x1b[0m"));
}

TEST_CASE("a readout is followed by one prompt, not by the menu again") {
    Session s("1\n1\nq\n");                                       // group 1, "See today", then q
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "No entries."));
    CHECK(contains(s.output(), kPause));
    CHECK(count(s.output(), "See another day") == 1);             // the submenu was NOT reprinted under the readout
    CHECK(count(s.output(), "Main menu") == 1);
}

TEST_CASE("Enter after a readout shows the submenu again") {
    Session s("1\n1\n\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(count(s.output(), "See another day") == 2);
}

TEST_CASE("r runs the same readout again") {
    Session s("1\n1\nr\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(count(s.output(), "No entries.") == 2);
}

TEST_CASE("< goes up one level, and at the top level it leaves") {
    Session s("1\n1\n<\nq\n");                                    // readout, up to the top menu, then leave
    CHECK(s.run("menu") == 0);
    CHECK(count(s.output(), "Main menu") == 2);

    Session top("<\n");
    CHECK(top.run("menu") == 0);
    CHECK(count(top.output(), "Main menu") == 1);

    Session sub("1\n<\nq\n");                                     // < at a submenu also goes up
    CHECK(sub.run("menu") == 0);
    CHECK(count(sub.output(), "Main menu") == 2);
}

TEST_CASE("q leaves the menu and the shell carries on") {
    Session s("menu\n1\n1\nq\ncategory add Food\nexit\n");
    CHECK(cli::runShell(s.ctx) == 0);
    CHECK(s.app.categories().list().size() == 2);                 // Misc and Food: the line after the menu ran
    CHECK(count(s.output(), "pesa> ") >= 3);
}

TEST_CASE("the end of the input leaves the menu cleanly") {
    Session s("");
    CHECK(s.run("menu") == 0);
}

TEST_CASE("menu <section> jumps straight to a group, by name, by a word in it, or by number") {
    Session a("q\n");
    CHECK(a.run("menu savings") == 0);
    CHECK(contains(a.output(), "Savings, wallets & fees"));
    CHECK(contains(a.output(), "Savings pots"));
    CHECK_FALSE(contains(a.output(), "Main menu"));

    Session b("q\n");
    CHECK(b.run("menu rules") == 0);                              // rules live in group 5
    CHECK(contains(b.output(), "Catalog, rules & skips"));
    CHECK(contains(b.output(), "List rules"));

    Session c("q\n");
    CHECK(c.run("menu 3") == 0);
    CHECK(contains(c.output(), "Savings, wallets & fees"));

    Session d("<\n");                                             // no top menu was visited: < leaves
    CHECK(d.run("menu debts") == 0);
    CHECK(contains(d.output(), "Goals, funds & debts"));
    CHECK_FALSE(contains(d.output(), "Main menu"));

    Session e;
    CHECK(e.run("menu nonsense") == 1);
    CHECK(contains(e.errors(), "No menu section"));
    CHECK(e.run("menu savings extra") == 2);
}

TEST_CASE("a guided action asks its questions, prints the key figure, and returns to the submenu") {
    Session s("3\n3\n500\nq\n");                                  // Savings > Add to savings > 500 > leave
    CHECK(s.run("menu") == 0);
    CHECK(s.app.savings().total() == 500);
    CHECK(contains(s.output(), "Earned remaining: 10,000 \xC2\xB7 Savings: 500"));
    CHECK(count(s.output(), "Add to savings") == 2);              // the submenu came back after the action

    Session oneoff("1\n4\ntoday\nLunch\n250\n\n\nq\n");           // Today > Add a one-off: date, name, amount, save, no more
    CHECK(oneoff.run("menu") == 0);
    CHECK(oneoff.app.days().view(pesa::Date::today()).entries.size() == 1);
    CHECK(contains(oneoff.output(), "Earned remaining: 9,750"));
}

TEST_CASE("q inside a guided action cancels it, prints no figure, and stays in the submenu") {
    Session s("3\n3\nq\nq\n");                                    // the first q cancels the question, the second leaves
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Cancelled."));
    CHECK_FALSE(contains(s.output(), "Earned remaining:"));
    CHECK(s.app.savings().total() == 0);
}

TEST_CASE("an item with an extra question asks it first, and Enter takes the default") {
    Session s("1\n2\n\nq\n");                                     // Today > See another day > Enter = today > leave
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), pesa::Date::today().toString()));
    CHECK(contains(s.output(), "No entries."));
    CHECK(contains(s.output(), kPause));
}

TEST_CASE("a command typed at the main menu runs, with no 'invalid number' complaint") {
    Session s("day tomorrow\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), pesa::Date::today().nextDay().toString()));
    CHECK_FALSE(contains(s.output(), "Please enter a number"));
    CHECK(contains(s.output(), kPause));                          // its output is not buried either

    Session unknown("bogus\nq\n");
    CHECK(unknown.run("menu") == 0);
    CHECK(contains(unknown.errors(), "Unknown command"));
    CHECK_FALSE(contains(unknown.output(), "Please enter a number"));
}

TEST_CASE("a command typed inside a submenu runs, and a half-typed one asks for the rest") {
    Session full("1\nentry oneoff today 300 Snacks\n\nq\n");      // run it, Enter at the pause, leave
    CHECK(full.run("menu") == 0);
    const auto entries = full.app.days().view(pesa::Date::today()).entries;
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].amount == 300);
    CHECK(count(full.output(), "See another day") == 2);          // back in the submenu after Enter

    Session partial("1\nentry oneoff\ntoday\nGift\n100\n\n\n\nq\n");   // the questions come from the existing command
    CHECK(partial.run("menu") == 0);
    REQUIRE(partial.app.days().view(pesa::Date::today()).entries.size() == 1);
    CHECK(partial.app.days().view(pesa::Date::today()).entries[0].name == "Gift");
}

TEST_CASE("r repeats a typed readout but never a typed change") {
    Session read("status\nr\nq\n");
    CHECK(read.run("menu") == 0);
    CHECK(count(read.output(), "Period since") == 2);

    Session write("1\nentry oneoff today 300 Snacks\nr\nq\n");
    CHECK(write.run("menu") == 0);
    CHECK(write.app.days().view(pesa::Date::today()).entries.size() == 1);   // not added twice
    CHECK(contains(write.output(), "Nothing to refresh"));
}

TEST_CASE("< after a typed command goes up a level, and menu inside the menu is refused") {
    Session s("1\nstatus\n<\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(count(s.output(), "Main menu") == 2);

    Session nested("menu\nq\n");
    CHECK(nested.run("menu") == 0);
    CHECK(contains(nested.output(), "already in the menu"));
}

TEST_CASE("a number out of range is explained at both levels") {
    Session s("9\n1\n99\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Please enter a number from 1 to 6"));
    CHECK(contains(s.output(), "Please enter a number from 1 to 8"));
}
// ---------------- two-stage wizards, "Add another?", and the menu's next-step shortcuts ----------------

TEST_CASE("guided goal add reads ~20000 and 'estimate 20000' as an estimate, and 20000 as exact") {
    Session tilde("~20000\nPC build\n\n\n");                      // price, name, Enter = save, Enter = no more
    CHECK(tilde.run("goal add") == 0);
    REQUIRE(tilde.app.goals().find(1).has_value());
    CHECK(tilde.app.goals().find(1)->amount == 20000);
    CHECK(tilde.app.goals().find(1)->isEstimate);

    Session word("estimate 20,000\nPC build\n\n\n");
    CHECK(word.run("goal add") == 0);
    CHECK(word.app.goals().find(1)->isEstimate);

    Session exact("20000\nPC build\n\n\n");
    CHECK(exact.run("goal add") == 0);
    CHECK_FALSE(exact.app.goals().find(1)->isEstimate);
    CHECK(contains(exact.output(), "Configure extras? [pot: none, priority: 10, expiry: none, from: earned] (y / Enter to save): "));

    Session bad("~abc\n0\n500\nTent\n\n\n");                      // bad prices are explained and asked again
    CHECK(bad.run("goal add") == 0);
    CHECK(bad.app.goals().find(1)->amount == 500);
}

TEST_CASE("Add another? repeats goal add and carries the pot, the source and the next priority") {
    Session s("1000\nGPU\ny\n2\n5\n\n\n\ny\n500\nRAM\n\n\n");
    // GPU: extras yes -> pot 2 (Trip), priority 5, no expiry, not a gift, not automatic. Another: yes. RAM: Enter, Enter.
    s.app.savings().addPot("Trip");
    CHECK(s.run("goal add") == 0);
    const auto gpu = s.app.goals().find(1);
    const auto ram = s.app.goals().find(2);
    REQUIRE(gpu.has_value());
    REQUIRE(ram.has_value());
    CHECK(gpu->priority == 5);
    const auto trip = s.app.savings().pots()[1].id;
    CHECK(gpu->potId == trip);
    CHECK(ram->potId == trip);                                        // sticky pot
    CHECK(ram->fundedFrom == pesa::FundedFrom::Savings);           // sticky source
    CHECK(ram->priority == 15);                                    // auto-incremented
    CHECK(ram->name == "RAM");
    CHECK(count(s.output(), "Price (KES") == 2);                    // only the basics were asked the second time
    CHECK(count(s.output(), "Save it in which pot") == 1);
}

TEST_CASE("leaving an Add another? round is a normal finish") {
    Session s("1000\nGPU\n\ny\n\n");                                // save, another: yes, then a blank price
    CHECK(s.run("goal add") == 0);
    CHECK(s.app.goals().list().size() == 1);
    Session none("1000\nGPU\n");                                    // the input ends at the extras question: nothing saved
    CHECK(none.run("goal add") == 1);
    CHECK(none.app.goals().list().empty());
}

TEST_CASE("Add another? repeats entries with the same date and wallet, and items with the same category") {
    Session e("today\nLunch\n250\ny\n\n\n2\n\ny\nFuel\n100\n\n\n");
    e.app.wallets().add("M-Pesa", pesa::FeeSchedule::mpesaSendMoney());
    CHECK(e.run("entry oneoff") == 0);
    int spent = 0;
    for (const auto &entry: e.app.days().view(pesa::Date::today()).entries) {
        if (entry.isFee()) continue;
        ++spent;
        CHECK(entry.potName == "M-Pesa");                           // the wallet stuck
    }
    CHECK(spent == 2);
    CHECK(count(e.output(), "Date (today") == 2);                   // first round: basics + extras. The repeat asked none

    Session i("1\nMilk\n60\n\ny\nBread\n55\n\n\n");
    i.app.categories().add("Food");
    CHECK(i.run("item add") == 0);
    const auto items = i.app.items().list();
    REQUIRE(items.size() == 2);
    CHECK(items[1].categoryName == "Food");
    CHECK(count(i.output(), "Which category") == 1);                // the category stuck

    Session f("100,000\nPC\n\ny\n50,000\nLaptop\n\n\n");
    CHECK(f.run("fund add") == 0);
    CHECK(f.app.goals().funds().size() == 2);
}

TEST_CASE("the new menu items are where they belong, and run") {
    Session two("2\nq\n");
    two.run("menu");
    CHECK(contains(two.output(), "Report  "));
    CHECK(contains(two.output(), "[report target ...]"));
    Session three("3\nq\n");
    three.run("menu");
    for (const char *label: {"Set money aside", "New or close savings pot", "Wallets & balances",
                             "Add wallet, set default, or edit tariff", "Wallet-to-wallet links & transfers"}) {
        CHECK(contains(three.output(), label));
    }
    CHECK(contains(three.output(), "[savings aside]"));
    CHECK(contains(three.output(), "[wallet list]"));
    Session four("4\nq\n");
    four.run("menu");
    for (const char *label: {"Goal waterfall & deadlines", "Set money aside for a goal", "Edit, buy, or delete a goal"}) {
        CHECK(contains(four.output(), label));
    }
    CHECK(contains(four.output(), "[goal waterfall]"));
    CHECK(contains(four.output(), "[goal fund]"));
    Session six("6\nq\n");
    six.run("menu");
    CHECK(contains(six.output(), "Backups & CSV export"));

    Session wf("4\n4\nq\n");                                        // Goals > waterfall: a readout with the usual pause
    CHECK(wf.run("menu") == 0);
    CHECK(contains(wf.output(), "No goal pots"));
    CHECK(contains(wf.output(), kPause));
    Session rep("2\n10\nq\n");
    CHECK(rep.run("menu") == 0);
    CHECK(contains(rep.output(), "Early Pace"));
    Session wal("3\n8\nq\n");
    CHECK(wal.run("menu") == 0);
    CHECK(contains(wal.output(), "Total earned"));
    Session aside("3\n4\nq\nq\n");                                  // guided: q cancels the question, the second q leaves
    CHECK(aside.run("menu") == 0);
    CHECK(contains(aside.output(), "Cancelled."));
}

TEST_CASE("target calculator accepts a pot") {
    Session s;
    s.run("savings newpot Trip --open");
    s.run("goal add 5,000 Tent --pot Trip");
    s.out.str("");
    CHECK(s.run("report target pot Trip") == 0);
    CHECK(contains(s.output(), "Target: Trip"));
    CHECK(s.run("report target pot Nowhere") == 1);
    CHECK(s.run("report target pot") == 1);
}

TEST_CASE("after a day is shown, the menu offers to add an entry on that day without going back") {
    Session s("1\n2\n\nb\nLunch\n100\n\n\nq\n");                   // See another day (Enter = today), shortcut b, one-off, no more
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Add an entry on " + pesa::Date::today().toString()));
    CHECK(contains(s.output(), "Pick another date"));
    const auto entries = s.app.days().view(pesa::Date::today()).entries;
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].name == "Lunch");
}

TEST_CASE("after a pot is created, the menu offers goals, set-aside and funds for it") {
    Session s("3\n7\n1\nTrip\n1\na\n1000\nTent\n\n\nq\n");         // new pot Trip (open), shortcut a: add a goal in it
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Add a goal in this pot"));
    CHECK(contains(s.output(), "Set money aside into it"));
    CHECK(contains(s.output(), "Track a target (fund) on it"));
    REQUIRE(s.app.goals().find(1).has_value());
    CHECK(s.app.goals().find(1)->potId == s.app.savings().pots()[1].id);   // the pot that was just made
}

TEST_CASE("after a wallet is added, the menu offers default, tariff, links and transfers") {
    Session s("3\n9\n1\nEquity\n2\n1\nb\nq\nq\n");                  // wallet setup > add > name, bank, no fee; shortcut b opens the editor
    s.run("wallet add Other --yes");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "Make it the default wallet"));
    CHECK(contains(s.output(), "Edit its tariff"));
    CHECK(contains(s.output(), "Set a transfer tariff from it"));
}

TEST_CASE("a shortcut letter with nothing behind it is explained, and typed commands still pass through") {
    Session s("1\nc\nday tomorrow\nq\n");
    CHECK(s.run("menu") == 0);
    CHECK(contains(s.output(), "There is no shortcut with that letter."));
    CHECK(contains(s.output(), pesa::Date::today().nextDay().toString()));
}
