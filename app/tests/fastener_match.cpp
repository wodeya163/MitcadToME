// SPDX-License-Identifier: MIT
// Adaptive fastener matching (mitcad fastener adaptive placement): a closed
// bolt table parsed into Size groups by d, the group chosen for a tapped or
// clearance hole, the standard length that meets a needed length, the nearest
// standard length to a target, and the row name written back.
#include "UnitTests.hpp"
#include "library/FastenerMatch.hpp"

#include <cmath>
#include <cstdio>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
  if (!condition) {
    std::fprintf(stderr, "fastener_match.cpp:%d: check failed: %s\n", line, expression);
    ++failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using namespace mitcad;

QJsonObject parse(const char* text) { return QJsonDocument::fromJson(QByteArray(text)).object(); }

// A trimmed GB hex-head bolt table: M3/M4/M5/M6/M8 with a few length rows.
const char* kBoltTable = R"({
  "options": ["Size", "Length"],
  "closed": true,
  "parameters": ["d", "P", "s", "k", "L"],
  "rows": [
    {"name": "M3x8",  "values": {"Size": "'M3'", "d": "3 mm", "L": "8 mm"}},
    {"name": "M3x10", "values": {"Size": "'M3'", "d": "3 mm", "L": "10 mm"}},
    {"name": "M4x10", "values": {"Size": "'M4'", "d": "4 mm", "L": "10 mm"}},
    {"name": "M4x16", "values": {"Size": "'M4'", "d": "4 mm", "L": "16 mm"}},
    {"name": "M5x12", "values": {"Size": "'M5'", "d": "5 mm", "L": "12 mm"}},
    {"name": "M5x20", "values": {"Size": "'M5'", "d": "5 mm", "L": "20 mm"}},
    {"name": "M6x12", "values": {"Size": "'M6'", "d": "6 mm", "L": "12 mm"}},
    {"name": "M6x20", "values": {"Size": "'M6'", "d": "6 mm", "L": "20 mm"}},
    {"name": "M6x30", "values": {"Size": "'M6'", "d": "6 mm", "L": "30 mm"}},
    {"name": "M8x20", "values": {"Size": "'M8'", "d": "8 mm", "L": "20 mm"}},
    {"name": "M8x30", "values": {"Size": "'M8'", "d": "8 mm", "L": "30 mm"}}
  ]
})";

// A hex nut table: nominal d, no length, no inner bore row option.
const char* kNutTable = R"({
  "options": ["Size"],
  "closed": true,
  "parameters": ["d", "m", "s"],
  "rows": [
    {"name": "M3", "values": {"Size": "'M3'", "d": "3 mm"}},
    {"name": "M6", "values": {"Size": "'M6'", "d": "6 mm"}}
  ]
})";

// A spring washer table: inner bore d1, outer d2, thickness h; no d, no L.
const char* kWasherTable = R"({
  "options": ["Size"],
  "closed": true,
  "parameters": ["d1", "d2", "h"],
  "rows": [
    {"name": "M3", "values": {"Size": "'M3'", "d1": "3.1 mm", "d2": "6.2 mm", "h": "0.8 mm"}},
    {"name": "M6", "values": {"Size": "'M6'", "d1": "6.1 mm", "d2": "10.2 mm", "h": "1.6 mm"}}
  ]
})";

const FastenerSizeGroup* groupNamed(const FastenerTable& table, const QString& size) {
  for (const FastenerSizeGroup& group : table.groups) {
    if (group.size == size) {
      return &group;
    }
  }
  return nullptr;
}

void parseTests() {
  const FastenerTable table = fastenerTable(parse(kBoltTable));
  CHECK(table.ok);
  CHECK(table.groups.size() == 5);

  const FastenerSizeGroup* m6 = groupNamed(table, QStringLiteral("M6"));
  CHECK(m6 != nullptr);
  CHECK(m6->diameter == 6.0);
  CHECK(m6->lengths == (QList<double>{12.0, 20.0, 30.0}));
  CHECK(fastenerRowName(*m6, 20.0) == QStringLiteral("M6x20"));
  CHECK(lengthOfRow(*m6, QStringLiteral("M6x20")).value_or(-1.0) == 20.0);
  CHECK(!lengthOfRow(*m6, QStringLiteral("M6x99")).has_value());

  const FastenerSizeGroup* m3 = groupNamed(table, QStringLiteral("M3"));
  CHECK(m3 != nullptr && m3->lengths == (QList<double>{8.0, 10.0}));
}

