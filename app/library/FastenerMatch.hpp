// SPDX-License-Identifier: MIT
#pragma once

// Pure matching of a bolt/stud family's closed configuration table to a
// picked hole (mitcad fastener adaptive placement): group the rows by nominal
// thread diameter (Size / d), pick the group that fits the hole, and choose a
// standard length. Plain Qt Core, no command or model dependency (unit test:
// tests/fastener_match.cpp).
//
// The table read is the component's `configurations` object:
// `rows[]` each with `name` and `values` { "Size", "d", "L", ... } as in the
// GB hex-head bolt parts (screws/gb5782.mitcad). Rows without a size or a
// diameter are skipped; a washer family (d1/d2/h, no L) parses with empty
// length lists and is matched by diameter only where the caller asks.

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <array>
#include <optional>

namespace mitcad {

// Family read from a configuration table. A bolt/stud carries a length L; a
// nut carries the nominal diameter d but no length and no inner bore; a washer
// carries an inner bore d1 but no d and no L.
enum class FastenerKind { Other, Bolt, Nut, Washer };

// One nominal diameter group: every length row that shares the same Size
// ("M6") and nominal diameter d.
struct FastenerSizeGroup {
  QString size;          // "M6" (the Size option text)
  double diameter = 0.0; // nominal thread diameter d, mm (bolt/nut)
  double bore = 0.0;     // washer inner bore d1, mm (washer only)
  double thickness = 0.0; // washer thickness h, mm (washer only)
  // Standard lengths L offered for this Size, ascending, de-duplicated.
  QList<double> lengths;
  // Length -> its closed-table row name ("M6x20"), to write `config` back.
  QHash<double, QString> lengthRow;
};

// The parsed bolt/stud family's configuration table.
struct FastenerTable {
  QList<FastenerSizeGroup> groups;
  // At least one group parsed with a positive diameter and a length list.
  bool ok = false;
  // Family read from the rows' option keys; Other when it matches no fastener.
  FastenerKind kind = FastenerKind::Other;
};

// Parse a component's `configurations` into Size groups. Reads Size, d and L.
FastenerTable fastenerTable(const QJsonObject& configurations);

// Pick the group that fits a hole.
// - Tapped hole: nearest d to the thread major diameter.
// - Clearance hole: largest d that fits through the bore (d <= hole diameter).
// Returns nullopt when no compliant group exists.
const FastenerSizeGroup* matchFastenerSize(const FastenerTable& table, double holeDiameter, bool tapped);

// Smallest standard length L >= need (thickness + margin); nullopt when the
// group offers no length that long.
std::optional<double> standardLengthAtLeast(const FastenerSizeGroup& group, double need);

// The standard length for a measured grip or hole depth. Without a usable
// measurement the group's shortest row is used; when the required length is
// past the group's longest row, the longest row is returned and `clamped` is
// set so the command can tell the user why the bolt may be too short.
std::optional<double> fastenerLengthForThickness(const FastenerSizeGroup& group,
                                                 std::optional<double> thickness,
                                                 double margin, bool* clamped = nullptr);

// Nearest standard length to target, either way; nullopt when the group has
// no lengths.
std::optional<double> nearestStandardLength(const FastenerSizeGroup& group, double target);

// The closed-table row name for a group's length ("M6x20"); empty if the row
// is not in the table.
QString fastenerRowName(const FastenerSizeGroup& group, double length);

// The length a closed row name ("M6x20") stands for; nullopt when the group
// has no such row.
std::optional<double> lengthOfRow(const FastenerSizeGroup& group, const QString& rowName);

// A placement in design coordinates. Origins and axes let a washer choose the
// bolt on its own hole instead of the first same-Size bolt in the document.
struct FastenerPose {
  std::array<double, 3> origin{0.0, 0.0, 0.0};
  std::array<double, 3> axis{0.0, 0.0, 1.0};
  bool known = false;
};

// An existing bolt occurrence the washer may link to: its occurrence path, Size
// text, current standard length, length rows its closed table offers and its
// placement in the design.
struct FastenerBolt {
  QString occurrence;
  QString size;
  double currentLength = 0.0;
  QList<double> lengths;
  FastenerPose pose;
  // Its component uid in the design (update_library_parts changes the
  // component's library row).
  QString component;
};

// The chosen bolt and its new standard length when a washer should push the
// bolt one standard length up.
struct FastenerLink {
  QString occurrence;
  double targetLength = 0.0;
  // The design component whose library row is switched.
  QString component;
};

// Match a placed washer to the nearest existing bolt of the same Size whose
// axis is parallel and coaxial with the washer's. That bolt moves to the first
// standard length that clears its current length plus the washer thickness. A
// nearest bolt already long enough is left alone; no farther bolt is changed in
// its place.
std::optional<FastenerLink> linkBoltForWasher(const FastenerSizeGroup& washer,
                                              const QList<FastenerBolt>& bolts,
                                              const FastenerPose& washerPose);

} // namespace mitcad
