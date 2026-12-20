// SPDX-License-Identifier: MIT
// Adaptive fastener matching (mitcad fastener adaptive placement): a closed
// bolt table parsed into Size groups by d, the group chosen for a tapped or
// clearance hole, the standard length that meets a needed length, the nearest
// standard length to a target, and the row name written back.
#include "UnitTests.hpp"
#include "library/BoltConnectionGenerator.hpp"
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

// The compact form the library browser shows for the same kinds of parts: a
// closed selection row with `select` text and no physical d/L/h values.
const char* kCompactBoltTable = R"({
  "options": ["Size", "Length"],
  "closed": true,
  "rows": [
    {"name": "M3x8", "select": {"Size": "M3", "Length": "8"}},
    {"name": "M3x12", "select": {"Size": "M3", "Length": "12"}},
    {"name": "M6x12", "select": {"Size": "M6", "Length": "12"}},
    {"name": "M6x16", "select": {"Size": "M6", "Length": "16"}},
    {"name": "M6x20", "select": {"Size": "M6", "Length": "20"}},
    {"name": "M6x30", "select": {"Size": "M6", "Length": "30"}}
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

  // Place Component reads the compact library table, not the raw part file:
  // its Size text supplies d and its Length selection supplies L.
  const FastenerTable compact = fastenerTable(parse(kCompactBoltTable));
  CHECK(compact.ok);
  CHECK(compact.kind == FastenerKind::Bolt);
  const FastenerSizeGroup* compactM6 = groupNamed(compact, QStringLiteral("M6"));
  CHECK(compactM6 != nullptr);
  CHECK(compactM6 != nullptr && compactM6->diameter == 6.0);
  CHECK(compactM6 != nullptr && compactM6->lengths == (QList<double>{12.0, 16.0, 20.0, 30.0}));
  CHECK(compactM6 != nullptr && fastenerRowName(*compactM6, 20.0) == QStringLiteral("M6x20"));
  CHECK(matchFastenerSize(compact, 6.6, false) == compactM6);
  CHECK(compactM6 != nullptr &&
        fastenerLengthForThickness(*compactM6, 17.5, 2.0).value_or(-1.0) == 20.0);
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

  // Initial length from grip/hole depth plus the end margin. 17.5 + 2 = 19.5
  // chooses M6x20; no measurement retains the shortest row; a need past the
  // table clamps to its longest row and reports why.
  CHECK(fastenerLengthForThickness(*m6, 17.5, 2.0).value_or(-1.0) == 20.0);
  CHECK(fastenerLengthForThickness(*m6, std::nullopt, 2.0).value_or(-1.0) == 12.0);
  bool clamped = false;
  CHECK(fastenerLengthForThickness(*m6, 50.0, 2.0, &clamped).value_or(-1.0) == 30.0);
  CHECK(clamped);
  CHECK(fastenerLengthForThickness(*m6, 18.0, 2.0, &clamped).value_or(-1.0) == 20.0);
  CHECK(!clamped);
}

void linkTests() {
  // Washer M6, thickness 1.6 mm.
  FastenerSizeGroup washer;
  washer.size = QStringLiteral("M6");
  washer.bore = 6.1;
  washer.thickness = 1.6;
  const FastenerPose washerPose{{{10.0, 10.0, 0.0}}, {{0.0, 0.0, 1.0}}, true};

  // Same-Size bolt, 12 mm now; needs >= 13.6 -> first longer row 16.
  const QList<FastenerBolt> sameSize{
      {QStringLiteral("O3"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0, 25.0},
       {{10.0, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}, QStringLiteral("C3")}};
  const std::optional<FastenerLink> link = linkBoltForWasher(washer, sameSize, washerPose);
  CHECK(link.has_value());
  CHECK(link->occurrence == QStringLiteral("O3"));
  CHECK(link->targetLength == 16.0);
  CHECK(link->component == QStringLiteral("C3"));

  // A different Size does not match.
  const QList<FastenerBolt> otherSize{
      {QStringLiteral("O9"), QStringLiteral("M8"), 16.0, {16.0, 20.0},
       {{10.0, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}}};
  CHECK(!linkBoltForWasher(washer, otherSize, washerPose).has_value());

  // A bolt already at the longest offered row is left alone.
  const QList<FastenerBolt> longest{
      {QStringLiteral("O3"), QStringLiteral("M6"), 25.0, {12.0, 16.0, 20.0, 25.0},
       {{10.0, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}}};
  CHECK(!linkBoltForWasher(washer, longest, washerPose).has_value());

  // No candidates.
  CHECK(!linkBoltForWasher(washer, {}, washerPose).has_value());

  // An unrelated M6 bolt in the same document is not touched. The coaxial one
  // later in the list is the only candidate.
  const QList<FastenerBolt> mixed{
      {QStringLiteral("O1"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{100.0, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}},
      {QStringLiteral("O2"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 5.0}, {0.0, 0.0, 1.0}, true}}};
  const std::optional<FastenerLink> coaxial = linkBoltForWasher(washer, mixed, washerPose);
  CHECK(coaxial.has_value());
  CHECK(coaxial->occurrence == QStringLiteral("O2"));
  CHECK(coaxial->targetLength == 16.0);

  // Of two coaxial bolts, the one nearest the washer along the axis wins, even
  // when it comes later in the document. A tilted bolt at the same point is not
  // coaxial.
  const QList<FastenerBolt> nearby{
      {QStringLiteral("far"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 50.0}, {0.0, 0.0, 1.0}, true}},
      {QStringLiteral("near"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 2.0}, {0.0, 0.0, 1.0}, true}},
      {QStringLiteral("tilted"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 0.0}, {0.1, 0.0, 0.995}, true}}};
  const std::optional<FastenerLink> closest = linkBoltForWasher(washer, nearby, washerPose);
  CHECK(closest.has_value());
  CHECK(closest->occurrence == QStringLiteral("near"));
  CHECK(closest->targetLength == 16.0);

  // A parallel axis 0.5 mm off the washer is not the same hole.
  const QList<FastenerBolt> offAxis{
      {QStringLiteral("off"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.5, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}}};
  CHECK(!linkBoltForWasher(washer, offAxis, washerPose).has_value());

  // The nearest coaxial bolt already long enough is left alone; the farther
  // short bolt must not be changed instead.
  const QList<FastenerBolt> nearestLong{
      {QStringLiteral("far-short"), QStringLiteral("M6"), 12.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 50.0}, {0.0, 0.0, 1.0}, true}},
      {QStringLiteral("near-long"), QStringLiteral("M6"), 20.0, {12.0, 16.0, 20.0},
       {{10.0, 10.0, 0.0}, {0.0, 0.0, 1.0}, true}}};
  CHECK(!linkBoltForWasher(washer, nearestLong, washerPose).has_value());
}