void sizeMatchTests() {
  const FastenerTable table = fastenerTable(parse(kBoltTable));

  // Tapped hole: nearest nominal d to the major diameter.
  CHECK(matchFastenerSize(table, 6.0, true) == groupNamed(table, QStringLiteral("M6")));
  CHECK(matchFastenerSize(table, 5.0, true) == groupNamed(table, QStringLiteral("M5")));
  CHECK(matchFastenerSize(table, 8.0, true) == groupNamed(table, QStringLiteral("M8")));
  CHECK(matchFastenerSize(table, 5.9, true) == groupNamed(table, QStringLiteral("M6")));

  // Clearance hole: largest d that still fits through the bore.
  CHECK(matchFastenerSize(table, 6.6, false) == groupNamed(table, QStringLiteral("M6")));
  CHECK(matchFastenerSize(table, 5.0, false) == groupNamed(table, QStringLiteral("M5")));
  CHECK(matchFastenerSize(table, 4.2, false) == groupNamed(table, QStringLiteral("M4")));
  CHECK(matchFastenerSize(table, 2.0, false) == nullptr);
  CHECK(matchFastenerSize(table, 0.0, false) == nullptr);
}

void kindTests() {
  CHECK(fastenerTable(parse(kBoltTable)).kind == FastenerKind::Bolt);
  CHECK(fastenerTable(parse(kNutTable)).kind == FastenerKind::Nut);
  CHECK(fastenerTable(parse(kWasherTable)).kind == FastenerKind::Washer);

  // The washer groups by Size with its inner bore d1 and thickness h (no d, no L).
  const FastenerTable washer = fastenerTable(parse(kWasherTable));
  CHECK(washer.ok);
  CHECK(washer.groups.size() == 2);
  const FastenerSizeGroup* w3 = groupNamed(washer, QStringLiteral("M3"));
  const FastenerSizeGroup* w6 = groupNamed(washer, QStringLiteral("M6"));
  CHECK(w3 != nullptr);
  CHECK(w3->bore == 3.1);
  CHECK(w3->thickness == 0.8);
  CHECK(w3->lengths.isEmpty());
  CHECK(w6 != nullptr);
  CHECK(w6->bore == 6.1);
  CHECK(w6->thickness == 1.6);
}

void lengthTests() {
  const FastenerTable table = fastenerTable(parse(kBoltTable));
  const FastenerSizeGroup* m6 = groupNamed(table, QStringLiteral("M6"));

  // Smallest standard length that meets the needed length.
  CHECK(standardLengthAtLeast(*m6, 18.0).value_or(-1.0) == 20.0);
  CHECK(standardLengthAtLeast(*m6, 5.0).value_or(-1.0) == 12.0);
  CHECK(!standardLengthAtLeast(*m6, 31.0).has_value());

  // Nearest standard length either way.
  CHECK(nearestStandardLength(*m6, 18.0).value_or(-1.0) == 20.0);
  CHECK(nearestStandardLength(*m6, 22.0).value_or(-1.0) == 20.0);
  CHECK(nearestStandardLength(*m6, 27.0).value_or(-1.0) == 30.0);
  CHECK(nearestStandardLength(*m6, 11.0).value_or(-1.0) == 12.0);

  const FastenerSizeGroup* m3 = groupNamed(table, QStringLiteral("M3"));
  CHECK(nearestStandardLength(*m3, 9.0).value_or(-1.0) == 10.0);
}

void linkTests() {
  // Washer M6, thickness 1.6 mm.
  FastenerSizeGroup washer;
  washer.size = QStringLiteral("M6");
  washer.bore = 6.1;
  washer.thickness = 1.6;

  // Same-Size bolt, 12 mm now; needs >= 13.6 -> first longer row 16.
  const QList<FastenerBolt> sameSize{
      {QStringLiteral("O3"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0, 25.0}}};
  const std::optional<FastenerLink> link = linkBoltForWasher(washer, sameSize);
  CHECK(link.has_value());
  CHECK(link->occurrence == QStringLiteral("O3"));
  CHECK(link->targetLength == 16.0);

  // A different Size does not match.
  const QList<FastenerBolt> otherSize{
      {QStringLiteral("O9"), QStringLiteral("M8"), 16.0, {16.0, 20.0}}};
  CHECK(!linkBoltForWasher(washer, otherSize).has_value());

  // A bolt already at the longest offered row is left alone.
  const QList<FastenerBolt> longest{
      {QStringLiteral("O3"), QStringLiteral("M6"), 25.0, {12.0, 16.0, 20.0, 25.0}}};
  CHECK(!linkBoltForWasher(washer, longest).has_value());

  // No candidates.
  CHECK(!linkBoltForWasher(washer, {}).has_value());
}

} // namespace

int fastenerMatchTests() {
  parseTests();
  sizeMatchTests();
  kindTests();
  lengthTests();
  linkTests();
  return failures;
}
MITCAD_UNIT_TEST(fastenerMatchTests);
