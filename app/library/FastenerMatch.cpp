// SPDX-License-Identifier: MIT
#include "library/FastenerMatch.hpp"

#include "library/PartOptions.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace mitcad {
namespace {

// A row's option as a constant number in mm (rowOptionText strips the text
// quotes; constantNumber parses the number and its unit). NaN when absent or
// not a constant.
double rowNumber(const QJsonObject& row, const QString& option) {
  const QString text = rowOptionText(row, option);
  if (text.isEmpty()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return constantNumber(text, QStringLiteral("mm"));
}

} // namespace

FastenerTable fastenerTable(const QJsonObject& configurations) {
  FastenerTable out;
  const QJsonArray rows = configurations.value(QStringLiteral("rows")).toArray();
  QHash<QString, int> groupIndex;

  // Family keys, taken over every row: a bolt carries L, a washer an inner
  // bore d1, a nut the nominal d without either.
  bool hasLength = false;
  bool hasInnerBore = false;
  bool hasDiameter = false;

  for (const QJsonValue& value : rows) {
    const QJsonObject row = value.toObject();
    if (std::isfinite(rowNumber(row, QStringLiteral("L")))) {
      hasLength = true;
    }
    if (!rowOptionText(row, QStringLiteral("d1")).isEmpty()) {
      hasInnerBore = true;
    }
    if (std::isfinite(rowNumber(row, QStringLiteral("d")))) {
      hasDiameter = true;
    }
  }
  if (hasLength) {
    out.kind = FastenerKind::Bolt;
  } else if (hasInnerBore) {
    out.kind = FastenerKind::Washer;
  } else if (hasDiameter) {
    out.kind = FastenerKind::Nut;
  }

  for (const QJsonValue& value : rows) {
    const QJsonObject row = value.toObject();
    const QString size = rowOptionText(row, QStringLiteral("Size"));
    const double diameter = rowNumber(row, QStringLiteral("d"));
    const double bore = rowNumber(row, QStringLiteral("d1"));
    const double thickness = rowNumber(row, QStringLiteral("h"));
    const double length = rowNumber(row, QStringLiteral("L"));
    if (size.isEmpty()) {
      continue;
    }
    const bool rowHasDiameter = std::isfinite(diameter);
    const bool rowHasBore = std::isfinite(bore);
    if (!rowHasDiameter && !rowHasBore) {
      continue;
    }

    int gi;
    if (groupIndex.contains(size)) {
      gi = groupIndex.value(size);
    } else {
      gi = static_cast<int>(out.groups.size());
      groupIndex.insert(size, gi);
      out.groups.push_back(FastenerSizeGroup{size, 0.0, 0.0, 0.0, {}, {}});
    }
    FastenerSizeGroup& group = out.groups[gi];
    if (rowHasDiameter) {
      group.diameter = diameter;
    }
    if (rowHasBore) {
      group.bore = bore;
    }
    if (std::isfinite(thickness)) {
      group.thickness = thickness;
    }

    if (std::isfinite(length)) {
      if (!group.lengthRow.contains(length)) {
        group.lengthRow.insert(length, row.value(QStringLiteral("name")).toString());
        group.lengths.append(length);
      }
    }
  }

  for (FastenerSizeGroup& group : out.groups) {
    std::sort(group.lengths.begin(), group.lengths.end());
    group.lengths.erase(std::unique(group.lengths.begin(), group.lengths.end()), group.lengths.end());
  }

  out.ok = std::any_of(out.groups.begin(), out.groups.end(), [](const FastenerSizeGroup& group) {
    return group.diameter > 0.0 || group.bore > 0.0;
  });
  return out;
}

const FastenerSizeGroup* matchFastenerSize(const FastenerTable& table, double holeDiameter, bool tapped) {
  if (!table.ok || !(holeDiameter > 0.0)) {
    return nullptr;
  }
  const FastenerSizeGroup* best = nullptr;

  if (tapped) {
    // Threaded hole: match the thread major diameter to the nearest nominal d.
    double bestDifference = std::numeric_limits<double>::infinity();
    for (const FastenerSizeGroup& group : table.groups) {
      const double difference = std::abs(group.diameter - holeDiameter);
      if (difference < bestDifference) {
        bestDifference = difference;
        best = &group;
      }
    }
  } else {
    // Clearance hole: the largest nominal d that still fits through the bore.
    for (const FastenerSizeGroup& group : table.groups) {
      if (group.diameter <= holeDiameter + 1e-6 && (!best || group.diameter > best->diameter)) {
        best = &group;
      }
    }
  }
  return best;
}

std::optional<double> standardLengthAtLeast(const FastenerSizeGroup& group, double need) {
  for (const double length : group.lengths) {
    if (length >= need - 1e-9) {
      return length;
    }
  }
  return std::nullopt;
}

std::optional<double> nearestStandardLength(const FastenerSizeGroup& group, double target) {
  if (group.lengths.isEmpty()) {
    return std::nullopt;
  }
  const auto nearest = std::min_element(group.lengths.begin(), group.lengths.end(),
                                       [target](double a, double b) {
                                         const double da = std::abs(a - target);
                                         const double db = std::abs(b - target);
                                         if (da != db) {
                                           return da < db;
                                         }
                                         // A tie keeps the longer length (a bolt is safer
                                         // a hair too long than too short).
                                         return a > b;
                                       });
  return *nearest;
}

QString fastenerRowName(const FastenerSizeGroup& group, double length) {
  return group.lengthRow.value(length);
}

std::optional<double> lengthOfRow(const FastenerSizeGroup& group, const QString& rowName) {
  for (auto it = group.lengthRow.begin(); it != group.lengthRow.end(); ++it) {
    if (it.value() == rowName) {
      return it.key();
    }
  }
  return std::nullopt;
}

std::optional<FastenerLink> linkBoltForWasher(const FastenerSizeGroup& washer,
                                              const QList<FastenerBolt>& bolts) {
  if (washer.size.isEmpty() || !(washer.thickness > 0.0)) {
    return std::nullopt;
  }
  for (const FastenerBolt& bolt : bolts) {
    if (bolt.size != washer.size) {
      continue;
    }
    if (!(bolt.currentLength > 0.0) || bolt.lengths.isEmpty()) {
      continue;
    }
    const FastenerSizeGroup lengths{washer.size, 0.0, 0.0, 0.0, bolt.lengths, {}};
    const double need = bolt.currentLength + washer.thickness;
    const std::optional<double> target = standardLengthAtLeast(lengths, need);
    // Already long enough (or only the same row): leave this bolt alone.
    if (!target || *target <= bolt.currentLength + 1e-9) {
      continue;
    }
    return FastenerLink{bolt.occurrence, *target};
  }
  return std::nullopt;
}

} // namespace mitcad