void boltConnectionTests() {
  using namespace mitcad::generator;
  const QJsonObject holeSizes = parse(R"({
    "sizes": [{
      "size": "M6",
      "clearance": {"fine": 6.4, "normal": 6.6, "coarse": 7.0},
      "counterbore": {"diameter": 11, "depth": 6.4},
      "countersink": {"diameter": 13.44, "angle": 90},
      "nut": {"across_flats": 10, "height": 5.2},
      "thread_bore": 5
    }]
  })");
  BoltConnectionRequest request;
  request.bolts = fastenerTable(parse(kBoltTable));
  request.size = QStringLiteral("M6");
  request.grip = 15.0;
  request.holeSizes = holeSizes;
  request.boltName = QStringLiteral("ISO 4762 socket head cap screw");
  request.withNut = true;
  request.withWasher = true;
  request.washerThickness = 1.6;
  request.protrusion = 2.0;
  const BoltConnectionPlan socket = planBoltConnection(request);
  CHECK(socket.ok);
  CHECK(socket.holeDiameter == 6.6);
  CHECK(socket.holeKind.value(QStringLiteral("type")).toString() == QStringLiteral("counterbore"));
  CHECK(socket.holeKind.value(QStringLiteral("diameter")).toDouble() == 11.0);
  CHECK(socket.holeKind.value(QStringLiteral("depth")).toDouble() == 6.4);
  CHECK(socket.nutHeight == 5.2);
  CHECK(std::abs(socket.requiredLength - 23.8) < 1e-9);
  CHECK(socket.boltLength == 30.0);
  CHECK(socket.row == QStringLiteral("M6x30"));

  request.head = HeadSeat::Plain;
  request.withNut = true;
  request.withWasher = false;
  request.fit = QStringLiteral("fine");
  const BoltConnectionPlan fine = planBoltConnection(request);
  CHECK(fine.ok && fine.holeDiameter == 6.4 && fine.fit == QStringLiteral("fine"));
  CHECK(fine.boltLength == 30.0);

  BoltConnectionRequest tapped = request;
  tapped.holeMode = HoleMode::Tapped;
  tapped.withNut = false;
  tapped.withWasher = false;
  tapped.grip = 12.0;
  const BoltConnectionPlan thread = planBoltConnection(tapped);
  CHECK(thread.ok);
  CHECK(thread.threadDesignation == QStringLiteral("M6x1"));
  CHECK(thread.drillDiameter == 5.0);
  CHECK(thread.requiredLength == 14.0);
  CHECK(thread.boltLength == 20.0);

  BoltConnectionRequest tooLong = request;
  tooLong.grip = 100.0;
  const BoltConnectionPlan clamped = planBoltConnection(tooLong);
  CHECK(clamped.ok && clamped.lengthClamped);
  CHECK(clamped.boltLength == 30.0);
  CHECK(!clamped.warnings.isEmpty());

  BoltConnectionRequest missing = request;
  missing.size = QStringLiteral("M10");
  CHECK(!planBoltConnection(missing).ok);
}

} // namespace

int fastenerMatchTests() {
  parseTests();
  sizeMatchTests();
  kindTests();
  lengthTests();
  linkTests();
  boltConnectionTests();
  return failures;
}
MITCAD_UNIT_TEST(fastenerMatchTests);
