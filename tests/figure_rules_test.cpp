#include "check.h"
#include "figure_rules.h"

#include <set>
#include <string>

namespace {

using namespace custom::figures;

void testPlaces()
{
    Places p;
    p["a b.png"] = { 60, 10, 20 };                        // blanks in a name
    p["\xE5\x88\x9D.webp"] = {};
    CHECK(parsePlaces(formatPlaces(p)) == p);
    CHECK(parsePlaces("").empty());

    const Places read = parsePlaces("60 0 0 good.png\nbroken\n60 0 good2.png\n60 0 0 \n\n5 -3 900 far.png\n70 1 2 last.png");
    CHECK(read.size() == 3);
    CHECK(read.count("good.png") && (read.at("good.png") == Place{ 60, 0, 0 }));
    CHECK(read.count("far.png") && (read.at("far.png") == Place{ kMinSize, 0, 100 }));     // edited by hand
    CHECK(read.count("last.png") && (read.at("last.png") == Place{ 70, 1, 2 }));           // no line end
}

void testNames()
{
    CHECK(isPicture("a.png") && isPicture("a.WebP") && isPicture("a.b.PNG"));
    CHECK(!isPicture("a.jpg") && !isPicture("png") && !isPicture(".png") && !isPicture("a.png.txt") && !isPicture(""));

    CHECK(label("Singer 01.png") == "Singer 01");
    CHECK(label("a.b.webp") == "a.b");
    std::string longName;
    for (int i = 0; i < 60; ++i) longName += "\xE5\x88\x9D";                                // three bytes each
    CHECK(label(longName + ".png") == longName.substr(0, 48 * 3) + "\xE2\x80\xA6");
    CHECK(label(longName.substr(0, 48 * 3) + ".png") == longName.substr(0, 48 * 3));

    std::set<std::string> have;
    const auto taken = [&](const std::string& n) { return have.count(n) != 0; };
    CHECK(copyName("a.png", taken) == "a.png");
    have = { "a.png", "a 2.png" };
    CHECK(copyName("a.png", taken) == "a 3.png");
    CHECK(copyName("a.webp", taken) == "a.webp");
    CHECK(copyName(longName + longName + ".png", taken) == (longName + longName).substr(0, 80 * 3) + ".png");
}

void testAfterRemoval()
{
    CHECK(afterRemoval(0, 2) == 0);     // the next one
    CHECK(afterRemoval(1, 2) == 1);
    CHECK(afterRemoval(2, 2) == 1);     // it was the last: the one before
}

void testOwner()
{
    const WindowFacts main{ true, true, false, false }, disabled{ true, false, false, false }, hidden{ false, true, false, false };
    const WindowFacts tool{ true, true, true, false }, minimized{ true, true, false, true };
    CHECK(ownerAmong({}) == -1 && ownerAmong({ hidden, tool, disabled }) == -1);
    CHECK(ownerAmong({ hidden, tool, disabled, main, main }) == 3);     // the topmost the user can reach
    CHECK(ownerAmong({ minimized, main }) == 1 && ownerAmong({ tool, minimized }) == 1);
}

} // namespace

void runFigureRulesTests()
{
    RUN_TEST(testPlaces);
    RUN_TEST(testNames);
    RUN_TEST(testAfterRemoval);
    RUN_TEST(testOwner);
}
