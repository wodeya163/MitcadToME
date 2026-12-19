// SPDX-License-Identifier: MIT
#include "library/FastenerMatch.hpp"

#include "library/PartOptions.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QRegularExpression>

namespace mitcad {
namespace {

// Runtime library manifests keep each selection row compact as
// `select: {Size: "M6", Length: "20"}` while a part file also carries the
// physical `values: {d: "6 mm", L: "20 mm"}`. Size designations still carry
// the metric nominal diameter, which is all the compact table needs for a
// bolt; the Length selection is in the library part's millimetres.
double nominalDiameter(const QString& size) {
  static const QRegularExpression metric(QStringLiteral(R"(^\s*M\s*(\d+(?:[\.,]\d+)?))"),
                                         QRegularExpression::CaseInsensitiveOption);
  const QRegularExpressionMatch metricMatch = metric.match(size);
  if (metricMatch.hasMatch()) {
    QString number = metricMatch.captured(1);
    number.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double value = number.toDouble(&ok);
    return ok ? value : std::numeric_limits<double>::quiet_NaN();
  }
  static const QRegularExpression fraction(QStringLiteral(R"(^\s*(\d+)\s*/\s*(\d+))"));
  const QRegularExpressionMatch fractionMatch = fraction.match(size);
  if (fractionMatch.hasMatch()) {
    const double divisor = fractionMatch.captured(2).toDouble();
    return divisor > 0.0 ? fractionMatch.captured(1).toDouble() / divisor * 25.4
                         : std::numeric_limits<double>::quiet_NaN();
  }
  return std::numeric_limits<double>::quiet_NaN();
}

// A row's option as a constant number in mm. Raw parts carry `d` and `L`;
// compact library rows carry only the chosen Size and Length, from which the
// nominal diameter and standard length follow. NaN when neither form gives a
// number.
double rowNumber(const QJsonObject& row, const QString& option) {
  QString text = rowOptionText(row, option);
  if (text.isEmpty() && option == QLatin1String("L")) {
    text = rowOptionText(row, QStringLiteral("Length"));
  }
  if (text.isEmpty()) {
    if (option == QLatin1String("d")) {
      return nominalDiameter(rowOptionText(row, QStringLiteral("Size")));
    }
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

std::optional<double> fastenerLengthForThickness(const FastenerSizeGroup& group,
                                                 std::optional<double> thickness,
                                                 double margin, bool* clamped) {
  if (clamped != nullptr) {
    *clamped = false;
  }
  if (group.lengths.isEmpty()) {
    return std::nullopt;
  }
  if (!thickness || !std::isfinite(*thickness) || !(*thickness > 0.0)) {
    return group.lengths.first();
  }
  const double need = *thickness + std::max(0.0, margin);
  if (const std::optional<double> length = standardLengthAtLeast(group, need)) {
    return length;
  }
  if (clamped != nullptr) {
    *clamped = true;
  }
  return group.lengths.last();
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
                                              const QList<FastenerBolt>& bolts,
                                              const FastenerPose& washerPose) {
  if (washer.size.isEmpty() || !(washer.thickness > 0.0) || !washerPose.known) {
    return std::nullopt;
  }
  const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  const auto unit = [](std::array<double, 3> axis) {
    const double length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (length > 1e-12) {
      for (double& value : axis) {
        value /= length;
      }
    }
    return axis;
  };
  const std::array<double, 3> washerAxis = unit(washerPose.axis);
  constexpr double kParallel = 1.0 - 1e-6;
  constexpr double kCoaxialDistance = 0.1; // mm

  const FastenerBolt* nearest = nullptr;
  double nearestDistance = std::numeric_limits<double>::infinity();
  for (const FastenerBolt& bolt : bolts) {
    if (bolt.size != washer.size || !bolt.pose.known) {
      continue;
    }
    if (!(bolt.currentLength > 0.0) || bolt.lengths.isEmpty()) {
      continue;
    }
    const std::array<double, 3> boltAxis = unit(bolt.pose.axis);
    if (std::abs(dot(washerAxis, boltAxis)) < kParallel) {
      continue;
    }
    const std::array<double, 3> delta{bolt.pose.origin[0] - washerPose.origin[0],
                                      bolt.pose.origin[1] - washerPose.origin[1],
                                      bolt.pose.origin[2] - washerPose.origin[2]};
    const double along = dot(delta, washerAxis);
    const std::array<double, 3> radial{delta[0] - washerAxis[0] * along,
                                       delta[1] - washerAxis[1] * along,
                                       delta[2] - washerAxis[2] * along};
    const double lateral = std::sqrt(dot(radial, radial));
    if (lateral > kCoaxialDistance) {
      continue;
    }
    const double distance = lateral * 1000.0 + std::abs(along);
    if (distance < nearestDistance) {
      nearest = &bolt;
      nearestDistance = distance;
    }
  }
  if (nearest == nullptr) {
    return std::nullopt;
  }
  const FastenerSizeGroup lengths{washer.size, 0.0, 0.0, 0.0, nearest->lengths, {}};
  const double need = nearest->currentLength + washer.thickness;
  const std::optional<double> target = standardLengthAtLeast(lengths, need);
  // Already long enough (or only the same row): leave the nearest bolt alone.
  if (!target || *target <= nearest->currentLength + 1e-9) {
    return std::nullopt;
  }
  return FastenerLink{nearest->occurrence, *target, nearest->component};
}

} // namespace mitcad
