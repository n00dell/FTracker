//
// Created by lee on 11/24/26.
//
// FTracker/tests/test_rules.cpp
#include <doctest/doctest.h>

#include <pesa/pesa.h>

using pesa::Date;
using pesa::Error;
using pesa::Pesa;
using pesa::Schedule;
using pesa::TimeOfDay;
using pesa::WeekdaySet;

TEST_CASE (

"schedules are validated when built"
)
 {
    CHECK_THROWS_AS((void)Schedule::weekly(WeekdaySet{}), Error);
    CHECK_THROWS_AS((void)Schedule::monthly(0), Error);
    CHECK_THROWS_AS((void)Schedule::monthly(32), Error);
}

TEST_CASE (

"a monthly rule on the 31st fires on the last day of shorter months"
)
 {
    const auto schedule = Schedule::monthly(31);
    CHECK(schedule.occursOn(Date::parse("2027-02-28")));
    CHECK_FALSE(schedule.occursOn(Date::parse("2027-02-27")));
    CHECK(schedule.occursOn(Date::parse("2026-12-31")));
}

TEST_CASE (

"a rule applies only inside its dates, and only while active"
)
 {
    Pesa app(":memory:");
    const auto cat = app.categories().add("Transport");
    const auto item = app.items().add({.categoryId = cat, .name = "Matatu", .defaultAmount = 50});
    const auto id = app.rules().add({.name = "Commute",
                                     .schedule = Schedule::weekly(WeekdaySet::workDays()),
                                     .effectiveFrom = Date::parse("2026-11-23"),
                                     .effectiveTo = Date::parse("2026-11-27"),
                                     .itemIds = {item}});

    auto rule = app.rules().find(id);
    REQUIRE(rule.has_value());
    CHECK(rule->items.size() == 1);
    CHECK(rule->appliesOn(Date::parse("2026-11-23")));         // Monday, first day
    CHECK_FALSE(rule->appliesOn(Date::parse("2026-11-16")));   // before it starts
    CHECK_FALSE(rule->appliesOn(Date::parse("2026-11-30")));   // after it ended
    CHECK_FALSE(rule->appliesOn(Date::parse("2026-11-28")));   // Saturday

    app.rules().setActive(id, false);
    CHECK_FALSE(app.rules().find(id)->appliesOn(Date::parse("2026-11-23")));
}

TEST_CASE (

"rule names are unique, and a rule cannot end before it starts"
)
 {
    Pesa app(":memory:");
    const auto cat = app.categories().add("Transport");
    const auto item = app.items().add({.categoryId = cat, .name = "Matatu", .defaultAmount = 50});
    const pesa::NewRule base{.name = "Commute", .schedule = Schedule::weekly(WeekdaySet::workDays()),
                             .effectiveFrom = Date::parse("2026-11-23"), .effectiveTo = std::nullopt,
                             .itemIds = {item}};
    const auto id = app.rules().add(base);
    CHECK_THROWS_AS(app.rules().add(base), Error);
    CHECK_THROWS_AS(app.rules().endOn(id, Date::parse("2026-11-01")), Error);
    CHECK_NOTHROW(app.rules().endOn(id, Date::parse("2026-12-31")));
}

TEST_CASE (

"deleting an item removes it from its rules"
)
 {
    Pesa app(":memory:");
    const auto cat = app.categories().add("Transport");
    const auto item = app.items().add({.categoryId = cat, .name = "Matatu", .defaultAmount = 50});
    const auto id = app.rules().add({.name = "Commute", .schedule = Schedule::weekly(WeekdaySet::workDays()),
                                     .effectiveFrom = Date::parse("2026-11-23"), .effectiveTo = std::nullopt,
                                     .itemIds = {item}});
    app.items().remove(item);
    CHECK(app.rules().find(id)->items.empty());
}
// ---------------- rules that follow a category ----------------

namespace {
    // Food with Tea (60), Lunch (250); Transport with Matatu (50). One rule follows Food every day.
    struct CategoryFixture {
        Pesa app{":memory:"};
        pesa::CategoryId food = 0;
        pesa::CategoryId transport = 0;
        pesa::ItemId tea = 0, lunch = 0, matatu = 0;
        pesa::RuleId rule = 0;

        CategoryFixture() {
            food = app.categories().add("Food");
            transport = app.categories().add("Transport");
            tea = app.items().add({.categoryId = food, .name = "Tea", .defaultAmount = 60});
            lunch = app.items().add({.categoryId = food, .name = "Lunch", .defaultAmount = 250});
            matatu = app.items().add({.categoryId = transport, .name = "Matatu", .defaultAmount = 50});
            rule = app.rules().add({.name = "All food", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                    .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                    .itemIds = {}, .categoryId = food});
        }
    };
}

