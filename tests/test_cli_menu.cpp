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
    CHECK(contains(text, "6) Log & settings"));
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

    Session oneoff("1\n4\ntoday\nLunch\n250\n1\nq\n");            // Today > Add a one-off: date, name, amount, earned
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

    Session partial("1\nentry oneoff\ntoday\nGift\n100\n1\n\nq\n");   // the questions come from the existing command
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