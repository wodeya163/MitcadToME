// SPDX-License-Identifier: MIT
#include "library/BoltConnectionGenerator.hpp"

#include <algorithm>
#include <cmath>

#include <QHash>
#include <QtMath>

#include "../framework/ModelMessages.hpp"

namespace mitcad::generator {
namespace {

const FastenerSizeGroup* groupOf(const FastenerTable& table, const QString& size) {
  for (const FastenerSizeGroup& group : table.groups) {
    if (group.size.compare(size.trimmed(), Qt::CaseInsensitive) == 0) {
      return &group;
    }
  }
  return nullptr;
}

QJsonObject sizeOf(const QJsonObject& answer) {
  return answer.value(QStringLiteral("sizes")).toArray().isEmpty()
             ? QJsonObject()
             : answer.value(QStringLiteral("sizes")).toArray().first().toObject();
}

QString selectedFit(const QJsonObject& size, const QString& wanted) {
  const QJsonObject clearance = size.value(QStringLiteral("clearance")).toObject();
  if (clearance.value(wanted).isDouble()) {
    return wanted;
  }
  if (clearance.value(QStringLiteral("normal")).isDouble()) {
    return QStringLiteral("normal");
  }
  return clearance.isEmpty() ? QString() : clearance.begin().key();
}

HeadSeat inferredHead(const QString& boltName) {
  const QString name = boltName.toLower();
  if (name.contains(QStringLiteral("countersunk")) || name.contains(QStringLiteral("沉头")) ||
      name.contains(QStringLiteral("flat head")) || name.contains(QStringLiteral("socket flat"))) {
    return HeadSeat::Countersink;
  }
  if (name.contains(QStringLiteral("socket head")) || name.contains(QStringLiteral("内六角")) ||
      name.contains(QStringLiteral("allen"))) {
    return HeadSeat::Counterbore;
  }
  return HeadSeat::Plain;
}

BoltConnectionPlan refused(QString text) {
  BoltConnectionPlan plan;
  plan.error = std::move(text);
  return plan;
}

} // namespace

QString boltConnectionModuleId() { return QStringLiteral("mitcad.generator.bolt-connection"); }
QString boltConnectionModuleName() { return QStringLiteral("Bolted Connection"); }
QString boltConnectionModuleVersion() { return QStringLiteral("1.0.0"); }

QString coarseMetricThread(const QString& size) {
  const QString wanted = size.trimmed().toUpper();
  static const QHash<QString, QString> pitches{
      {QStringLiteral("M1.6"), QStringLiteral("0.35")}, {QStringLiteral("M2"), QStringLiteral("0.4")},
      {QStringLiteral("M2.5"), QStringLiteral("0.45")}, {QStringLiteral("M3"), QStringLiteral("0.5")},
      {QStringLiteral("M4"), QStringLiteral("0.7")},   {QStringLiteral("M5"), QStringLiteral("0.8")},
      {QStringLiteral("M6"), QStringLiteral("1")},     {QStringLiteral("M8"), QStringLiteral("1.25")},
      {QStringLiteral("M10"), QStringLiteral("1.5")},  {QStringLiteral("M12"), QStringLiteral("1.75")},
      {QStringLiteral("M14"), QStringLiteral("2")},    {QStringLiteral("M16"), QStringLiteral("2")},
      {QStringLiteral("M20"), QStringLiteral("2.5")},  {QStringLiteral("M24"), QStringLiteral("3")},
  };
  const auto found = pitches.constFind(wanted);
  return found == pitches.cend() ? QString() : QStringLiteral("%1x%2").arg(wanted, found.value());
}

BoltConnectionPlan planBoltConnection(const BoltConnectionRequest& request) {
  const FastenerSizeGroup* group = groupOf(request.bolts, request.size);
  if (!group || !(group->diameter > 0.0) || group->lengths.isEmpty()) {
    return refused(QObject::tr("Choose a size the bolt family offers."));
  }
  if (!std::isfinite(request.grip) || !(request.grip > 0.0)) {
    return refused(QObject::tr("The clamped thickness is not known. Enter the grip length."));
  }

  BoltConnectionPlan plan;
  plan.size = group->size;
  plan.nominalDiameter = group->diameter;
  plan.grip = request.grip;
  plan.fit = request.fit.trimmed().isEmpty() ? QStringLiteral("normal") : request.fit.trimmed().toLower();
  plan.washerThickness = request.withWasher ? std::max(0.0, request.washerThickness) : 0.0;
  plan.nutHeight = request.withNut ? std::max(0.0, request.nutHeight) : 0.0;
  const double protrusion = std::max(0.0, request.protrusion);
  const QJsonObject sizes = sizeOf(request.holeSizes);
  if (sizes.isEmpty()) {
    return refused(QObject::tr("No standard hole table is available for %1.").arg(plan.size));
  }

  if (request.holeMode == HoleMode::Clearance) {
    const QString fit = selectedFit(sizes, plan.fit);
    const double diameter = sizes.value(QStringLiteral("clearance")).toObject().value(fit).toDouble();
    if (fit.isEmpty() || !(diameter > 0.0)) {
      return refused(QObject::tr("The standard hole table has no %1 clearance fit for %2.")
                         .arg(plan.fit, plan.size));
    }
    plan.fit = fit;
    plan.holeDiameter = diameter;
    plan.drillDiameter = diameter;
    HeadSeat head = request.head;
    if (head == HeadSeat::FromBolt) {
      head = inferredHead(request.boltName);
    }
    if (head == HeadSeat::Counterbore) {
      const QJsonObject counterbore = sizes.value(QStringLiteral("counterbore")).toObject();
      const double d = counterbore.value(QStringLiteral("diameter")).toDouble();
      const double depth = counterbore.value(QStringLiteral("depth")).toDouble();
      if (!(d > diameter) || !(depth > 0.0)) {
        return refused(QObject::tr("The standard hole table has no counterbore for %1.").arg(plan.size));
      }
      plan.holeKind = {{QStringLiteral("type"), QStringLiteral("counterbore")},
                       {QStringLiteral("diameter"), d},
                       {QStringLiteral("depth"), depth}};
    } else if (head == HeadSeat::Countersink) {
      const QJsonObject countersink = sizes.value(QStringLiteral("countersink")).toObject();
      const double d = countersink.value(QStringLiteral("diameter")).toDouble();
      const double angle = countersink.value(QStringLiteral("angle")).toDouble(90.0);
      if (!(d > diameter) || !(angle > 0.0)) {
        return refused(QObject::tr("The standard hole table has no countersink for %1.").arg(plan.size));
      }
      plan.holeKind = {{QStringLiteral("type"), QStringLiteral("countersink")},
                       {QStringLiteral("diameter"), d},
                       {QStringLiteral("angle"), qDegreesToRadians(angle)}};
    }

    if (request.withNut) {
      if (!(plan.nutHeight > 0.0)) {
        plan.nutHeight = sizes.value(QStringLiteral("nut")).toObject().value(QStringLiteral("height")).toDouble();
      }
      if (!(plan.nutHeight > 0.0)) {
        return refused(QObject::tr("The nut height is not known; enter it or turn Nut off."));
      }
    }
    if (request.withWasher && !(plan.washerThickness > 0.0)) {
      plan.warnings << QObject::tr("The washer thickness was not measured; the bolt length excludes it.");
    }
    plan.requiredLength = plan.grip + plan.washerThickness + plan.nutHeight + protrusion;
  } else {
    plan.threadDesignation = coarseMetricThread(plan.size);
    if (plan.threadDesignation.isEmpty()) {
      return refused(QObject::tr("Choose a thread designation for a non-metric tapped hole."));
    }
    plan.fit.clear();
    plan.holeDiameter = sizes.value(QStringLiteral("thread_bore")).toDouble(plan.nominalDiameter);
    plan.drillDiameter = plan.holeDiameter;
    plan.requiredLength = plan.grip + protrusion;
    plan.warnings << QObject::tr("Tapped-hole thrust and thread engagement must be checked for the load.");
  }

  const std::optional<double> length = standardLengthAtLeast(*group, plan.requiredLength);
  if (!length) {
    plan.boltLength = group->lengths.last();
    plan.lengthClamped = true;
    plan.warnings << QObject::tr("The %1 family ends at %2 mm; the required length is %3 mm.")
                         .arg(plan.size)
                         .arg(plan.boltLength, 0, 'g', 6)
                         .arg(plan.requiredLength, 0, 'f', 2);
  } else {
    plan.boltLength = *length;
  }
  plan.row = fastenerRowName(*group, plan.boltLength);
  if (plan.row.isEmpty()) {
    return refused(QObject::tr("The %1 mm length has no row in the bolt family.")
                       .arg(plan.boltLength, 0, 'g', 6));
  }
  plan.ok = true;
  return plan;
}

} // namespace mitcad::generator