TEST_CASE("a category rule covers the category's items, including ones added later") {
    CategoryFixture f;
    const auto rule = f.app.rules().find(f.rule);
    REQUIRE(rule.has_value());
    CHECK(rule->categoryId == f.food);
    CHECK(rule->categoryName == "Food");
    CHECK(rule->items.size() == 2);
    CHECK(rule->exclusions.empty());

    f.app.items().add({.categoryId = f.food, .name = "Bread", .defaultAmount = 55});
    CHECK(f.app.rules().find(f.rule)->items.size() == 3);                   // joined by itself
    f.app.items().add({.categoryId = f.transport, .name = "Tuktuk", .defaultAmount = 150});
    CHECK(f.app.rules().find(f.rule)->items.size() == 3);                   // other categories do not
    CHECK(f.app.rules().list()[0].items.size() == 3);                       // list() agrees with find()
}

TEST_CASE("excluded items are left out, and including them brings them back") {
    CategoryFixture f;
    const std::vector<pesa::ItemId> lunchOnly{f.lunch};
    f.app.rules().excludeItems(f.rule, lunchOnly);
    auto rule = f.app.rules().find(f.rule);
    REQUIRE(rule->items.size() == 1);
    CHECK(rule->items[0].name == "Tea");
    REQUIRE(rule->exclusions.size() == 1);
    CHECK(rule->exclusions[0].name == "Lunch");
    CHECK_NOTHROW(f.app.rules().excludeItems(f.rule, lunchOnly));            // twice is harmless

    f.app.rules().includeItems(f.rule, lunchOnly);
    CHECK(f.app.rules().find(f.rule)->items.size() == 2);
    CHECK_THROWS_AS(f.app.rules().includeItems(f.rule, lunchOnly), Error);   // not excluded any more
}

TEST_CASE("exclusions can be given when the rule is made, and are checked") {
    CategoryFixture f;
    const auto id = f.app.rules().add({.name = "Food but lunch", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                       .itemIds = {}, .categoryId = f.food, .excludedItemIds = {f.lunch}});
    CHECK(f.app.rules().find(id)->items.size() == 1);

    // Matatu is not in Food; a rule cannot both list items and follow a category.
    CHECK_THROWS_AS(f.app.rules().add({.name = "X", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                       .itemIds = {}, .categoryId = f.food, .excludedItemIds = {f.matatu}}), Error);
    CHECK_THROWS_AS(f.app.rules().add({.name = "Y", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                       .itemIds = {f.tea}, .categoryId = f.food}), Error);
    CHECK_THROWS_AS(f.app.rules().add({.name = "Z", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                       .itemIds = {f.tea}, .excludedItemIds = {f.tea}}), Error);
    CHECK_THROWS_AS(f.app.rules().add({.name = "W", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                       .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                       .itemIds = {}, .categoryId = 9999}), Error);
    CHECK(f.app.rules().list().size() == 2);                                  // nothing half-saved
}

TEST_CASE("the right door for the right kind of rule") {
    CategoryFixture f;
    const std::vector<pesa::ItemId> tea{f.tea};
    CHECK_THROWS_AS(f.app.rules().addItems(f.rule, tea), Error);              // a category rule has no list
    CHECK_THROWS_AS(f.app.rules().removeItems(f.rule, tea), Error);

    const auto listed = f.app.rules().add({.name = "Own list", .schedule = Schedule::weekly(WeekdaySet::everyDay()),
                                           .effectiveFrom = Date::parse("2026-11-01"), .effectiveTo = std::nullopt,
                                           .itemIds = {f.tea}});
    CHECK_THROWS_AS(f.app.rules().excludeItems(listed, tea), Error);          // nothing to exclude from
    CHECK_THROWS_AS(f.app.rules().excludeItems(9999, tea), Error);
}

TEST_CASE("the daily job posts a category rule's items, new ones and not the excluded ones") {
    CategoryFixture f;
    const TimeOfDay evening{21, 0};
    const std::vector<pesa::ItemId> lunchOnly{f.lunch};
    f.app.rules().excludeItems(f.rule, lunchOnly);

    const auto first = f.app.dailyJob().run(Date::parse("2026-11-23"), evening);
    CHECK(first.entries == 1);                                                // Tea only
    f.app.items().add({.categoryId = f.food, .name = "Bread", .defaultAmount = 55});
    const auto second = f.app.dailyJob().run(Date::parse("2026-11-24"), evening);
    CHECK(second.entries == 2);                                               // Tea and the new Bread
    CHECK(f.app.days().view(Date::parse("2026-11-24")).total() == 115);

    f.app.items().setActive(f.tea, false);                                    // a paused item stops posting
    CHECK(f.app.dailyJob().run(Date::parse("2026-11-25"), evening).entries == 1);
}