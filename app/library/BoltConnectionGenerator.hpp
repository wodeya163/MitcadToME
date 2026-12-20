// SPDX-License-Identifier: MIT
#pragma once

// The first design generator module: one bolted connection from a picked
// bearing face, its bolt family and the standard hole table. This is the
// versioned calculation boundary of the generator; commands only collect
// inputs and turn its plan into native holes, components and patterns.

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

#include "FastenerMatch.hpp"

namespace mitcad::generator {

inline constexpr int kBoltConnectionApiVersion = 1;

QString boltConnectionModuleId();
QString boltConnectionModuleName();
QString boltConnectionModuleVersion();

enum class HoleMode { Clearance, Tapped };
enum class HeadSeat { FromBolt, Plain, Counterbore, Countersink };

struct BoltConnectionRequest {
  FastenerTable bolts;
  QString size;
  double grip = 0.0;
  HoleMode holeMode = HoleMode::Clearance;
  QString fit = QStringLiteral("normal");
  HeadSeat head = HeadSeat::FromBolt;
  QString boltName;
  bool withNut = true;
  bool withWasher = true;
  double washerThickness = 0.0;
  double nutHeight = 0.0; // 0: read ISO 4032's height from holeSizes
  double protrusion = 2.0;
  QJsonObject holeSizes; // the model's `hole_sizes` answer for `size`
};

struct BoltConnectionPlan {
  bool ok = false;
  QString error;
  QString size;
  QString row;
  QString fit;
  QString threadDesignation;
  double nominalDiameter = 0.0;
  double grip = 0.0;
  double washerThickness = 0.0;
  double nutHeight = 0.0;
  double requiredLength = 0.0;
  double boltLength = 0.0;
  double holeDiameter = 0.0;
  double drillDiameter = 0.0;
  QJsonObject holeKind{{QStringLiteral("type"), QStringLiteral("simple")}};
  QStringList warnings;
  bool lengthClamped = false;
};

BoltConnectionPlan planBoltConnection(const BoltConnectionRequest& request);

// The coarse metric designation ("M6x1") used when a tapped hole is made.
// Empty for a non-metric size; the caller then asks for a thread.
QString coarseMetricThread(const QString& size);

} // namespace mitcad::generator
