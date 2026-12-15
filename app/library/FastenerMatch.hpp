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

#include <optional>

namespace mitcad {

// One nominal diameter group: every length row that shares the same Size
// ("M6") and nominal diameter d.
struct FastenerSizeGroup {
  QString size;          // "M6" (the Size option text)
  double diameter = 0.0; // nominal thread diameter d, mm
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

// Nearest standard length to target, either way; nullopt when the group has
// no lengths.
std::optional<double> nearestStandardLength(const FastenerSizeGroup& group, double target);

// The closed-table row name for a group's length ("M6x20"); empty if the row
// is not in the table.
QString fastenerRowName(const FastenerSizeGroup& group, double length);

// The length a closed row name ("M6x20") stands for; nullopt when the group
// has no such row.
std::optional<double> lengthOfRow(const FastenerSizeGroup& group, const QString& rowName);

} // namespace mitcad
