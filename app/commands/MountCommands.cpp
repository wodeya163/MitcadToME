// SPDX-License-Identifier: MIT
// Place Part (mitcad#525; app/COMMANDS.md, "Component libraries"; the
// model's side in reference/linked-designs.md, "Mount frames"). Insert from Library starts
// it for a part whose manifest lists mount frames: a click on a face, a
// hole (its round face or rim) or a grid snaps the chosen frame to it, face
// to face, and the preview shows the part there (`mount_preview`, its shape
// `analysis_shape` `mount_preview`); Place (Enter) or Shift + click makes
// it (`insert_component` with `mount`: the part and the joint its frame
// asks for, in one undo step), and the panel stays for the next one. A
// selection made before Insert from Library that Place On takes is the
// pick (mitcad#1197: a hole's rim selected, the screw shown in it). Enter
// without a pick drops the part in at the origin as Insert from Library
// always did, to be joined later with Joint (its frames are joint origins
// of its component); before a pick the preview shows it there, following
// the card's options (mitcad#2868). Every frame but a hole's or a shaft's
// takes a flat face or a plane as any command does (the origin's planes,
// shown during the command, among them); a foot not over a baseplate grid
// stands there as a face frame. With Mount Frame left Automatic, a part
// with a grid clicked on the edge side face of a part with a grid of its
// pitch goes beside it by its facing edge frame (mitcad#3997: boards edge
// to edge, fronts flush, on the clicked cell); the edge is highlighted.
// On a grid a foot stands on, clicks choose several cells at once
// (mitcad#3997): a click on a free cell adds it, a click on a chosen one
// takes it out, a drag over a block of cells (the command's own, on the
// grid's plane) and Fill Free Cells add the free cells the footprint fits
// on, and Place makes them all in one undo step (GridCells.hpp); the cell
// under the pointer shows where the next one would go, and before a click
// the preview follows the pointer on the grid's plane whatever face is
// under it. Shift + click still places one at once.
#include "MountCommands.hpp"
#include "framework/ModelMessages.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QtLogging>
#include <QtMath>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp_Face.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Precision.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include "../browser/DocumentHost.hpp"
#include "../browser/DocumentSnapshot.hpp"
#include "../build/BuildModel.hpp"
#include "../files/Libraries.hpp"
#include "../framework/Command.hpp"
#include "../framework/CommandRegistry.hpp"
#include "../framework/Json.hpp"
#include "../framework/ModelShapes.hpp"
#include "../library/BoltConnectionGenerator.hpp"
#include "../library/FastenerMatch.hpp"
#include "../library/MountFrames.hpp"
#include "../library/PartOptions.hpp"
#include "CommandSupport.hpp"
#include "GridCells.hpp"

namespace mitcad {
namespace {

const QString kRoot = QStringLiteral("C0");
const QString kAt = QStringLiteral("at");
const QString kFrame = QStringLiteral("frame");
// Bolt length (mm) bound to the view's arrow handle; the closed table's row
// follows the nearest standard length.
const QString kLength = QStringLiteral("length");
// Protrusion / engagement allowance added to a measured grip or hole depth.
constexpr double kFastenerMargin = 2.0; // mm
const QString kToward = QStringLiteral("at_toward");
// The active component's occurrence path from the root, kept as the
// command starts ({path}): its own planes are Place On's.
const QString kActive = QStringLiteral("at_active");
// Mount Frame's first choice (mitcad#3997): the model chooses the frame,
// the first one or, on a grid part's edge, the facing edge frame. No frame
// can be named so (parentheses are no frame name's).
const QString kAutoFrame = QStringLiteral("(auto)");
// The face under the pointer before a click (mitcad#3997): kept with its
// place ("at_hover_pick", as a pick's), and what that face is ({item,
// edge: the plan's `edge` when it is an edge a grid component goes beside,
// cell: the cell last previewed}).
const QString kHover = QStringLiteral("at_hover");
const QString kHoverEdge = QStringLiteral("at_hover_edge");
// The new component's origins shown (mitcad#3997): off, a library
// component's origin and mount frames are hidden in the design.
const QString kShowOrigins = QStringLiteral("show_origins");
// The cells chosen on a grid a foot stands on (mitcad#3997, several at
// once): {"at": the pick's `mount.at` without where it was clicked (the
// grid's component), "zones": the grid's `zones` as the model gave them
// last (in the design), "cells": [[x, y], ...] the first cell of each
// placement chosen, from 0, in the order chosen, "click": [x, y] the cell
// the last click added (while it is the only one, that click places as
// before)}. Empty: no grid chosen, Place On's pick places as before.
const QString kCells = QStringLiteral("at_cells");
// The grid the pointer was last over ({at, zones}, as kCells'): before a
// click, a drag over it chooses its cells.
const QString kGrid = QStringLiteral("at_grid");
// A face under the pointer that places nothing ({item}, mitcad#3997): the
// model was asked once, and the preview stays where it was shown last.
const QString kHoverMiss = QStringLiteral("at_hover_miss");
// The pointer over the grid of the chosen cells (mitcad#3997): {cell: the
// first cell of the footprint a click there would add, or of the chosen
// placement under it, fit: "fits", "taken", "overlaps", "outside",
// "other_system" or "chosen"}; drawn over the view (viewZones), no preview.
const QString kPointer = QStringLiteral("at_pointer");
// A drag over the grid (mitcad#3997): {first, size} the block of cells
// between the cell under the press and the cell under the pointer, drawn
// over the view while the button is held.
const QString kDrag = QStringLiteral("at_drag");
// A Shift + click ({item}): it places its pick at once and leaves the
// chosen cells as they are.
const QString kOnce = QStringLiteral("at_once");
// The hidden input the card's Fill Free Cells and Clear Cells set
// ("fill", "clear"; their note row's actions, through
// DocumentHost::chooseInCommand), and that note row.
const QString kCellsAction = QStringLiteral("cells_action");
const QString kCellsActions = QStringLiteral("cells_actions");

using gridcells::Cell;

// The active component: where insert_component puts the part. Its path
// from the root ("" for the root), its placement in the design and name.
struct Active {
  QString component = kRoot;
  QString path;
  gp_Trsf world;
  QString name = shownComponentName(kRoot, QStringLiteral("Root"));
};

Active activeOf(const CommandContext& context) {
  Active active;
  QJsonObject components;
  try {
    components = context.queryObject({{QStringLiteral("query"), QStringLiteral("components")}});
  } catch (const std::exception&) {
    return active;
  }
  active.component = components.value(QStringLiteral("active")).toString(kRoot);
  for (const QJsonValue& value : components.value(QStringLiteral("components")).toArray()) {
    if (str(value.toObject(), "uid") == active.component) {
      active.name = shownComponentName(active.component, str(value.toObject(), "name"));
    }
  }
  if (active.component == kRoot) {
    return active;
  }
  // Its first placement, depth first as the tree lists them.
  bool found = false;
  std::function<void(const QJsonArray&, const QString&)> walk = [&](const QJsonArray& level, const QString& parent) {
    for (const QJsonValue& value : level) {
      if (found) {
        return;
      }
      const QJsonObject node = value.toObject();
      const QString path = parent.isEmpty() ? str(node, "uid") : parent + QLatin1Char('/') + str(node, "uid");
      if (str(node, "component") == active.component) {
        active.path = path;
        active.world = trsfOf(node.value(QStringLiteral("world")).toArray());
        found = true;
        return;
      }
      walk(node.value(QStringLiteral("children")).toArray(), path);
    }
  };
  walk(components.value(QStringLiteral("occurrences")).toArray(), QString());
  return active;
}

// An item's occurrence path from the active component; none when the item
// is not inside it.
std::optional<QString> pathFromActive(const SelectionItem& item, const Active& active) {
  if (active.path.isEmpty()) {
    return item.occurrence;
  }
  if (item.occurrence == active.path) {
    return QString();
  }
  if (item.occurrence.startsWith(active.path + QLatin1Char('/'))) {
    return item.occurrence.mid(active.path.size() + 1);
  }
  return std::nullopt;
}

QJsonArray xyzJson(double x, double y, double z) { return QJsonArray{x, y, z}; }

// The part's frames as the manifest lists them.
QVector<MountFrameInfo> framesOf(const MountPart& part) { return mountFramesOf(part.frames); }

// A picked round hole/shaft: its bore diameter and axis in the active
// component's coordinates. A tapped hole keeps its geometric bore diameter for
// depth probing, and carries the thread's major diameter for Size matching.
struct HolePick {
  double diameter = 0.0;
  double radius = 0.0;
  gp_Pnt origin;
  gp_Dir axis;
  bool bore = true;
  bool tapped = false;
  double majorDiameter = 0.0;
  std::optional<double> depth;
};

std::optional<gp_Pnt> jsonPoint(const QJsonArray& values) {
  if (values.size() != 3) {
    return std::nullopt;
  }
  return gp_Pnt(values[0].toDouble(), values[1].toDouble(), values[2].toDouble());
}

bool sameLine(const gp_Pnt& a, const gp_Dir& da, const gp_Pnt& b, const gp_Dir& db) {
  if (std::abs(da.Dot(db)) < 1.0 - 1e-6) {
    return false;
  }
  const gp_Vec delta(a, b);
  const gp_Vec along = gp_Vec(da) * delta.Dot(gp_Vec(da));
  return (delta - along).Magnitude() <= 1e-4;
}

bool cylinderFaceIsBore(const TopoDS_Face& face, const BRepAdaptor_Surface& surface) {
  if (surface.GetType() != GeomAbs_Cylinder) {
    return false;
  }
  const double u = (surface.FirstUParameter() + surface.LastUParameter()) / 2.0;
  const double v = (surface.FirstVParameter() + surface.LastVParameter()) / 2.0;
  gp_Pnt point;
  gp_Vec normal;
  BRepGProp_Face(face).Normal(u, v, point, normal);
  const gp_Ax1 axis = surface.Cylinder().Axis();
  const gp_Vec out(axis.Location(), point);
  const gp_Vec direction(axis.Direction());
  const gp_Vec radial = out - direction * out.Dot(direction);
  return normal.Dot(radial) < 0.0;
}

std::optional<std::pair<double, double>> faceRange(const TopoDS_Face& face, const gp_Pnt& origin,
                                                   const gp_Dir& axis) {
  const BRepAdaptor_Surface surface(face);
  if (surface.GetType() != GeomAbs_Cylinder) {
    return std::nullopt;
  }
  const double u = (surface.FirstUParameter() + surface.LastUParameter()) / 2.0;
  gp_Pnt a;
  gp_Pnt b;
  try {
    a = surface.Value(u, surface.FirstVParameter());
    b = surface.Value(u, surface.LastVParameter());
  } catch (const Standard_Failure&) {
    return std::nullopt;
  }
  const double sa = gp_Vec(origin, a).Dot(gp_Vec(axis));
  const double sb = gp_Vec(origin, b).Dot(gp_Vec(axis));
  if (std::abs(sa - sb) <= 1e-6) {
    return std::nullopt;
  }
  return std::make_pair(std::min(sa, sb), std::max(sa, sb));
}

TopoDS_Shape placedBody(const SelectionItem& item, const CommandContext& context) {
  SelectionItem body;
  body.kind = SelectKind::Body;
  body.owner = item.owner;
  body.occurrence = item.occurrence;
  TopoDS_Shape shape = context.itemShape(body);
  if (!shape.IsNull()) {
    return shape;
  }
  const auto owned = context.bodyShape(item.owner);
  if (!owned) {
    return shape;
  }
  shape = owned->occt();
  const TopLoc_Location location = context.itemShape(item).Location();
  return location.IsIdentity() ? shape : shape.Moved(location);
}

std::optional<std::pair<double, double>> coaxialBoreRange(const SelectionItem& item, const HolePick& hole,
                                                          const CommandContext& context) {
  const TopoDS_Shape body = placedBody(item, context);
  if (body.IsNull()) {
    return std::nullopt;
  }
  std::optional<std::pair<double, double>> best;
  double bestSpan = 0.0;
  for (TopExp_Explorer faces(body, TopAbs_FACE); faces.More(); faces.Next()) {
    const TopoDS_Face face = TopoDS::Face(faces.Current());
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Cylinder || std::abs(surface.Cylinder().Radius() - hole.radius) > 1e-4) {
      continue;
    }
    const gp_Ax1 cylinder = surface.Cylinder().Axis();
    if (!sameLine(cylinder.Location(), cylinder.Direction(), hole.origin, hole.axis) ||
        !cylinderFaceIsBore(face, surface)) {
      continue;
    }
    const std::optional<std::pair<double, double>> range = faceRange(face, hole.origin, hole.axis);
    if (range && range->second - range->first > bestSpan) {
      best = range;
      bestSpan = range->second - range->first;
    }
  }
  return best;
}

// The material spanned by the picked bore along its axis. A parallel ray just
// outside the wall crosses the connected plate instead of staying in the hole
// void; intersecting its material intervals with the bore's axial range gives
// the grip thickness for a through hole and the available depth for a blind
// one.
std::optional<double> measuredBoreDepth(const SelectionItem& item, const HolePick& hole,
                                        const CommandContext& context) {
  const TopoDS_Shape body = placedBody(item, context);
  if (body.IsNull() || !(hole.radius > 0.0)) {
    return std::nullopt;
  }
  const std::optional<std::pair<double, double>> bore = coaxialBoreRange(item, hole, context);
  gp_Vec reference(1.0, 0.0, 0.0);
  if (std::abs(hole.axis.Dot(gp_Dir(reference))) > 0.9) {
    reference = gp_Vec(0.0, 1.0, 0.0);
  }
  gp_Vec radial = reference - gp_Vec(hole.axis) * reference.Dot(gp_Vec(hole.axis));
  if (radial.Magnitude() <= 1e-12) {
    return std::nullopt;
  }
  radial.Normalize();
  for (const double probe : {0.1, 0.25, 0.5}) {
    try {
      const gp_Pnt sample = hole.origin.Translated(radial * (hole.radius + probe));
      const gp_Lin line(gp_Ax1(sample, hole.axis));
      IntCurvesFace_ShapeIntersector hits;
      hits.Load(body, Precision::Confusion());
      hits.Perform(line, -1.0e6, 1.0e6);
      if (!hits.IsDone() || hits.NbPnt() < 2) {
        continue;
      }
      std::vector<double> positions;
      for (int i = 1; i <= hits.NbPnt(); ++i) {
        positions.push_back(hits.WParameter(i));
      }
      std::sort(positions.begin(), positions.end());
      positions.erase(std::unique(positions.begin(), positions.end(),
                                  [](double a, double b) { return std::abs(a - b) <= 1e-5; }),
                      positions.end());
      double best = -1.0;
      for (std::size_t i = 0; i + 1 < positions.size(); ++i) {
        const double low = positions[i];
        const double high = positions[i + 1];
        if (high - low <= 1e-6) {
          continue;
        }
        const gp_Pnt middle = sample.Translated(gp_Vec(hole.axis) * ((low + high) / 2.0));
        BRepClass3d_SolidClassifier inside(body, middle, Precision::Confusion());
        if (inside.State() != TopAbs_IN) {
          continue;
        }
        if (bore) {
          const double overlap = std::min(high, bore->second) - std::max(low, bore->first);
          if (overlap > best) {
            best = overlap;
          }
        } else {
          best = std::max(best, high - low);
        }
      }
      if (best > 1e-6) {
        return best;
      }
    } catch (const Standard_Failure&) {
      // Try another probe distance.
    }
  }
  return std::nullopt;
}

struct TappedInfo {
  double majorDiameter = 0.0;
  std::optional<double> depth;
};

// The model's threads query is the authoritative source of a tapped hole's
// major diameter. The report also carries the modelled thread's axis span,
// which is its available engagement depth.
std::optional<TappedInfo> tappedInfo(const SelectionItem& item, const HolePick& hole,
                                     const CommandContext& context) {
  QJsonArray threads;
  try {
    threads = context.query({{QStringLiteral("query"), QStringLiteral("threads")}}).toArray();
  } catch (const std::exception&) {
    return std::nullopt;
  }
  std::optional<TappedInfo> named;
  for (const QJsonValue& value : threads) {
    const QJsonObject thread = value.toObject();
    const double major = thread.value(QStringLiteral("major_diameter")).toDouble();
    if (!thread.value(QStringLiteral("internal")).toBool() || !(major > 0.0) ||
        str(thread, "body") != item.owner) {
      continue;
    }
    const std::optional<gp_Pnt> start = jsonPoint(thread.value(QStringLiteral("start")).toArray());
    const std::optional<gp_Pnt> end = jsonPoint(thread.value(QStringLiteral("end")).toArray());
    std::optional<TappedInfo> found;
    if (start && end) {
      found = TappedInfo{major, start->Distance(*end)};
    } else {
      found = TappedInfo{major, std::nullopt};
    }
    if (str(thread, "face") == item.name) {
      return found;
    }
    if (!named && (item.creatingFeature() == str(thread, "feature") ||
                   item.name.section(QLatin1Char(':'), 0, 0) == str(thread, "feature"))) {
      named = found;
    }
    if (start && end && start->Distance(*end) > 1e-6) {
      if (sameLine(*start, gp_Dir(gp_Vec(*start, *end)), hole.origin, hole.axis)) {
        return found;
      }
    }
  }
  return named;
}

std::optional<HolePick> holePick(const SelectionItem& item, const CommandContext& context,
                                 bool adaptive = true) {
  const auto axis = cmd::axisOf(item, context);
  if (!axis) {
    return std::nullopt;
  }
  const TopoDS_Shape shape = context.itemShape(item);
  if (shape.IsNull()) {
    return std::nullopt;
  }
  double radius = 0.0;
  bool bore = true;
  try {
    TopExp_Explorer faces(shape, TopAbs_FACE);
    if (faces.More()) {
      const TopoDS_Face face = TopoDS::Face(faces.Current());
      const BRepAdaptor_Surface surface(face);
      if (surface.GetType() == GeomAbs_Cylinder) {
        radius = surface.Cylinder().Radius();
        bore = cylinderFaceIsBore(face, surface);
      }
    }
    if (!(radius > 0.0)) {
      TopExp_Explorer edges(shape, TopAbs_EDGE);
      if (edges.More()) {
        const BRepAdaptor_Curve curve(TopoDS::Edge(edges.Current()));
        if (curve.GetType() == GeomAbs_Circle) {
          radius = curve.Circle().Radius();
        }
      }
    }
  } catch (const std::exception&) {
    return std::nullopt;
  }
  if (!(radius > 0.0)) {
    return std::nullopt;
  }
  HolePick hole;
  hole.diameter = radius * 2.0;
  hole.radius = radius;
  hole.origin = axis->first;
  hole.axis = axis->second;
  hole.bore = bore;
  if (!adaptive) {
    return hole;
  }
  if (item.kind == SelectKind::Edge && !coaxialBoreRange(item, hole, context)) {
    hole.bore = false;
  }
  const std::optional<TappedInfo> thread = hole.bore ? tappedInfo(item, hole, context) : std::nullopt;
  if (thread) {
    hole.tapped = true;
    hole.majorDiameter = thread->majorDiameter;
  }
  hole.depth = measuredBoreDepth(item, hole, context);
  if (thread && thread->depth) {
    hole.depth = hole.depth ? std::min(*hole.depth, *thread->depth) : thread->depth;
  }
  return hole;
}

// Whether the part is a bolt/stud family whose closed table groups by d and L.
bool isBoltFamily(const MountPart& part) {
  const FastenerTable table = fastenerTable(part.table);
  return table.ok && table.kind == FastenerKind::Bolt;
}

struct BoltLengthMatch {
  QString row;
  double length = 0.0;
  bool defaulted = false;
  bool clamped = false;
};

// Match the picked hole to a Size group and choose its initial standard length
// from the measured grip/engagement depth plus the end margin.
std::optional<BoltLengthMatch> matchBoltToHole(const MountPart& part, const HolePick& hole) {
  const FastenerTable table = fastenerTable(part.table);
  if (!table.ok || table.kind != FastenerKind::Bolt || !hole.bore) {
    return std::nullopt;
  }
  const double diameter = hole.tapped ? hole.majorDiameter : hole.diameter;
  const FastenerSizeGroup* group = matchFastenerSize(table, diameter, hole.tapped);
  if (!group || group->lengths.isEmpty()) {
    return std::nullopt;
  }
  bool clamped = false;
  const std::optional<double> length =
      fastenerLengthForThickness(*group, hole.depth, kFastenerMargin, &clamped);
  if (!length) {
    return std::nullopt;
  }
  const QString row = fastenerRowName(*group, *length);
  if (row.isEmpty()) {
    return std::nullopt;
  }
  return BoltLengthMatch{row, *length, !hole.depth.has_value(), clamped};
}

// Resolved bolt family for the part: the parsed table, the chosen Size group
// index (-1 when none) and the current closed row's length.
struct BoltMatch {
  FastenerTable table;
  int group = -1;
  std::optional<double> length;
};

BoltMatch boltMatch(const MountPart& part) {
  BoltMatch out;
  out.table = fastenerTable(part.table);
  if (!out.table.ok) {
    return out;
  }
  const QString row = str(part.library, "config");
  for (int i = 0; i < out.table.groups.size(); ++i) {
    if (const std::optional<double> length = lengthOfRow(out.table.groups[i], row)) {
      out.group = i;
      out.length = length;
      return out;
    }
  }
  out.group = 0; // no closed row chosen yet: first Size group
  return out;
}

// Snap the dragged target to the group's nearest standard length and write the
// closed row back. Returns the chosen standard length (nullopt when none).
std::optional<double> applyBoltLength(MountPart& part, const BoltMatch& match, double target) {
  if (match.group < 0) {
    return std::nullopt;
  }
  const FastenerSizeGroup& group = match.table.groups[match.group];
  const std::optional<double> length = nearestStandardLength(group, target);
  if (!length) {
    return std::nullopt;
  }
  const QString row = fastenerRowName(group, *length);
  if (row.isEmpty()) {
    return std::nullopt;
  }
  part.library.insert(QStringLiteral("config"), row);
  return length;
}

// Family by the first segment of a linked part's library path
// ("screws/…", "nuts/…", "washers/…").
FastenerKind linkFamilyOf(const QString& link) {
  const QString head = link.section(QLatin1Char('/'), 0, 0);
  if (head == QLatin1String("screws") || head == QLatin1String("bolts")) {
    return FastenerKind::Bolt;
  }
  if (head == QLatin1String("nuts")) {
    return FastenerKind::Nut;
  }
  if (head == QLatin1String("washers")) {
    return FastenerKind::Washer;
  }
  return FastenerKind::Other;
}

// Existing bolt occurrences in the design: their occurrence path, Size and the
// Length rows its closed table offers, read from the `configure` query.
FastenerPose poseOfWorld(const QJsonArray& rows) {
  FastenerPose pose;
  if (rows.size() < 3) {
    return pose;
  }
  const gp_Trsf world = trsfOf(rows);
  const gp_Pnt origin = gp_Pnt(0.0, 0.0, 0.0).Transformed(world);
  const gp_Dir axis(gp_Vec(0.0, 0.0, 1.0).Transformed(world));
  pose.origin = {origin.X(), origin.Y(), origin.Z()};
  pose.axis = {axis.X(), axis.Y(), axis.Z()};
  pose.known = true;
  return pose;
}

std::optional<FastenerPose> occurrencePose(const CommandContext& context, const QString& wanted) {
  QJsonObject comps;
  try {
    comps = context.queryObject({{QStringLiteral("query"), QStringLiteral("components")}});
  } catch (const std::exception&) {
    return std::nullopt;
  }
  std::optional<FastenerPose> found;
  std::function<void(const QJsonArray&, const QString&)> walk = [&](const QJsonArray& level,
                                                                    const QString& parent) {
    for (const QJsonValue& value : level) {
      const QJsonObject node = value.toObject();
      const QString path = parent.isEmpty() ? str(node, "uid")
                                            : parent + QLatin1Char('/') + str(node, "uid");
      if (path == wanted) {
        found = poseOfWorld(node.value(QStringLiteral("world")).toArray());
        return;
      }
      walk(node.value(QStringLiteral("children")).toArray(), path);
      if (found) {
        return;
      }
    }
  };
  walk(comps.value(QStringLiteral("occurrences")).toArray(), QString());
  return found;
}

QList<FastenerBolt> existingBolts(const CommandContext& context) {
  QJsonObject comps;
  try {
    comps = context.queryObject({{QStringLiteral("query"), QStringLiteral("components")}});
  } catch (const std::exception&) {
    return {};
  }

  struct ExistingComponent {
    QString link;
    QJsonObject library;
  };
  QHash<QString, ExistingComponent> componentOf;
  for (const QJsonValue& value : comps.value(QStringLiteral("components")).toArray()) {
    const QJsonObject component = value.toObject();
    componentOf.insert(str(component, "uid"),
                       ExistingComponent{str(component, "link"),
                                         component.value(QStringLiteral("library")).toObject()});
  }
  QList<FastenerBolt> bolts;
  std::function<void(const QJsonArray&, const QString&)> walk = [&](const QJsonArray& level,
                                                                    const QString& parent) {
    for (const QJsonValue& value : level) {
      const QJsonObject node = value.toObject();
      const QString path = parent.isEmpty() ? str(node, "uid")
                                            : parent + QLatin1Char('/') + str(node, "uid");
      const QString component = str(node, "component");
      const ExistingComponent existing = componentOf.value(component);
      if (linkFamilyOf(existing.link) == FastenerKind::Bolt) {
        QJsonObject configure;
        try {
          configure = context.queryObject({{QStringLiteral("query"), QStringLiteral("configure")},
                                           {QStringLiteral("component"), component}});
        } catch (const std::exception&) {
          configure = QJsonObject();
        }
        OptionsAnswer answer = optionsAnswer(configure);
        // Library parts inserted through Place Component are kept as library
        // instances, not as a design's configurable component. Query the
        // actual library definition to read the complete Size/Length choices.
        if (answer.options.isEmpty()) {
          const QJsonObject library = existing.library;
          QJsonObject libraryInput{
              {QStringLiteral("id"), str(library, "library")},
              {QStringLiteral("component"), str(library, "component")},
              {QStringLiteral("url"), str(library, "url")},
              {QStringLiteral("rev"), str(library, "rev")},
          };
          const QString config = str(library, "config");
          if (!config.isEmpty()) {
            libraryInput.insert(QStringLiteral("config"), config);
          }
          try {
            configure = context.queryObject(
                {{QStringLiteral("query"), QStringLiteral("configure")}, {QStringLiteral("library"), libraryInput}});
            answer = optionsAnswer(configure);
          } catch (const std::exception&) {
            answer = OptionsAnswer();
          }
        }
        FastenerBolt bolt;
        bolt.occurrence = path;
        bolt.component = component;
        bolt.pose = poseOfWorld(node.value(QStringLiteral("world")).toArray());
        if (const PartOption* size = answer.option(QStringLiteral("Size"))) {
          bolt.size = size->valueText;
        }
        if (const PartOption* length = answer.option(QStringLiteral("Length"))) {
          bolt.currentLength = length->value;
          if (!std::isfinite(bolt.currentLength)) {
            bolt.currentLength = constantNumber(length->valueText, length->unit);
          }
          for (const OptionValueChoice& choice : length->values) {
            double candidate = choice.value;
            if (!std::isfinite(candidate)) {
              candidate = constantNumber(choice.text, length->unit);
            }
            if (std::isfinite(candidate)) {
              bolt.lengths.append(candidate);
            }
          }
        }
        // The instance's selected row is authoritative when the library
        // query returned the source default rather than the placed variant.
        const QString row = str(existing.library, "config");
        if (!row.isEmpty()) {
          const QString configuredSize = row.section(QLatin1Char('x'), 0, 0);
          if (!configuredSize.isEmpty()) {
            bolt.size = configuredSize;
          }
          const double configuredLength = constantNumber(row.section(QLatin1Char('x'), 1), QStringLiteral("mm"));
          if (std::isfinite(configuredLength) && configuredLength > 0.0) {
            bolt.currentLength = configuredLength;
          }
        }
        if (!bolt.size.isEmpty()) {
          bolts.append(bolt);
        }
      }
      walk(node.value(QStringLiteral("children")).toArray(), path);
    }
  };
  walk(comps.value(QStringLiteral("occurrences")).toArray(), QString());
  return bolts;
}

std::optional<double> placedThickness(const QStringList& bodies, const CommandContext& context) {
  double thickest = 0.0;
  for (const QString& body : bodies) {
    const auto shape = context.bodyShape(body);
    if (!shape) {
      continue;
    }
    Bnd_Box box;
    BRepBndLib::Add(shape->occt(), box);
    if (box.IsVoid()) {
      continue;
    }
    double x0 = 0.0;
    double y0 = 0.0;
    double z0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double z1 = 0.0;
    box.Get(x0, y0, z0, x1, y1, z1);
    thickest = std::max(thickest, z1 - z0);
  }
  return thickest > 1e-6 ? std::optional<double>(thickest) : std::nullopt;
}

// After a washer is placed: push the nearest coaxial same-Size bolt one
// standard length up so it clears the measured washer thickness. The
// library's compact table has no physical h field, so the placed solid is the
// authoritative thickness for that washer instance.
void linkWasherBolt(const MountPart& part, DocumentHost& host, const CommandContext& context,
                    const QString& washerOccurrence, const QStringList& washerBodies) {
  const FastenerTable table = fastenerTable(part.table);
  const FastenerKind family = !part.path.isEmpty() ? linkFamilyOf(part.path) : table.kind;
  if (family != FastenerKind::Washer) {
    return;
  }
  const QString washerSize = str(part.library, "config");
  const std::optional<double> thickness = placedThickness(washerBodies, context);
  if (washerSize.isEmpty() || !thickness) {
    return;
  }
  FastenerSizeGroup washer;
  washer.size = washerSize;
  washer.thickness = *thickness;

  if (washerOccurrence.isEmpty()) {
    return;
  }
  const std::optional<FastenerPose> washerPose = occurrencePose(context, washerOccurrence);
  if (!washerPose) {
    return;
  }
  const QList<FastenerBolt> bolts = existingBolts(context);
  const std::optional<FastenerLink> link = linkBoltForWasher(washer, bolts, *washerPose);
  if (!link) {
    return;
  }

  const double target = link->targetLength;
  const QString lengthText = std::abs(target - qRound(target)) < 1e-9
                                 ? QString::number(qRound(target))
                                 : QString::number(target, 'g', 4);
  const QString row = QStringLiteral("%1x%2").arg(washerSize, lengthText);
  QJsonObject command{
      {QStringLiteral("cmd"), QStringLiteral("update_library_parts")},
      {QStringLiteral("changes"),
       QJsonArray{QJsonObject{{QStringLiteral("component"), link->component},
                              {QStringLiteral("config"), row}}}},
  };
  QJsonObject result;
  if (host.runModelCommand(command, &result)) {
    qInfo().noquote() << QStringLiteral("Washer %1 linked bolt %2 to row %3")
                         .arg(washerSize, link->occurrence, row);
    host.showStatus(QObject::tr("Adjusted the coaxial %1 bolt to %2 mm for the washer.")
                        .arg(washerSize, lengthText),
                    NoticeLevel::Information);
  } else {
    qInfo().noquote() << QStringLiteral("Adaptive washer linked row failed: %1 %2")
                             .arg(row, compactJson(result));
  }
}

// The frame chosen (the first when none is, or Automatic).
MountFrameInfo chosenFrame(const MountPart& part, const CommandState& state) {
  const QVector<MountFrameInfo> frames = framesOf(part);
  for (const MountFrameInfo& frame : frames) {
    if (frame.name == state.choice(kFrame)) {
      return frame;
    }
  }
  return frames.isEmpty() ? MountFrameInfo() : frames.first();
}

// Whether the component has a grid frame (a board): Automatic may then
// place it beside another by its edge frames (mitcad#3997).
bool hasGrid(const MountPart& part) {
  for (const MountFrameInfo& frame : framesOf(part)) {
    if (frame.kind == QStringLiteral("grid")) {
      return true;
    }
  }
  return false;
}

// A frame chosen by hand in Mount Frame (not Automatic): the placement
// goes by it (mitcad#3997: no edge placement).
bool frameByHand(const MountPart& part, const CommandState& state) {
  const QString chosen = state.choice(kFrame);
  if (chosen.isEmpty() || chosen == kAutoFrame) {
    return false;
  }
  for (const MountFrameInfo& frame : framesOf(part)) {
    if (frame.name == chosen) {
      return true;
    }
  }
  return false;
}

cmd::Choices frameChoices(const MountPart& part) {
  cmd::Choices choices;
  if (!framesOf(part).isEmpty()) {
    choices.append({kAutoFrame, QString::fromLatin1(QT_TRANSLATE_NOOP("Choice", "Automatic"))});
  }
  for (const MountFrameInfo& frame : framesOf(part)) {
    choices.append({frame.name, mountFrameLabel(frame)});
  }
  return choices;
}

// What a click takes for the frame chosen: an axis (a hole's round face or
// rim, an axis) for a hole or shaft frame; else a flat face, or a plane of
// the active component itself (its origin's, construction planes). A foot
// takes any face (a baseplate's grid is under its cells' faces). The frames
// of the components already placed leave the click to the face under them:
// joint origins that lie in a grid's cells, and a board's edge frames, which
// lie in its side faces (mitcad#3997: a click there took the frame every
// other time and laid the new board on it as on a plane).
SelectFilter takesFor(const MountPart& part, const CommandState& state) {
  const QString kind = chosenFrame(part, state).kind;
  if (mountTakesAxes(kind)) {
    return SelectFilter(SelectKind::Face | SelectKind::Edge | SelectKind::Axis);
  }
  return SelectFilter(SelectKind::Face | SelectKind::Plane);
}

bool takes(const MountPart& part, const SelectionItem& item, const CommandState& state) {
  const QString kind = chosenFrame(part, state).kind;
  if (mountTakesAxes(kind)) {
    return item.kind == SelectKind::Axis || (item.kind == SelectKind::Edge && cmd::isCircular(item)) ||
           (item.kind == SelectKind::Face && cmd::isAxial(item));
  }
  const bool ownPlane = item.kind == SelectKind::Plane &&
                        item.occurrence == state.object(kActive).value(QStringLiteral("path")).toString();
  if (kind == QStringLiteral("foot")) {
    return item.kind == SelectKind::Face || ownPlane;
  }
  return (item.kind == SelectKind::Face || ownPlane) && cmd::isPlanar(item);
}

// `mount.at` of the pick: the item's path from the active component, the
// geometry, where it was clicked and the way towards the viewer then, both
// in the active component's coordinates. None without a pick (a drop-in);
// with `problem` set when the pick is not inside the active component. The
// face under the pointer before a click with `key` kHover (mitcad#3997).
std::optional<QJsonObject> atOf(const MountPart& /*part*/, const CommandState& state, const CommandContext& context,
                                QString& problem, const QString& key = kAt) {
  const Selection& items = state.items(key);
  if (items.isEmpty()) {
    return std::nullopt;
  }
  const SelectionItem& item = items.first();
  const Active active = activeOf(context);
  const std::optional<QString> path = pathFromActive(item, active);
  if (!path) {
    problem = QObject::tr("%1 is not in %2, where the component goes.").arg(context.itemText(item), active.name);
    return std::nullopt;
  }
  QJsonObject at{{QStringLiteral("geometry"), item.reference()}};
  if (!path->isEmpty()) {
    at.insert(QStringLiteral("occurrence"), *path);
  }
  const gp_Trsf back = active.world.Inverted();
  if (const std::optional<gp_Pnt> point = build::pickPoint(key, state, context)) {
    const gp_Pnt local = point->Transformed(back);
    at.insert(QStringLiteral("point"), xyzJson(local.X(), local.Y(), local.Z()));
  }
  // The way towards the viewer where it was clicked, or where the pointer
  // is (mitcad#3997: a foot's cell is where that way meets the grid).
  const QJsonObject toward = state.object(key == kAt ? kToward : key + QStringLiteral("_toward"));
  const QJsonArray xyz = toward.value(QStringLiteral("toward")).toArray();
  if (str(toward, "item") == item.logDescription() && xyz.size() == 3) {
    const gp_Vec way = gp_Vec(xyz[0].toDouble(), xyz[1].toDouble(), xyz[2].toDouble()).Transformed(back);
    if (way.Magnitude() > 1e-12) {
      at.insert(QStringLiteral("toward"), xyzJson(way.X(), way.Y(), way.Z()));
    }
  }
  return at;
}

// insert_component's fields (also mount_preview's): the part, and with a
// pick its placement by the frame chosen.
QJsonObject fieldsOf(const MountPart& part, const CommandState& state, const std::optional<QJsonObject>& at) {
  QJsonObject fields{{QStringLiteral("library"), part.library}, {QStringLiteral("link"), part.link}};
  if (!part.parameters.isEmpty()) {
    fields.insert(QStringLiteral("parameters"), part.parameters); // mitcad#810
  }
  // Its origin and mount frames shown in the design (mitcad#3997); left
  // out, the model hides a library component's.
  if (state.checked(kShowOrigins)) {
    fields.insert(QStringLiteral("show_origins"), true);
  }
  if (!at) {
    return fields;
  }
  QJsonObject mount{{QStringLiteral("at"), *at}};
  // Automatic leaves the frame to the model (mitcad#3997): the first, or
  // a grid part's facing edge frame on another's edge.
  if (frameByHand(part, state)) {
    mount.insert(QStringLiteral("frame"), state.choice(kFrame));
  }
  if (cmd::nonZero(state, QStringLiteral("rotate"))) {
    mount.insert(QStringLiteral("rotate"), state.expression(QStringLiteral("rotate")));
  }
  if (cmd::nonZero(state, QStringLiteral("offset"))) {
    mount.insert(QStringLiteral("offset"), state.expression(QStringLiteral("offset")));
  }
  if (state.checked(QStringLiteral("flip"))) {
    mount.insert(QStringLiteral("flip"), true);
  }
  fields.insert(QStringLiteral("mount"), mount);
  return fields;
}

QString problemsOf(const QJsonObject& answer) {
  QStringList texts;
  for (const QJsonValue& problem : answer.value(QStringLiteral("problems")).toArray()) {
    texts << mitcad::modelMessage(problem.toString());
  }
  return texts.join(QLatin1Char(' '));
}

// The cells a foot takes, for people, counted from 1 (mitcad#3997; the
// model counts from 0): "cell (3, 1)", "cells 3–4 of row 1", "cells 1–2 of
// column 2", "cells (1, 1) to (2, 2)".
QString gridCellsText(const QJsonValue& first, const QJsonValue& size) {
  const QJsonArray cell = first.toArray();
  const QJsonArray footprint = size.toArray();
  const int x = cell.at(0).toInt() + 1;
  const int y = cell.at(1).toInt() + 1;
  const int w = std::max(1, footprint.at(0).toInt(1));
  const int h = std::max(1, footprint.at(1).toInt(1));
  const QString dash(QChar(0x2013));
  if (w == 1 && h == 1) {
    return QStringLiteral("cell (%1, %2)").arg(x).arg(y);
  }
  if (h == 1) {
    return QStringLiteral("cells %1%2%3 of row %4").arg(x).arg(dash).arg(x + w - 1).arg(y);
  }
  if (w == 1) {
    return QStringLiteral("cells %1%2%3 of column %4").arg(y).arg(dash).arg(y + h - 1).arg(x);
  }
  return QStringLiteral("cells (%1, %2) to (%3, %4)").arg(x).arg(y).arg(x + w - 1).arg(y + h - 1);
}

// Where a placement goes, for the panel and the log: "Baseplate:1, cells
// 1–2 of row 1" (`target.name`, a grid placement's cells from 1), "Board:1,
// edge RightEdge, cell 2 of 3" (an edge placement's target frame and the
// cell along it, counted from 1, of the edge's cells; mitcad#3997).
QString whereText(const QJsonObject& plan) {
  QString text = str(plan.value(QStringLiteral("target")).toObject(), "name");
  const QJsonObject grid = plan.value(QStringLiteral("grid")).toObject();
  if (!grid.isEmpty()) {
    text += QStringLiteral(", ") +
            gridCellsText(grid.value(QStringLiteral("cell")), grid.value(QStringLiteral("footprint")));
  }
  const QJsonObject edge = plan.value(QStringLiteral("edge")).toObject();
  if (!edge.isEmpty()) {
    const int cell = edge.value(QStringLiteral("cell")).toInt() + 1;
    const int cells = edge.value(QStringLiteral("cells")).toInt();
    text += QStringLiteral(", edge %1, cell %2 of %3").arg(str(edge, "frame")).arg(cell).arg(cells);
  }
  return text;
}

QJsonObject marker(const QString& label, const QJsonValue& point) {
  return {{QStringLiteral("label"), label}, {QStringLiteral("point"), point}};
}

std::vector<PreviewMarker> markersOf(const QJsonObject& report) {
  std::vector<PreviewMarker> markers;
  for (const QJsonValue& value : report.value(QStringLiteral("markers")).toArray()) {
    const QJsonObject entry = value.toObject();
    if (const std::optional<gp_Pnt> point = pointFrom(entry.value(QStringLiteral("point")))) {
      markers.push_back({str(entry, "label"), *point});
    }
  }
  return markers;
}

QString noPart() { return QObject::tr("Choose a component with mount frames in Insert from Library first."); }

// A point of an answer ([x, y, z]) as a vector.
gp_Vec vecOf(const QJsonValue& value) {
  const QJsonArray xyz = value.toArray();
  return xyz.size() == 3 ? gp_Vec(xyz[0].toDouble(), xyz[1].toDouble(), xyz[2].toDouble()) : gp_Vec();
}

// The cell of an edge (a plan's `edge`) under a point of the design: its
// offset from the first cell's centre along the edge in whole pitches, kept
// on the edge's cells (as the model counts it, mitcad#3997).
int edgeCellAt(const QJsonObject& edge, const gp_Pnt& point) {
  const gp_Vec start = vecOf(edge.value(QStringLiteral("start")));
  gp_Vec along = vecOf(edge.value(QStringLiteral("along")));
  const double pitch = edge.value(QStringLiteral("pitch")).toDouble();
  const int cells = edge.value(QStringLiteral("cells")).toInt();
  if (along.Magnitude() < 1e-12 || !(pitch > 0.0) || cells < 1) {
    return edge.value(QStringLiteral("cell")).toInt();
  }
  along.Normalize();
  const double offset = (gp_Vec(point.XYZ()) - start).Dot(along) / pitch;
  const long cell = std::lround(offset);
  return static_cast<int>(std::clamp<long>(cell, 0, cells - 1));
}

// The zones of an edge's cells over the view (mitcad#3997): each cell a
// segment one pitch long along the edge at the front, its boundaries
// across the face, in the inspection's target colour; the cell the
// placement takes outlined in the hover colour.
void addEdgeZones(Inspection& result, const QJsonObject& edge) {
  const gp_Vec start = vecOf(edge.value(QStringLiteral("start")));
  gp_Vec along = vecOf(edge.value(QStringLiteral("along")));
  gp_Vec across = vecOf(edge.value(QStringLiteral("across")));
  const double pitch = edge.value(QStringLiteral("pitch")).toDouble();
  const int cells = edge.value(QStringLiteral("cells")).toInt();
  const int chosen = edge.value(QStringLiteral("cell")).toInt();
  if (along.Magnitude() < 1e-12 || across.Magnitude() < 1e-12 || !(pitch > 0.0) || cells < 1 || cells > 10000) {
    return;
  }
  along.Normalize();
  across.Normalize();
  const double depth = pitch / 4.0; // a quarter cell across the face
  const auto at = [&](double cell, double inward) {
    return gp_Pnt((start + along * (cell * pitch) + across * inward).XYZ());
  };
  BRep_Builder builder;
  TopoDS_Compound zones;
  TopoDS_Compound current;
  builder.MakeCompound(zones);
  builder.MakeCompound(current);
  for (int i = 0; i < cells; ++i) {
    const double from = i - 0.5;
    const double to = i + 0.5;
    TopoDS_Compound& into = i == chosen ? current : zones;
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(from, 0.0), at(to, 0.0)).Edge());
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(from, 0.0), at(from, depth)).Edge());
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(to, 0.0), at(to, depth)).Edge());
    if (i == chosen) {
      builder.Add(into, BRepBuilderAPI_MakeEdge(at(from, depth), at(to, depth)).Edge());
    }
  }
  result.coloredEdges.emplace_back(zones, ColorRole::PreviewTarget);
  result.coloredEdges.emplace_back(current, ColorRole::Hover);
}

// A grid's frame of a `zones` answer (mitcad#3997): its origin and its unit
// x, y and z; false when the answer has none.
bool zonesFrame(const QJsonObject& zones, gp_Vec& origin, gp_Vec& x, gp_Vec& y, gp_Vec& z) {
  origin = vecOf(zones.value(QStringLiteral("origin")));
  x = vecOf(zones.value(QStringLiteral("x_axis")));
  y = vecOf(zones.value(QStringLiteral("y_axis")));
  z = vecOf(zones.value(QStringLiteral("z_axis")));
  if (x.Magnitude() < 1e-12 || y.Magnitude() < 1e-12 || z.Magnitude() < 1e-12) {
    return false;
  }
  x.Normalize();
  y.Normalize();
  z.Normalize();
  return true;
}

// The first cell of a foot's footprint under the pointer (mitcad#3997), as
// the model counts it: the pointer's way towards the viewer meets the
// grid's plane, the footprint centred there, kept on the cells.
QJsonArray gridCellAt(const QJsonObject& zones, gp_Pnt point, const std::optional<gp_Dir>& toward) {
  gp_Vec origin, x, y, z;
  const QJsonArray pitch = zones.value(QStringLiteral("pitch")).toArray();
  const QJsonArray cells = zones.value(QStringLiteral("cells")).toArray();
  const QJsonArray footprint = zones.value(QStringLiteral("footprint")).toArray();
  if (!zonesFrame(zones, origin, x, y, z) || pitch.size() != 2 || cells.size() != 2 || footprint.size() != 2) {
    return zones.value(QStringLiteral("cell")).toArray();
  }
  gp_Vec at(point.XYZ());
  if (toward) {
    const gp_Vec way(*toward);
    const double across = way.Dot(z);
    if (std::abs(across) > 1e-6) {
      at += way * ((origin - at).Dot(z) / across);
    }
  }
  const gp_Vec offset = at - origin;
  const auto first = [](double along, double step, int size, int count) {
    if (!(step > 0.0)) {
      return 0;
    }
    const long cell = std::lround(along / step - size / 2.0);
    return static_cast<int>(std::clamp<long>(cell, 0, std::max(0, count - size)));
  };
  return {first(offset.Dot(x), pitch.at(0).toDouble(), footprint.at(0).toInt(1), cells.at(0).toInt(1)),
          first(offset.Dot(y), pitch.at(1).toDouble(), footprint.at(1).toInt(1), cells.at(1).toInt(1))};
}

// A grid's cells over the view while a foot is placed on it (mitcad#3997),
// in the edge zones' style: every cell's outline on the grid's plane (dimmed
// when the grid's system does not fit the foot), the taken cells crossed,
// the cells the footprint would cover outlined in the hover colour, or in
// the error colour when it does not fit there. With `chosen` (mitcad#3997:
// several cells at once), the cells of each chosen placement (by its first
// cell) outlined so instead, in the error colour those `refused` holds.
void addGridZones(Inspection& result, const QJsonObject& zones, const std::vector<Cell>* chosen = nullptr,
                  const std::vector<Cell>* refused = nullptr) {
  gp_Vec origin, x, y, z;
  const QJsonArray pitch = zones.value(QStringLiteral("pitch")).toArray();
  const QJsonArray cells = zones.value(QStringLiteral("cells")).toArray();
  const QJsonArray cell = zones.value(QStringLiteral("cell")).toArray();
  const QJsonArray footprint = zones.value(QStringLiteral("footprint")).toArray();
  if (!zonesFrame(zones, origin, x, y, z) || pitch.size() != 2 || cells.size() != 2 || cell.size() != 2 ||
      footprint.size() != 2) {
    return;
  }
  const double px = pitch.at(0).toDouble();
  const double py = pitch.at(1).toDouble();
  const int nx = cells.at(0).toInt();
  const int ny = cells.at(1).toInt();
  if (!(px > 0.0) || !(py > 0.0) || nx < 1 || ny < 1 || nx > 10000 || ny > 10000) {
    return;
  }
  // A little above the cells, so that the lines are not lost in them.
  const gp_Vec lift = z * (std::min(px, py) / 200.0);
  const auto at = [&](double i, double j) { return gp_Pnt((origin + x * (i * px) + y * (j * py) + lift).XYZ()); };
  BRep_Builder builder;
  TopoDS_Compound grid;
  TopoDS_Compound taken;
  TopoDS_Compound wanted;
  builder.MakeCompound(grid);
  builder.MakeCompound(taken);
  builder.MakeCompound(wanted);
  for (int i = 0; i <= nx; ++i) {
    builder.Add(grid, BRepBuilderAPI_MakeEdge(at(i, 0), at(i, ny)).Edge());
  }
  for (int j = 0; j <= ny; ++j) {
    builder.Add(grid, BRepBuilderAPI_MakeEdge(at(0, j), at(nx, j)).Edge());
  }
  bool anyTaken = false;
  for (const QJsonValue& value : zones.value(QStringLiteral("taken")).toArray()) {
    const QJsonArray c = value.toArray();
    if (c.size() != 2) {
      continue;
    }
    const double i = c.at(0).toInt();
    const double j = c.at(1).toInt();
    builder.Add(taken, BRepBuilderAPI_MakeEdge(at(i, j), at(i + 1, j + 1)).Edge());
    builder.Add(taken, BRepBuilderAPI_MakeEdge(at(i + 1, j), at(i, j + 1)).Edge());
    anyTaken = true;
  }
  const auto outline = [&](TopoDS_Compound& into, double i0, double j0, double i1, double j1) {
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(i0, j0), at(i1, j0)).Edge());
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(i1, j0), at(i1, j1)).Edge());
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(i1, j1), at(i0, j1)).Edge());
    builder.Add(into, BRepBuilderAPI_MakeEdge(at(i0, j1), at(i0, j0)).Edge());
  };
  const int wide = std::max(1, footprint.at(0).toInt(1));
  const int high = std::max(1, footprint.at(1).toInt(1));
  const bool fitsSystem = zones.value(QStringLiteral("fits_system")).toBool(true);
  result.coloredEdges.emplace_back(grid, fitsSystem ? ColorRole::PreviewTarget : ColorRole::TextHidden);
  if (anyTaken) {
    result.coloredEdges.emplace_back(taken, ColorRole::DropRefused);
  }
  if (chosen == nullptr) {
    const double i0 = cell.at(0).toInt();
    const double j0 = cell.at(1).toInt();
    outline(wanted, i0, j0, i0 + wide, j0 + high);
    const bool fits = str(zones, "problem").isEmpty();
    result.coloredEdges.emplace_back(wanted, fits ? ColorRole::Hover : ColorRole::ErrorBorder);
    return;
  }
  TopoDS_Compound wrong;
  builder.MakeCompound(wrong);
  bool anyWanted = false;
  bool anyWrong = false;
  for (const Cell& first : *chosen) {
    const bool bad = refused != nullptr && std::find(refused->begin(), refused->end(), first) != refused->end();
    outline(bad ? wrong : wanted, first.x, first.y, first.x + wide, first.y + high);
    if (bad) {
      anyWrong = true;
    } else {
      anyWanted = true;
    }
  }
  if (anyWanted) {
    result.coloredEdges.emplace_back(wanted, ColorRole::Hover);
  }
  if (anyWrong) {
    result.coloredEdges.emplace_back(wrong, ColorRole::ErrorBorder);
  }
}

// The cells of a grid as JSON ([x, y], from 0) and back.
Cell cellOf(const QJsonValue& value) {
  const QJsonArray xy = value.toArray();
  return {xy.at(0).toInt(), xy.at(1).toInt()};
}

QJsonArray cellJson(const Cell& cell) { return QJsonArray{cell.x, cell.y}; }

std::vector<Cell> cellsOf(const QJsonValue& value) {
  std::vector<Cell> cells;
  for (const QJsonValue& entry : value.toArray()) {
    if (entry.toArray().size() == 2) {
      cells.push_back(cellOf(entry));
    }
  }
  return cells;
}

QJsonArray cellsJson(const std::vector<Cell>& cells) {
  QJsonArray out;
  for (const Cell& cell : cells) {
    out.append(cellJson(cell));
  }
  return out;
}

// A grid of a `zones` answer, for the chosen cells (mitcad#3997): its frame
// in the design, its pitch and cells, the footprint as turned and the cells
// taken; `ok` false when the answer has no grid.
struct GridOf {
  bool ok = false;
  gp_Vec origin;
  gp_Vec x;
  gp_Vec y;
  gp_Vec z;
  gridcells::Point pitch;
  Cell cells;
  Cell footprint{1, 1};
  std::vector<Cell> taken;
};

GridOf gridOf(const QJsonObject& zones) {
  GridOf grid;
  const QJsonArray pitch = zones.value(QStringLiteral("pitch")).toArray();
  const QJsonArray cells = zones.value(QStringLiteral("cells")).toArray();
  const QJsonArray footprint = zones.value(QStringLiteral("footprint")).toArray();
  if (!zonesFrame(zones, grid.origin, grid.x, grid.y, grid.z) || pitch.size() != 2 || cells.size() != 2 ||
      footprint.size() != 2) {
    return grid;
  }
  grid.pitch = {pitch.at(0).toDouble(), pitch.at(1).toDouble()};
  grid.cells = {cells.at(0).toInt(), cells.at(1).toInt()};
  grid.footprint = {std::max(1, footprint.at(0).toInt(1)), std::max(1, footprint.at(1).toInt(1))};
  grid.taken = cellsOf(zones.value(QStringLiteral("taken")));
  grid.ok = grid.pitch.x > 0.0 && grid.pitch.y > 0.0 && grid.cells.x >= 1 && grid.cells.y >= 1;
  return grid;
}

// Where a point of the design lies on the grid's plane, in mm along its x
// and y from its origin, moved along `toward` onto the plane first.
gridcells::Point onGridPlane(const GridOf& grid, const gp_Pnt& point, const std::optional<gp_Dir>& toward) {
  gp_Vec at(point.XYZ());
  if (toward) {
    const gp_Vec way(*toward);
    const double across = way.Dot(grid.z);
    if (std::abs(across) > 1e-6) {
      at += way * ((grid.origin - at).Dot(grid.z) / across);
    }
  }
  const gp_Vec offset = at - grid.origin;
  return {offset.Dot(grid.x), offset.Dot(grid.y)};
}

// `mount.at` of a placement on the cells from `first` (mitcad#3997): the
// grid's component as `base` names it, aimed at the middle of the
// footprint on the grid's plane, its way towards the viewer the grid's z,
// in the active component's coordinates.
QJsonObject cellAt(const QJsonObject& base, const GridOf& grid, const Cell& first, const Active& active) {
  const gridcells::Point middle = gridcells::blockMiddle(first, grid.footprint, grid.pitch);
  const gp_Trsf back = active.world.Inverted();
  const gp_Pnt local = gp_Pnt((grid.origin + grid.x * middle.x + grid.y * middle.y).XYZ()).Transformed(back);
  const gp_Vec way = grid.z.Transformed(back);
  QJsonObject at = base;
  at.insert(QStringLiteral("point"), xyzJson(local.X(), local.Y(), local.Z()));
  at.insert(QStringLiteral("toward"), xyzJson(way.X(), way.Y(), way.Z()));
  return at;
}

// Whether two `zones` answers are of one grid: its frame, pitch and cells.
bool sameGrid(const QJsonObject& a, const QJsonObject& b) {
  const GridOf one = gridOf(a);
  const GridOf two = gridOf(b);
  return one.ok && two.ok && (one.origin - two.origin).Magnitude() < 1e-6 && (one.x - two.x).Magnitude() < 1e-9 &&
         (one.y - two.y).Magnitude() < 1e-9 && one.cells == two.cells &&
         std::abs(one.pitch.x - two.pitch.x) < 1e-9 && std::abs(one.pitch.y - two.pitch.y) < 1e-9;
}

// A pick's `mount.at` without where it was clicked: the grid's component.
QJsonObject baseOf(QJsonObject at) {
  at.remove(QStringLiteral("point"));
  at.remove(QStringLiteral("toward"));
  return at;
}

std::vector<Cell> chosenCells(const CommandState& state) {
  return cellsOf(state.object(kCells).value(QStringLiteral("cells")));
}

// Why the chosen placements cannot be placed, in words, the cells counted
// from 1 (mitcad#3997); empty when they can.
QString cellProblemsText(const gridcells::Problems& problems) {
  QStringList texts;
  if (!problems.overlapping.empty()) {
    texts << QObject::tr("The chosen cells %1 overlap each other: click one of them to take it out.")
                 .arg(gridcells::listText(problems.overlapping));
  }
  if (!problems.onTaken.empty()) {
    texts << QObject::tr("The chosen cells %1 cover cells that are taken.").arg(gridcells::listText(problems.onTaken));
  }
  if (!problems.outside.empty()) {
    texts << QObject::tr("At the chosen cells %1 the component does not fit on the grid.")
                 .arg(gridcells::listText(problems.outside));
  }
  return texts.join(QLatin1Char(' '));
}

QString noCells() {
  return QObject::tr("No cells chosen: click free cells of the grid, drag over a block of them or press Fill Free "
                     "Cells.");
}

// The pointer's face before a click, when the preview follows it there
// (mitcad#3997): an edge a grid component goes beside, or a grid a foot
// stands on.
bool hoverShows(const CommandState& state) {
  const Selection& hovered = state.items(kHover);
  const QJsonObject known = state.object(kHoverEdge);
  return state.items(kAt).isEmpty() && !hovered.isEmpty() && str(known, "item") == hovered.first().logDescription() &&
         (!known.value(QStringLiteral("edge")).toObject().isEmpty() ||
          !known.value(QStringLiteral("zones")).toObject().isEmpty());
}

// The answer of a placement at the face under the pointer: its `edge`
// when that is an edge a grid component goes beside (and the placement
// fits), its `zones` when it is a grid a foot is placed on (fitting or not).
QJsonObject hoverAnswerOf(const MountPart& part, const CommandState& state, const CommandContext& context) {
  QString problem;
  const std::optional<QJsonObject> at = atOf(part, state, context, problem, kHover);
  if (!at) {
    return {};
  }
  QJsonObject request = fieldsOf(part, state, at);
  request.insert(QStringLiteral("query"), QStringLiteral("mount_preview"));
  QJsonObject out;
  try {
    const QJsonObject answer = context.queryObject(request);
    if (answer.value(QStringLiteral("problems")).toArray().isEmpty()) {
      out.insert(QStringLiteral("edge"), answer.value(QStringLiteral("edge")).toObject());
    }
    out.insert(QStringLiteral("zones"), answer.value(QStringLiteral("zones")).toObject());
  } catch (const std::exception&) {
  }
  return out;
}

// A point of the grid's plane in the design, from its place along the
// grid's x and y.
gp_Pnt gridPoint(const GridOf& grid, const gridcells::Point& on) {
  return gp_Pnt((grid.origin + grid.x * on.x + grid.y * on.y).XYZ());
}

// The grid's plane (in the design) as a plane for the view's pointer.
gp_Ax3 gridPlane(const GridOf& grid) {
  return gp_Ax3(gp_Pnt(grid.origin.XYZ()), gp_Dir(grid.z), gp_Dir(grid.x));
}

// The grid the pointer and a drag work on (mitcad#3997): that of the chosen
// cells, else the one the pointer was last over ({at, zones}, and the
// chosen "cells" with the first); empty when the frame is no foot.
QJsonObject workGrid(const MountPart& part, const CommandState& state) {
  if (part.library.isEmpty() || chosenFrame(part, state).kind != QStringLiteral("foot")) {
    return {};
  }
  const QJsonObject cells = state.object(kCells);
  if (!cells.value(QStringLiteral("zones")).toObject().isEmpty()) {
    return cells;
  }
  return state.object(kGrid);
}

// Before a click, the preview following the pointer over the grid it
// shows (mitcad#3997): the pointer's place on the grid's plane (`onPlane`,
// in the design) is the hover's point, the face the pointer first came onto
// is kept (the model is not asked again within the grid, whatever face of
// its tiles or of a component on it is under the pointer, or none: a gap, a
// hole); off the grid it stays where it was. True when the cell under it
// changed, so that the preview is computed again.
bool followGrid(CommandState& state, const CommandContext& context, const gp_Pnt& onPlane) {
  QJsonObject known = state.object(kHoverEdge);
  const QJsonObject zones = known.value(QStringLiteral("zones")).toObject();
  const GridOf grid = gridOf(zones);
  const Selection& hovered = state.items(kHover);
  if (!grid.ok || hovered.isEmpty() ||
      !gridcells::cellOn(onGridPlane(grid, onPlane, std::nullopt), grid.pitch, grid.cells)) {
    return false;
  }
  const QString described = hovered.first().logDescription();
  state.setObject(kHover + QStringLiteral("_pick"),
                  {{QStringLiteral("item"), described},
                   {QStringLiteral("point"), xyzJson(onPlane.X(), onPlane.Y(), onPlane.Z())}});
  const std::optional<gp_Dir> toward = context.towardViewer(onPlane);
  if (toward) {
    state.setObject(kHover + QStringLiteral("_toward"),
                    {{QStringLiteral("item"), described},
                     {QStringLiteral("toward"), xyzJson(toward->X(), toward->Y(), toward->Z())}});
  }
  const QJsonArray cell = gridCellAt(zones, onPlane, toward);
  if (cell == known.value(QStringLiteral("cell")).toArray()) {
    return false;
  }
  known.insert(QStringLiteral("cell"), cell);
  state.setObject(kHoverEdge, known);
  return true;
}

// The pointer moved over `item` (mitcad#3997): before a click, the preview
// follows it cell by cell over an edge a grid component goes beside (Mount
// Frame on Automatic, a component with a grid, no Rotate or Flip) and over
// a grid a foot stands on (its cells drawn, the footprint under the
// pointer's way to the grid's plane, the reason when it does not fit):
// true when the cell (or the face) changed, so that the preview is
// computed again; one model question when the pointer comes onto a face,
// the cells from the edge's or the grid's place after that. Once it shows
// a place, it stays there while the pointer is over no face (an edge, a
// gap, off the bodies) or over a face that places nothing, until another
// face places; over the grid it shows, any face is the grid's.
bool hoverPlacement(const MountPart& part, const SelectionItem& item, CommandState& state,
                    const CommandContext& context) {
  const bool had = hoverShows(state);
  const auto clear = [&state, had] {
    if (!state.items(kHover).isEmpty() || !state.object(kHoverEdge).isEmpty() ||
        !state.object(kHoverMiss).isEmpty()) {
      state.setItems(kHover, {});
      state.setObject(kHover + QStringLiteral("_pick"), {});
      state.setObject(kHover + QStringLiteral("_toward"), {});
      state.setObject(kHoverEdge, {});
      state.setObject(kHoverMiss, {});
    }
    return had;
  };
  const bool edgeMode = hasGrid(part) && !frameByHand(part, state) && !state.checked(QStringLiteral("flip")) &&
                        !cmd::nonZero(state, QStringLiteral("rotate"));
  const bool foot = chosenFrame(part, state).kind == QStringLiteral("foot");
  // Cells chosen on a grid (mitcad#3997): the preview shows them, the
  // pointer's cell is drawn over them (pointerOverCells).
  if (part.library.isEmpty() || !state.items(kAt).isEmpty() || !(edgeMode || foot) ||
      !state.object(kCells).isEmpty()) {
    return clear();
  }
  const bool edges = edgeMode && cmd::isPlanar(item);
  // No face that may place under the pointer: what is shown stays.
  if (!item.isValid() || item.kind != SelectKind::Face || !item.at || !(edges || foot)) {
    return false;
  }
  const QString described = item.logDescription();
  const QJsonArray xyz = build::pickRecord(item, context).value(QStringLiteral("point")).toArray();
  const std::optional<gp_Pnt> point =
      xyz.size() == 3 ? std::optional<gp_Pnt>(gp_Pnt(xyz[0].toDouble(), xyz[1].toDouble(), xyz[2].toDouble()))
                      : std::nullopt;
  const std::optional<gp_Dir> toward = point ? context.towardViewer(*point) : std::nullopt;
  QJsonObject known = state.object(kHoverEdge);
  // Over the grid the preview follows already: the cell where the
  // pointer's way meets the grid's plane, without asking the model again.
  if (had && foot && point) {
    const GridOf grid = gridOf(known.value(QStringLiteral("zones")).toObject());
    if (grid.ok) {
      const gridcells::Point on = onGridPlane(grid, *point, toward);
      if (gridcells::cellOn(on, grid.pitch, grid.cells)) {
        return followGrid(state, context, gridPoint(grid, on));
      }
    }
  }
  // A face asked about already that places nothing: as it was.
  if (had && str(state.object(kHoverMiss), "item") == described) {
    return false;
  }
  if (str(known, "item") != described) {
    // Asked about this face, what is shown kept until it answers a place.
    CommandState probe = state;
    probe.setItems(kHover, {item});
    build::recordPick(kHover, item, probe, context);
    probe.setObject(kHover + QStringLiteral("_toward"), {});
    if (toward) {
      probe.setObject(kHover + QStringLiteral("_toward"),
                      {{QStringLiteral("item"), described},
                       {QStringLiteral("toward"), xyzJson(toward->X(), toward->Y(), toward->Z())}});
    }
    const QJsonObject answer = hoverAnswerOf(part, probe, context);
    const QJsonObject edge = answer.value(QStringLiteral("edge")).toObject();
    const QJsonObject zones = answer.value(QStringLiteral("zones")).toObject();
    if (had && edge.isEmpty() && zones.isEmpty()) {
      state.setObject(kHoverMiss, {{QStringLiteral("item"), described}});
      qDebug().noquote() << QStringLiteral("Place Component pointer on a face that places nothing: the preview stays");
      return false;
    }
    state.setItems(kHover, {item});
    state.setObject(kHover + QStringLiteral("_pick"), probe.object(kHover + QStringLiteral("_pick")));
    state.setObject(kHover + QStringLiteral("_toward"), probe.object(kHover + QStringLiteral("_toward")));
    state.setObject(kHoverMiss, {});
    QJsonObject entry{{QStringLiteral("item"), described}, {QStringLiteral("edge"), edge},
                      {QStringLiteral("zones"), zones}};
    if (!edge.isEmpty()) {
      entry.insert(QStringLiteral("cell"), edge.value(QStringLiteral("cell")).toInt());
      qDebug().noquote() << QStringLiteral("Place Component pointer on edge %1 of %2 cells")
                                .arg(str(edge, "frame"))
                                .arg(edge.value(QStringLiteral("cells")).toInt());
    } else if (!zones.isEmpty()) {
      entry.insert(QStringLiteral("cell"), zones.value(QStringLiteral("cell")));
      // The grid a drag before a click chooses cells on (mitcad#3997),
      // kept when the pointer leaves it.
      QString problem;
      if (const std::optional<QJsonObject> at = atOf(part, state, context, problem, kHover)) {
        state.setObject(kGrid, {{QStringLiteral("at"), baseOf(*at)}, {QStringLiteral("zones"), zones}});
      }
      const QJsonArray cells = zones.value(QStringLiteral("cells")).toArray();
      qDebug().noquote() << QStringLiteral("Place Component pointer on a grid of %1 x %2 cells")
                                .arg(cells.at(0).toInt())
                                .arg(cells.at(1).toInt());
    }
    state.setObject(kHoverEdge, entry);
    return !edge.isEmpty() || !zones.isEmpty() || had;
  }
  // The same face: its cell from the edge's or the grid's place.
  state.setItems(kHover, {item});
  build::recordPick(kHover, item, state, context);
  if (toward) {
    state.setObject(kHover + QStringLiteral("_toward"),
                    {{QStringLiteral("item"), described},
                     {QStringLiteral("toward"), xyzJson(toward->X(), toward->Y(), toward->Z())}});
  }
  if (!point) {
    return false;
  }
  const QJsonObject edge = known.value(QStringLiteral("edge")).toObject();
  const QJsonObject zones = known.value(QStringLiteral("zones")).toObject();
  QJsonValue cell;
  if (!edge.isEmpty()) {
    cell = edgeCellAt(edge, *point);
  } else if (!zones.isEmpty()) {
    cell = gridCellAt(zones, *point, toward);
  } else {
    return false;
  }
  // An edge's cell is a number, a grid's its first cell's two.
  const auto key = [](const QJsonValue& value) {
    const QJsonArray pair = value.toArray();
    return value.isArray() ? QStringLiteral("%1,%2").arg(pair.at(0).toInt()).arg(pair.at(1).toInt())
                           : QString::number(value.toInt());
  };
  if (key(cell) == key(known.value(QStringLiteral("cell")))) {
    return false;
  }
  known.insert(QStringLiteral("cell"), cell);
  state.setObject(kHoverEdge, known);
  return true;
}

// The options it goes in with (mitcad#2778: the card's), for the log:
// "Size = 'double' (row Double)", "none (no row)".
QString optionsText(const MountPart& part) {
  QStringList options;
  for (auto it = part.parameters.constBegin(); it != part.parameters.constEnd(); ++it) {
    options << QStringLiteral("%1 = %2").arg(it.key(), it.value().toString());
  }
  const QString row = str(part.library, "config");
  return QStringLiteral("%1 (%2)").arg(options.isEmpty() ? QStringLiteral("none") : options.join(QStringLiteral(", ")),
                                       row.isEmpty() ? QStringLiteral("no row") : QStringLiteral("row %1").arg(row));
}

// A Shift + click that places its pick at once (mitcad#3997): the chosen
// cells are left for later.
bool placesOnce(const CommandState& state) {
  const Selection& items = state.items(kAt);
  return !items.isEmpty() && str(state.object(kOnce), "item") == items.first().logDescription();
}

// Whether the card shows the chosen cells (mitcad#3997): a foot on a grid
// that was clicked, or chosen on with a rectangle.
bool cellsShown(const MountPart& part, const CommandState& state) {
  return !part.library.isEmpty() && chosenFrame(part, state).kind == QStringLiteral("foot") &&
         !state.object(kCells).value(QStringLiteral("zones")).toObject().isEmpty();
}

// Whether the chosen cells place (mitcad#3997): not for a Shift + click,
// nor while the only cell is the one Place On's click chose, which places
// by that click as before.
bool byCells(const MountPart& part, const CommandState& state) {
  if (!cellsShown(part, state) || placesOnce(state)) {
    return false;
  }
  const QJsonObject cells = state.object(kCells);
  const std::vector<Cell> chosen = cellsOf(cells.value(QStringLiteral("cells")));
  const QJsonValue click = cells.value(QStringLiteral("click"));
  return !(chosen.size() == 1 && !state.items(kAt).isEmpty() && click.isArray() && cellOf(click) == chosen.front());
}

// The model's answer for a placement on the cells from `first`
// (`mount_preview`); empty when it cannot answer.
QJsonObject cellAnswer(const MountPart& part, const CommandState& state, const CommandContext& context,
                       const QJsonObject& base, const GridOf& grid, const Cell& first, const Active& active) {
  QJsonObject request = fieldsOf(part, state, cellAt(base, grid, first, active));
  request.insert(QStringLiteral("query"), QStringLiteral("mount_preview"));
  try {
    return context.queryObject(request);
  } catch (const std::exception&) {
    return {};
  }
}

// The grid of the chosen cells as the model gives it now (mitcad#3997: the
// footprint as Rotate and the options turn it, the cells taken), asked for
// a placement on the first chosen cell (none: the grid's first cell): its
// answer, the grid in `grid` (left as it was without one).
QJsonObject freshGrid(const MountPart& part, const CommandState& state, const CommandContext& context,
                      const QJsonObject& base, GridOf& grid, const std::vector<Cell>& chosen, const Active& active) {
  const Cell first = chosen.empty() ? Cell{0, 0} : chosen.front();
  QJsonObject answer = cellAnswer(part, state, context, base, grid, first, active);
  GridOf now = gridOf(answer.value(QStringLiteral("zones")).toObject());
  if (now.ok && now.footprint != grid.footprint) {
    // Turned since: aimed again at the middle of the footprint as it is.
    answer = cellAnswer(part, state, context, base, now, first, active);
    const GridOf again = gridOf(answer.value(QStringLiteral("zones")).toObject());
    if (again.ok) {
      now = again;
    }
  }
  if (now.ok) {
    grid = now;
  }
  return answer;
}

// A click on Place On (mitcad#3997): on a grid a foot stands on, the cells
// under it chosen, or taken out when they are a chosen placement's (the
// cell under the click in it); a Shift + click places its pick at once and
// leaves the chosen cells; any other pick leaves the grid and places as
// before.
void pickCells(const MountPart& part, const SelectionItem& item, CommandState& state, const CommandContext& context) {
  const Qt::KeyboardModifiers keys = context.pointerModifiers();
  if (keys.testFlag(Qt::ShiftModifier) && !keys.testFlag(Qt::ControlModifier)) {
    state.setObject(kOnce, {{QStringLiteral("item"), item.logDescription()}});
    return;
  }
  state.setObject(kOnce, {});
  QJsonObject zones;
  QString problem;
  std::optional<QJsonObject> at;
  if (!part.library.isEmpty()) {
    at = atOf(part, state, context, problem);
  }
  if (at && chosenFrame(part, state).kind == QStringLiteral("foot")) {
    QJsonObject request = fieldsOf(part, state, at);
    request.insert(QStringLiteral("query"), QStringLiteral("mount_preview"));
    try {
      zones = context.queryObject(request).value(QStringLiteral("zones")).toObject();
    } catch (const std::exception&) {
    }
  }
  const GridOf grid = gridOf(zones);
  if (!at || !grid.ok) {
    if (!state.object(kCells).isEmpty()) {
      qInfo().noquote() << QStringLiteral("Place Component cells: none, the pick is no grid's");
    }
    state.setObject(kCells, {});
    return;
  }
  const QJsonObject cells = state.object(kCells);
  std::vector<Cell> chosen;
  if (sameGrid(cells.value(QStringLiteral("zones")).toObject(), zones)) {
    chosen = cellsOf(cells.value(QStringLiteral("cells")));
    // The last click's cells, alone and refused there, give way to this
    // click, as one click's pick to the next always did.
    const QJsonValue click = cells.value(QStringLiteral("click"));
    if (cells.value(QStringLiteral("refused")).toBool() && chosen.size() == 1 && click.isArray() &&
        cellOf(click) == chosen.front()) {
      chosen.clear();
    }
  }
  const Cell first = cellOf(zones.value(QStringLiteral("cell")));
  Cell under = first;
  if (const std::optional<gp_Pnt> point = build::pickPoint(kAt, state, context)) {
    under = gridcells::cellUnder(onGridPlane(grid, *point, context.towardViewer(*point)), grid.pitch, grid.cells);
  }
  // Why the footprint does not fit where the click is (a taken cell, too
  // tall, another system): with other cells chosen, those cells are not
  // added and the card says why; alone, the click shows it as before.
  const QString refusal = str(zones, "problem");
  const bool onChosen = std::any_of(chosen.begin(), chosen.end(), [&](const Cell& placed) {
    return gridcells::inBlock(placed, grid.footprint, under);
  });
  const bool refusedHere = !refusal.isEmpty() && !onChosen && !chosen.empty();
  const bool added = !refusedHere && gridcells::toggle(chosen, grid.footprint, under, first);
  const QJsonObject base = baseOf(*at);
  QJsonObject next{{QStringLiteral("at"), base},
                   {QStringLiteral("zones"), zones},
                   {QStringLiteral("cells"), cellsJson(chosen)},
                   {QStringLiteral("click"), added ? QJsonValue(cellJson(first)) : QJsonValue()},
                   {QStringLiteral("refused"), added && !refusal.isEmpty()}};
  if (refusedHere) {
    next.insert(QStringLiteral("note"), mitcad::modelMessage(refusal));
  }
  state.setObject(kCells, next);
  state.setObject(kGrid, {{QStringLiteral("at"), base}, {QStringLiteral("zones"), zones}});
  state.setObject(kPointer, {}); // the next move tells the pointer's cell again
  if (refusedHere) {
    qInfo().noquote() << QStringLiteral("Place Component cells: not added (%1, %2): %3; %4 chosen: %5")
                             .arg(first.x + 1)
                             .arg(first.y + 1)
                             .arg(refusal)
                             .arg(static_cast<int>(chosen.size()))
                             .arg(gridcells::listText(chosen, 1000));
    return;
  }
  const Cell shown = added ? first : under;
  qInfo().noquote() << QStringLiteral("Place Component cells: %1 (%2, %3); %4 chosen: %5")
                           .arg(added ? QStringLiteral("added") : QStringLiteral("took out the cells over"))
                           .arg(shown.x + 1)
                           .arg(shown.y + 1)
                           .arg(static_cast<int>(chosen.size()))
                           .arg(gridcells::listText(chosen, 1000));
}

// The cells of a grid that may be chosen (an empty function: all; a
// rectangle's: those inside it), or none when that cannot be told.
using CellsAllowed = std::function<std::optional<std::function<bool(Cell)>>(const GridOf&)>;

// Adds to the chosen cells the free ones `allowedOn` gives where the
// footprint fits (all of them for Fill Free Cells, those of the block a
// drag held), in rows from the first cell (mitcad#3997), on the grid the
// cells are chosen on or else on `otherwise` ({at, zones}: the one the
// pointer was last over); false when there is no grid.
bool addFreeCells(const MountPart& part, CommandState& state, const CommandContext& context,
                  const QJsonObject& otherwise, const CellsAllowed& allowedOn, const QString& how) {
  if (part.library.isEmpty() || chosenFrame(part, state).kind != QStringLiteral("foot")) {
    return false;
  }
  const QJsonObject cells = state.object(kCells);
  const bool chosenThere = !cells.value(QStringLiteral("zones")).toObject().isEmpty();
  const QJsonObject from = chosenThere ? cells : otherwise;
  const QJsonObject base = from.value(QStringLiteral("at")).toObject();
  GridOf grid = gridOf(from.value(QStringLiteral("zones")).toObject());
  if (base.isEmpty() || !grid.ok) {
    return false;
  }
  std::vector<Cell> chosen = chosenThere ? cellsOf(cells.value(QStringLiteral("cells"))) : std::vector<Cell>();
  const QJsonObject answer = freshGrid(part, state, context, base, grid, chosen, activeOf(context));
  const std::optional<std::function<bool(Cell)>> allowed = allowedOn(grid);
  if (!allowed) {
    return false;
  }
  const std::vector<Cell> added = gridcells::pack(chosen, grid.footprint, grid.cells, grid.taken, *allowed);
  if (added.empty() && !chosenThere) {
    // Nothing free inside it, no cells chosen before: as it was.
    qInfo().noquote() << QStringLiteral("Place Component cells: %1 chose none").arg(how);
    return true;
  }
  state.setObject(kPointer, {});
  const QJsonObject zones = answer.value(QStringLiteral("zones")).toObject();
  const QJsonValue zonesNow = zones.isEmpty() ? from.value(QStringLiteral("zones")) : QJsonValue(zones);
  state.setObject(kCells, {{QStringLiteral("at"), base},
                           {QStringLiteral("zones"), zonesNow},
                           {QStringLiteral("cells"), cellsJson(chosen)},
                           {QStringLiteral("click"), QJsonValue()}});
  qInfo().noquote() << QStringLiteral("Place Component cells: %1 chose %2 more; %3 chosen: %4")
                           .arg(how)
                           .arg(static_cast<int>(added.size()))
                           .arg(static_cast<int>(chosen.size()))
                           .arg(gridcells::listText(chosen, 1000));
  return true;
}

// The block of cells a drag on `grid` holds (mitcad#3997): from the cell
// under the press (`from`, which must be on the grid) to the cell under the
// pointer (`to`, kept on the grid), both points on the grid's plane.
std::optional<gridcells::Block> dragBlock(const GridOf& grid, const gp_Pnt& from, const gp_Pnt& to) {
  if (!grid.ok) {
    return std::nullopt;
  }
  const std::optional<Cell> pressed = gridcells::cellOn(onGridPlane(grid, from, std::nullopt), grid.pitch, grid.cells);
  if (!pressed) {
    return std::nullopt;
  }
  return gridcells::between(*pressed,
                            gridcells::cellUnder(onGridPlane(grid, to, std::nullopt), grid.pitch, grid.cells));
}

// A left drag over the grid placing by a foot (mitcad#3997,
// CommandDef::planeDragged): a press on the grid takes it; while it moves,
// the block of cells between the cell under the press and the cell under
// the pointer is drawn over the grid (viewZones: the placements it would
// add, the cells where the footprint cannot go), with no model question;
// let go, the free cells of the block where the footprint fits are added to
// the chosen ones, in rows from its first cell; cut off, nothing.
bool dragCells(const MountPart& part, const gp_Pnt& from, const gp_Pnt& to, PlaneDragPhase phase,
               CommandState& state, const CommandContext& context) {
  const GridOf grid = gridOf(workGrid(part, state).value(QStringLiteral("zones")).toObject());
  const std::optional<gridcells::Block> block = dragBlock(grid, from, to);
  switch (phase) {
  case PlaneDragPhase::Pressed:
    return block.has_value();
  case PlaneDragPhase::Cancelled:
    if (!state.object(kDrag).isEmpty()) {
      state.setObject(kDrag, {});
      qInfo().noquote() << QStringLiteral("Place Component drag: dropped, no cells chosen");
    }
    return false;
  case PlaneDragPhase::Moved: {
    if (!block) {
      return false;
    }
    const QJsonObject next{{QStringLiteral("first"), cellJson(block->first)},
                           {QStringLiteral("size"), cellJson(block->size)}};
    if (next == state.object(kDrag)) {
      return false;
    }
    state.setObject(kDrag, next);
    state.setObject(kPointer, {});
    qDebug().noquote() << QStringLiteral("Place Component drag over cells (%1, %2) to (%3, %4)")
                              .arg(block->first.x + 1)
                              .arg(block->first.y + 1)
                              .arg(block->first.x + block->size.x)
                              .arg(block->first.y + block->size.y);
    return true;
  }
  case PlaneDragPhase::Finished:
    break;
  }
  state.setObject(kDrag, {});
  if (!block) {
    return false;
  }
  qInfo().noquote() << QStringLiteral("Place Component drag: cells (%1, %2) to (%3, %4), a block of %5 x %6 cells")
                           .arg(block->first.x + 1)
                           .arg(block->first.y + 1)
                           .arg(block->first.x + block->size.x)
                           .arg(block->first.y + block->size.y)
                           .arg(block->size.x)
                           .arg(block->size.y);
  // On the grid as the model gives it now (the same cells and pitch).
  return addFreeCells(
      part, state, context, state.object(kGrid),
      [from, to](const GridOf& now) -> std::optional<std::function<bool(Cell)>> {
        const std::optional<gridcells::Block> held = dragBlock(now, from, to);
        if (!held) {
          return std::nullopt;
        }
        const gridcells::Block area = *held;
        return std::function<bool(Cell)>(
            [area](Cell cell) { return gridcells::inBlock(area.first, area.size, cell); });
      },
      QStringLiteral("a rectangle"));
}

// The pointer over the grid of the chosen cells (mitcad#3997): where a
// click would add the footprint (centred at the pointer, as the model
// takes a click), whether it fits there, or the chosen placement a click
// would take out; drawn over the view (viewZones), no preview, no model
// question. Logged when it changes.
void pointerOverCells(const std::optional<gp_Pnt>& point, CommandState& state) {
  const QJsonObject cells = state.object(kCells);
  const QJsonObject zones = cells.value(QStringLiteral("zones")).toObject();
  const GridOf grid = gridOf(zones);
  QJsonObject next;
  if (point && grid.ok) {
    const gridcells::Point on = onGridPlane(grid, *point, std::nullopt);
    if (const std::optional<Cell> under = gridcells::cellOn(on, grid.pitch, grid.cells)) {
      const std::vector<Cell> chosen = cellsOf(cells.value(QStringLiteral("cells")));
      if (const std::optional<Cell> over = gridcells::chosenOver(chosen, grid.footprint, *under)) {
        next = {{QStringLiteral("cell"), cellJson(*over)}, {QStringLiteral("fit"), QStringLiteral("chosen")}};
      } else {
        const Cell first = gridcells::firstCellAt(on, grid.pitch, grid.footprint, grid.cells);
        QString fit = QStringLiteral("other_system");
        if (zones.value(QStringLiteral("fits_system")).toBool(true)) {
          switch (gridcells::fitAt(first, grid.footprint, grid.cells, chosen, grid.taken)) {
          case gridcells::Fit::Fits:
            fit = QStringLiteral("fits");
            break;
          case gridcells::Fit::Outside:
            fit = QStringLiteral("outside");
            break;
          case gridcells::Fit::Taken:
            fit = QStringLiteral("taken");
            break;
          case gridcells::Fit::Overlaps:
            fit = QStringLiteral("overlaps");
            break;
          }
        }
        next = {{QStringLiteral("cell"), cellJson(first)}, {QStringLiteral("fit"), fit}};
      }
    }
  }
  if (next == state.object(kPointer)) {
    return;
  }
  state.setObject(kPointer, next);
  if (next.isEmpty()) {
    qInfo().noquote() << QStringLiteral("Place Component pointer off the grid");
    return;
  }
  const Cell cell = cellOf(next.value(QStringLiteral("cell")));
  const QString fit = str(next, "fit");
  const QString how = fit == QStringLiteral("fits")       ? QStringLiteral("it fits")
                      : fit == QStringLiteral("taken")    ? QStringLiteral("not here, a cell there is taken")
                      : fit == QStringLiteral("overlaps") ? QStringLiteral("not here, it overlaps the chosen cells")
                      : fit == QStringLiteral("outside")  ? QStringLiteral("not here, it does not fit on the grid")
                                                          : QStringLiteral("not here, the grid is of another system");
  if (fit == QStringLiteral("chosen")) {
    qInfo().noquote() << QStringLiteral("Place Component pointer over the chosen cells (%1, %2)")
                             .arg(cell.x + 1)
                             .arg(cell.y + 1);
  } else {
    qInfo().noquote() << QStringLiteral("Place Component pointer over cell (%1, %2): %3")
                             .arg(cell.x + 1)
                             .arg(cell.y + 1)
                             .arg(how);
  }
}

// The pointer on the plane of the grid placing by a foot (mitcad#3997,
// CommandDef::cursorPlaneMoved; `point` none: off the view or the plane):
// with cells chosen, its cell drawn over them; before a click, the
// preview following it over the grid it shows whatever face is under it
// (true: the cell changed, the preview is computed again), staying where
// it was off the grid.
bool pointerOnGrid(const MountPart& part, const std::optional<gp_Pnt>& point, CommandState& state,
                   const CommandContext& context) {
  if (cellsShown(part, state)) {
    pointerOverCells(point, state);
    return false;
  }
  if (!state.object(kPointer).isEmpty()) {
    state.setObject(kPointer, {});
  }
  if (!point || !hoverShows(state)) {
    return false;
  }
  return followGrid(state, context, *point);
}

// The lines drawn over the grid without a preview (mitcad#3997,
// CommandDef::viewZones): while a drag is held, the placements its block
// would add (the hover colour, filled) and its cells where the footprint
// cannot go (the error colour); else, with cells chosen, the footprint
// under the pointer (the hover colour, or the error colour where it does
// not fit). A block of more cells than this is drawn as its outline alone.
constexpr long long kMostDrawnCells = 2500;

std::vector<ViewZone> cellZones(const MountPart& part, const CommandState& state) {
  std::vector<ViewZone> out;
  const QJsonObject work = workGrid(part, state);
  const GridOf grid = gridOf(work.value(QStringLiteral("zones")).toObject());
  if (!grid.ok) {
    return out;
  }
  const auto quad = [&out, &grid](Cell first, Cell size, ColorRole role, bool filled) {
    const auto at = [&grid](double i, double j) {
      return gp_Pnt((grid.origin + grid.x * (i * grid.pitch.x) + grid.y * (j * grid.pitch.y)).XYZ());
    };
    ViewZone zone;
    zone.role = role;
    zone.filled = filled;
    zone.points = {at(first.x, first.y), at(first.x + size.x, first.y), at(first.x + size.x, first.y + size.y),
                   at(first.x, first.y + size.y)};
    out.push_back(std::move(zone));
  };
  const QJsonObject drag = state.object(kDrag);
  if (!drag.isEmpty()) {
    const gridcells::Block block{cellOf(drag.value(QStringLiteral("first"))), cellOf(drag.value(QStringLiteral("size")))};
    if (static_cast<long long>(block.size.x) * block.size.y > kMostDrawnCells) {
      quad(block.first, block.size, ColorRole::Hover, false);
      return out;
    }
    const std::vector<Cell> chosen = cellsOf(work.value(QStringLiteral("cells")));
    const gridcells::BlockFill fill = gridcells::fillBlock(chosen, grid.footprint, grid.cells, grid.taken, block);
    for (const Cell& first : fill.added) {
      quad(first, grid.footprint, ColorRole::Hover, true);
    }
    for (const Cell& cell : fill.refused) {
      quad(cell, Cell{1, 1}, ColorRole::ErrorBorder, false);
    }
    return out;
  }
  const QJsonObject pointer = state.object(kPointer);
  const QString fit = str(pointer, "fit");
  if (!pointer.isEmpty() && fit != QStringLiteral("chosen") && cellsShown(part, state)) {
    quad(cellOf(pointer.value(QStringLiteral("cell"))), grid.footprint,
         fit == QStringLiteral("fits") ? ColorRole::Hover : ColorRole::ErrorBorder, false);
  }
  return out;
}

// The card's Fill Free Cells and Clear Cells (mitcad#3997), set in the
// hidden input kCellsAction.
void cellsAction(const MountPart& part, CommandState& state, const CommandContext& context) {
  const QString what = state.text(kCellsAction);
  state.setText(kCellsAction, QString());
  if (what == QStringLiteral("fill")) {
    addFreeCells(
        part, state, context, QJsonObject(),
        [](const GridOf&) { return std::optional<std::function<bool(Cell)>>(std::function<bool(Cell)>()); },
        QStringLiteral("Fill Free Cells"));
  } else if (what == QStringLiteral("clear") && !state.object(kCells).isEmpty()) {
    QJsonObject cells = state.object(kCells);
    cells.insert(QStringLiteral("cells"), QJsonArray());
    cells.insert(QStringLiteral("click"), QJsonValue());
    cells.remove(QStringLiteral("note"));
    state.setObject(kCells, cells);
    state.setObject(kPointer, {});
    qInfo().noquote() << QStringLiteral("Place Component cells: cleared");
  }
}

// The preview and the card of the chosen cells (mitcad#3997): the model
// asked once, for the first placement (its frame, joint and target, the
// grid as it is now); the others are checked here on the grid's cells
// (overlapping one another, covering a taken cell, off the grid) and shown
// as the first one's shape moved by whole cells.
Inspection inspectCells(const MountPart& part, const CommandState& state, const CommandContext& context) {
  Inspection result;
  const QJsonObject cells = state.object(kCells);
  const std::vector<Cell> chosen = cellsOf(cells.value(QStringLiteral("cells")));
  const QJsonObject base = cells.value(QStringLiteral("at")).toObject();
  QJsonObject zones = cells.value(QStringLiteral("zones")).toObject();
  GridOf grid = gridOf(zones);
  if (chosen.empty()) {
    result.error = noCells();
    result.log = QStringLiteral("place part %1: no cells chosen").arg(part.name);
    addGridZones(result, zones, &chosen);
    return result;
  }
  const Active active = activeOf(context);
  const QJsonObject answer = freshGrid(part, state, context, base, grid, chosen, active);
  if (!answer.value(QStringLiteral("zones")).toObject().isEmpty()) {
    zones = answer.value(QStringLiteral("zones")).toObject();
  }
  const Cell first = chosen.front();
  const gridcells::Problems problems = gridcells::problemsOf(chosen, grid.footprint, grid.cells, grid.taken);
  std::vector<Cell> wrong = problems.overlapping;
  wrong.insert(wrong.end(), problems.onTaken.begin(), problems.onTaken.end());
  wrong.insert(wrong.end(), problems.outside.begin(), problems.outside.end());
  // The model's refusal of the first placement for what is no matter of its
  // cells (another pitch or system, too tall, not a quarter turn) holds for
  // all of them.
  const QString refused = problemsOf(answer);
  const bool firstFits = std::find(wrong.begin(), wrong.end(), first) == wrong.end();
  QString error = !refused.isEmpty() && firstFits ? refused : cellProblemsText(problems);
  if (error.isEmpty() && answer.isEmpty()) {
    error = QObject::tr("The component cannot be placed on these cells.");
  }
  addGridZones(result, zones, &chosen, &wrong);
  const QString list = gridcells::listText(chosen);
  const QString zonesLog = QStringLiteral("; grid zones %1 x %2 cells, %3 taken")
                               .arg(grid.cells.x)
                               .arg(grid.cells.y)
                               .arg(static_cast<int>(grid.taken.size()));
  const QString chosenLog =
      QStringLiteral("%1 cells chosen: %2").arg(static_cast<int>(chosen.size())).arg(gridcells::listText(chosen, 1000));
  if (!error.isEmpty()) {
    result.error = error;
    result.log = QStringLiteral("place part %1: refused: %2; %3%4").arg(part.name, error, chosenLog, zonesLog);
    return result;
  }
  // The first placement's shape, and the others' as it moved by whole cells
  // (one turn on one grid).
  QJsonObject shapeRequest = fieldsOf(part, state, cellAt(base, grid, first, active));
  shapeRequest.insert(QStringLiteral("shape"), QStringLiteral("mount_preview"));
  const TopoDS_Shape one = context.analysisShape(shapeRequest);
  if (!one.IsNull()) {
    BRep_Builder builder;
    TopoDS_Compound all;
    builder.MakeCompound(all);
    for (const Cell& cell : chosen) {
      gp_Trsf move;
      move.SetTranslation(grid.x * ((cell.x - first.x) * grid.pitch.x) + grid.y * ((cell.y - first.y) * grid.pitch.y));
      builder.Add(all, one.Moved(TopLoc_Location(move)));
    }
    result.shape = all;
  }
  const QString target = str(answer.value(QStringLiteral("target")).toObject(), "name");
  const QString joint = str(answer, "joint");
  const int count = static_cast<int>(chosen.size());
  QStringList lines{QStringLiteral("<b>%1</b>").arg(part.name.toHtmlEscaped())};
  lines << QObject::tr("By its frame %1, %2")
               .arg(str(answer, "frame").toHtmlEscaped(), mountKindText(str(answer, "kind")))
        << QObject::tr("On %1").arg(target.toHtmlEscaped());
  if (grid.footprint == Cell{1, 1}) {
    lines << QObject::tr("%n cells chosen: %1", nullptr, count).arg(list.toHtmlEscaped());
  } else {
    lines << QObject::tr("%n places chosen, each %2 × %3 cells: %1", nullptr, count)
                 .arg(list.toHtmlEscaped())
                 .arg(grid.footprint.x)
                 .arg(grid.footprint.y);
  }
  lines << QObject::tr("Once placed: %1").arg(mountJointText(joint));
  // The last click's cells, not added: why (mitcad#3997).
  if (const QString note = str(cells, "note"); !note.isEmpty()) {
    lines << QObject::tr("The cell clicked was not added: %1").arg(note.toHtmlEscaped());
  }
  lines << QObject::tr("Click a free cell to add it, a chosen one to take it out; Place places them all in one step");
  result.text = lines.join(QStringLiteral("<br>"));
  result.log = QStringLiteral("place part %1: frame %2 (%3), %4 joint, on %5, %6%7")
                   .arg(part.name, str(answer, "frame"), str(answer, "kind"), joint, target, chosenLog, zonesLog);
  const QJsonValue origin = answer.value(QStringLiteral("at")).toObject().value(QStringLiteral("origin"));
  result.report = {{QStringLiteral("markers"), QJsonArray{marker(str(answer, "frame"), origin)}}};
  return result;
}

Inspection inspectPlacement(const MountPart& part, const CommandState& state, const CommandContext& context) {
  Inspection result;
  if (part.library.isEmpty()) {
    result.error = noPart();
    return result;
  }
  // Cells chosen on a grid (mitcad#3997): all of them.
  if (byCells(part, state)) {
    return inspectCells(part, state, context);
  }
  QString problem;
  std::optional<QJsonObject> at = atOf(part, state, context, problem);
  if (!problem.isEmpty()) {
    result.error = problem;
    return result;
  }
  // Before a click, the edge under the pointer (mitcad#3997): the preview
  // there, on the cell under it; the click locks it.
  const bool pointer = !at && hoverShows(state);
  if (pointer) {
    at = atOf(part, state, context, problem, kHover);
    problem.clear();
  }
  const QString name = part.name.toHtmlEscaped();
  if (!at) {
    result.viewHint = !mountTakesAxes(chosenFrame(part, state).kind)
                          ? QObject::tr("Click where %1 mounts: a face, a plane, a hole or a baseplate grid; Enter "
                                        "drops it in at the origin")
                                .arg(part.name)
                          : QObject::tr("Click where %1 mounts: a hole or a shaft; Enter drops it in at the origin")
                                .arg(part.name);
    result.text = QObject::tr("<b>%1</b><br>Shown where Enter drops it in, at the origin. Click where it mounts to "
                              "place it there; dropped in, it is joined later with Joint.")
                      .arg(name);
    // The part where Enter drops it (mitcad#2868), in the card's options:
    // what they do shows before a place is chosen.
    QJsonObject dropped = fieldsOf(part, state, std::nullopt);
    dropped.insert(QStringLiteral("shape"), QStringLiteral("mount_preview"));
    result.shape = context.analysisShape(dropped);
    result.log = QStringLiteral("place part %1: no pick, %2 with options %3, Enter drops it in")
                     .arg(part.name,
                          result.shape.IsNull() ? QStringLiteral("not shown") : QStringLiteral("shown at the origin"),
                          optionsText(part));
    return result;
  }
  QJsonObject request = fieldsOf(part, state, at);
  QJsonObject shapeRequest = request;
  request.insert(QStringLiteral("query"), QStringLiteral("mount_preview"));
  QJsonObject answer;
  try {
    answer = context.queryObject(request);
  } catch (const std::exception& error) {
    result.error = errorText(error);
    return result;
  }
  const QString refused = problemsOf(answer);
  // A grid a foot is placed on (mitcad#3997): its cells, the taken ones and
  // those the footprint would cover, also when it does not fit there.
  const QJsonObject zones = answer.value(QStringLiteral("zones")).toObject();
  const auto zonesLog = [&zones] {
    if (zones.isEmpty()) {
      return QString();
    }
    const QJsonArray cells = zones.value(QStringLiteral("cells")).toArray();
    return QStringLiteral("; grid zones %1 x %2 cells, %3 taken, %4%5")
        .arg(cells.at(0).toInt())
        .arg(cells.at(1).toInt())
        .arg(zones.value(QStringLiteral("taken")).toArray().size())
        .arg(gridCellsText(zones.value(QStringLiteral("cell")), zones.value(QStringLiteral("footprint"))),
             zones.value(QStringLiteral("fits_system")).toBool(true) ? QString() : QStringLiteral(", other system"));
  };
  if (!refused.isEmpty()) {
    result.error = refused;
    result.log = QStringLiteral("place part %1%2: refused: %3%4")
                     .arg(part.name, pointer ? QStringLiteral(" (pointer)") : QString(), refused, zonesLog());
    if (!zones.isEmpty()) {
      addGridZones(result, zones);
      result.highlights = state.items(pointer ? kHover : kAt);
    }
    return result;
  }
  shapeRequest.insert(QStringLiteral("shape"), QStringLiteral("mount_preview"));
  result.shape = context.analysisShape(shapeRequest);
  const QString where = whereText(answer);
  const QString joint = str(answer, "joint");
  QStringList lines{QStringLiteral("<b>%1</b>").arg(name)};
  lines << QObject::tr("By its frame %1, %2").arg(str(answer, "frame").toHtmlEscaped(), mountKindText(str(answer, "kind")))
        << QObject::tr("On %1").arg(where.toHtmlEscaped()) << QObject::tr("Once placed: %1").arg(mountJointText(joint));
  // On a grid a click chooses the cells, and more clicks choose more
  // (mitcad#3997); Place places them.
  if (pointer) {
    lines << (zones.isEmpty() ? QObject::tr("Click to place it on this cell")
                              : QObject::tr("Click to choose these cells; Shift + click places it at once"));
  } else if (cellsShown(part, state) && !placesOnce(state)) {
    lines << QObject::tr("Click more free cells to place several at once, or drag over a block of them");
  }
  result.text = lines.join(QStringLiteral("<br>"));
  result.log = QStringLiteral("place part %1%2: frame %3 (%4), %5 joint, on %6")
                   .arg(part.name, pointer ? QStringLiteral(" (pointer)") : QString(), str(answer, "frame"),
                        str(answer, "kind"), joint, where);
  const QJsonValue origin = answer.value(QStringLiteral("at")).toObject().value(QStringLiteral("origin"));
  result.report = {{QStringLiteral("markers"), QJsonArray{marker(str(answer, "frame"), origin)}}};
  if (!zones.isEmpty()) {
    addGridZones(result, zones);
    result.log += zonesLog();
  }
  // An edge placement (mitcad#3997): the target's edge, the face clicked,
  // highlighted, also with the origins hidden.
  const QJsonObject edge = answer.value(QStringLiteral("edge")).toObject();
  if (!edge.isEmpty()) {
    result.highlights = state.items(pointer ? kHover : kAt);
    // The edge's cells as zones, the one taken outlined.
    addEdgeZones(result, edge);
    result.log += QStringLiteral("; target edge %1 highlighted, zones (%2 of %3 cells, %4 from the frame)")
                      .arg(str(edge, "frame"))
                      .arg(edge.value(QStringLiteral("cell")).toInt() + 1)
                      .arg(edge.value(QStringLiteral("cells")).toInt())
                      .arg(edge.value(QStringLiteral("shift")).toInt());
  }
  return result;
}

// The next one starts from a new click: the pick, the pointer's face and
// the chosen cells gone; a Shift + click keeps the chosen cells
// (mitcad#3997).
void clearPick(CommandState& state, bool keepCells) {
  state.setItems(kAt, {});
  state.setObject(QStringLiteral("at_pick"), {});
  state.setObject(kToward, {});
  state.setItems(kHover, {});
  state.setObject(kHover + QStringLiteral("_pick"), {});
  state.setObject(kHover + QStringLiteral("_toward"), {});
  state.setObject(kHoverEdge, {});
  state.setObject(kHoverMiss, {});
  state.setObject(kPointer, {});
  state.setObject(kDrag, {});
  state.setObject(kOnce, {});
  state.setObject(kGrid, {});
  QJsonObject cells = state.object(kCells);
  if (keepCells && !cells.isEmpty()) {
    cells.insert(QStringLiteral("click"), QJsonValue());
    state.setObject(kCells, cells);
  } else {
    state.setObject(kCells, {});
  }
}

// One placement (`insert_component`, with `mount` at `at`; without, a
// drop-in), logged and told; false when the model refused it.
bool placeOne(MountPart& part, DocumentHost& host, const CommandState& state,
              const std::optional<QJsonObject>& at, QString* placedOccurrence = nullptr,
              QStringList* placedBodies = nullptr) {
  QJsonObject command = fieldsOf(part, state, at);
  command.insert(QStringLiteral("cmd"), QStringLiteral("insert_component"));
  QJsonObject result;
  if (!host.runModelCommand(command, &result)) {
    return false;
  }
  const QString how = part.link ? QStringLiteral("linked") : QStringLiteral("copy");
  QStringList bodies;
  for (const QJsonValue& body : result.value(QStringLiteral("bodies")).toArray()) {
    bodies << body.toString();
  }
  if (placedBodies != nullptr) {
    *placedBodies = bodies;
  }
  QStringList frames;
  for (const MountFrameInfo& frame : mountFramesOf(result.value(QStringLiteral("frames")))) {
    frames << QStringLiteral("%1 (%2)").arg(frame.name, frame.kind);
  }
  const QString component = str(result, "name");
  const QString occurrence = str(result, "occurrence");
  if (placedOccurrence != nullptr) {
    *placedOccurrence = occurrence;
  }
  // The options it was placed with (mitcad#2778: the card's).
  if (!part.parameters.isEmpty() || !str(part.library, "config").isEmpty()) {
    qInfo().noquote() << QStringLiteral("Placed component %1 with options %2").arg(component, optionsText(part));
  }
  if (result.value(QStringLiteral("reused")).toBool()) {
    qInfo().noquote() << QStringLiteral("Inserted component %1: reused").arg(component);
  }
  if (at) {
    const QJsonObject plan = result.value(QStringLiteral("mount")).toObject();
    const QString where = whereText(plan);
    // Where the frame went, in the design (for UI tests: the part's place).
    QStringList origin;
    for (const QJsonValue& c : plan.value(QStringLiteral("at")).toObject().value(QStringLiteral("origin")).toArray()) {
      const double rounded = std::round(c.toDouble() * 1000.0) / 1000.0;
      origin << QString::number(rounded == 0.0 ? 0.0 : rounded, 'g', 12);
    }
    qInfo().noquote() << QStringLiteral("Placed part %1 (%2) from %3 %4 as %5 (%6) by its frame %7 on %8: %9 joint %10 "
                                        "at (%11); bodies %12")
                             .arg(part.name, how, str(part.library, "id"), part.version, component, occurrence,
                                  str(plan, "frame"), where, str(plan, "joint"))
                             .arg(str(result, "joint_name"), origin.join(QStringLiteral(", ")),
                                  bodies.join(QStringLiteral(", ")));
    // A component of the same source and values was there (mitcad#2691):
    // another occurrence of it.
    host.showStatus(result.value(QStringLiteral("reused")).toBool()
                        ? QObject::tr("Placed another occurrence of %1, which has these options already, on %2.")
                              .arg(component, where)
                        : QObject::tr("Placed %1 on %2.").arg(component, where),
                    NoticeLevel::Information);
  } else {
    qInfo().noquote() << QStringLiteral("Inserted component %1 (%2) from %3 %4, licence %5, dropped in; bodies %6; "
                                        "mount frames %7")
                             .arg(component, how, str(part.library, "id"), part.version,
                                  part.license.isEmpty() ? QStringLiteral("none") : part.license,
                                  bodies.join(QStringLiteral(", ")), frames.join(QStringLiteral(", ")));
    host.showStatus(result.value(QStringLiteral("reused")).toBool()
                        ? QObject::tr("Inserted another occurrence of %1, which has these options already; join it "
                                      "with Joint, its mount frames are joint origins.")
                              .arg(component)
                        : QObject::tr("Inserted %1; join it with Joint, its mount frames are joint origins.")
                              .arg(component),
                    NoticeLevel::Information);
  }
  return true;
}

// The chosen cells placed (mitcad#3997): checked on the grid as it is now,
// then all of them as one model command array, one undo step (a refusal
// takes the whole array back); one cell as one placement.
bool placeCells(MountPart& part, DocumentHost& host, CommandState& state, const CommandContext& context) {
  const QJsonObject cells = state.object(kCells);
  const std::vector<Cell> chosen = cellsOf(cells.value(QStringLiteral("cells")));
  if (chosen.empty()) {
    host.showStatus(noCells(), NoticeLevel::Error);
    return false;
  }
  const QJsonObject base = cells.value(QStringLiteral("at")).toObject();
  GridOf grid = gridOf(cells.value(QStringLiteral("zones")).toObject());
  const Active active = activeOf(context);
  const QJsonObject answer = freshGrid(part, state, context, base, grid, chosen, active);
  const gridcells::Problems problems = gridcells::problemsOf(chosen, grid.footprint, grid.cells, grid.taken);
  if (!problems.empty()) {
    host.showStatus(cellProblemsText(problems), NoticeLevel::Error);
    return false;
  }
  if (chosen.size() == 1) {
    QString occurrence;
    QStringList bodies;
    if (!placeOne(part, host, state, cellAt(base, grid, chosen.front(), active), &occurrence, &bodies)) {
      return false;
    }
    linkWasherBolt(part, host, context, occurrence, bodies);
    clearPick(state, false);
    return true;
  }
  QJsonArray commands;
  for (const Cell& cell : chosen) {
    QJsonObject command = fieldsOf(part, state, cellAt(base, grid, cell, active));
    command.insert(QStringLiteral("cmd"), QStringLiteral("insert_component"));
    commands.append(command);
  }
  const int count = static_cast<int>(chosen.size());
  const QString target = str(answer.value(QStringLiteral("target")).toObject(), "name");
  if (!host.runModelCommands(commands, QObject::tr("Place %1").arg(part.name))) {
    return false;
  }
  qInfo().noquote() << QStringLiteral("Placed part %1 (%2) from %3 %4 on %5 cells of %6 in one step: %7")
                           .arg(part.name, part.link ? QStringLiteral("linked") : QStringLiteral("copy"),
                                str(part.library, "id"), part.version)
                           .arg(count)
                           .arg(target, gridcells::listText(chosen, count));
  host.showStatus(QObject::tr("Placed %n × %1 on the chosen cells of %2.", nullptr, count).arg(part.name, target),
                  NoticeLevel::Information);
  clearPick(state, false);
  return true;
}

bool place(MountPart& part, DocumentHost& host, CommandState& state, const CommandContext& context) {
  if (part.library.isEmpty()) {
    host.showStatus(noPart(), NoticeLevel::Error);
    return false;
  }
  if (byCells(part, state)) {
    return placeCells(part, host, state, context);
  }
  QString problem;
  const std::optional<QJsonObject> at = atOf(part, state, context, problem);
  if (!problem.isEmpty()) {
    host.showStatus(problem, NoticeLevel::Error);
    return false;
  }
  // A Shift + click (mitcad#3997) leaves the chosen cells for the next Place.
  const bool once = placesOnce(state);
  QString occurrence;
  QStringList bodies;
  if (!placeOne(part, host, state, at, &occurrence, &bodies)) {
    return false;
  }
  // Adaptive fastener: a washer pushes the same-Size bolt one standard length
  // up. No-op for bolts, nuts and parts with no matching bolt.
  linkWasherBolt(part, host, context, occurrence, bodies);
  clearPick(state, once);
  return true;
}

CommandDef mountPartCommand(const std::shared_ptr<MountPart>& part, DocumentHost& host) {
  CommandDef def;
  def.id = QString::fromLatin1(kMountPartCommand);
  def.name = QObject::tr("Place Component");
  def.icon = QStringLiteral("insert-library");
  def.tooltip =
      QObject::tr("Places a library component on a face, a plane, a hole or a baseplate grid");
  def.keywords = {QStringLiteral("mount"), QStringLiteral("snap"), QStringLiteral("library"), QStringLiteral("grid")};
  def.okLabel = QObject::tr("Place");
  def.repeats = true;
  def.enabled = [part] { return !part->library.isEmpty(); };
  InputDef placeOn =
      selectionInput(kAt, QObject::tr("Place On"), SelectKind::Face | SelectKind::Edge | SelectKind::Plane | SelectKind::Axis,
                     0, 1)
          .withPickRule([part](const CommandState& state) { return takesFor(*part, state); },
                        [part](const SelectionItem& item, const CommandState& state) { return takes(*part, item, state); })
          .withOnPick(
              [part, &host](const SelectionItem& item, CommandState& state, const CommandContext& context) {
                build::recordPick(kAt, item, state, context);
                // The way towards the viewer at the click: which end of a
                // hole the part goes in from.
                const std::optional<gp_Pnt> point = build::pickPoint(kAt, state, context);
                if (point) {
                  if (const std::optional<gp_Dir> toward = context.towardViewer(*point)) {
                    state.setObject(kToward, {{QStringLiteral("item"), item.logDescription()},
                                              {QStringLiteral("toward"), xyzJson(toward->X(), toward->Y(), toward->Z())}});
                  }
                }
                // On a grid a foot stands on, the cells clicked chosen or
                // taken out (mitcad#3997).
                pickCells(*part, item, state, context);
                // Adaptive fastener: a bolt/stud snaps its Size to the picked
                // hole and its initial standard length to the measured grip
                // or engagement depth.
                if (isBoltFamily(*part)) {
                  if (const std::optional<HolePick> hole = holePick(item, context)) {
                    if (!hole->bore) {
                      return;
                    }
                    const std::optional<BoltLengthMatch> match = matchBoltToHole(*part, *hole);
                    if (!match) {
                      const double diameter = hole->tapped ? hole->majorDiameter : hole->diameter;
                      host.showStatus(QObject::tr("No standard bolt matches this %1 mm %2 hole.")
                                          .arg(QString::number(diameter, 'f', 2),
                                               hole->tapped ? QObject::tr("tapped") : QObject::tr("clearance")),
                                      NoticeLevel::Warning);
                      return;
                    }
                    part->library.insert(QStringLiteral("config"), match->row);
                    state.setValue(kLength, match->length);
                    state.setExpression(kLength, QStringLiteral("%1 mm").arg(match->length));
                    if (match->clamped) {
                      host.showStatus(QObject::tr("The measured depth plus %1 mm exceeds this bolt's longest standard length; %2 uses the longest row.")
                                          .arg(QString::number(kFastenerMargin), match->row),
                                      NoticeLevel::Warning);
                    } else if (match->defaulted) {
                      host.showStatus(QObject::tr("The grip or hole depth could not be measured; %1 uses its shortest standard length.")
                                          .arg(match->row),
                                      NoticeLevel::Warning);
                    }
                  }
                }
              },
              // A click on the face picked already picks it again where it
              // is now (mitcad#3997: another cell of an edge or a grid),
              // never clears it.
              true)
          // Shift + click: the pick and Place in one (as BUILD, mitcad#451);
          // on a grid that placement alone, the chosen cells left as they
          // are (mitcad#3997).
          .withShiftClickApplies()
          .withTooltip(QObject::tr("A face, a plane, a hole or a baseplate grid; none drops it in"));
  def.inputs = {
      placeOn,
      // The chosen cells' actions on a grid (mitcad#3997): every free cell
      // the footprint fits on chosen, or none. The card lists the cells.
      noteInput(
          kCellsActions,
          [](const CommandState& state) {
            InputNote note;
            note.actions << QObject::tr("Fill Free Cells");
            if (!chosenCells(state).empty()) {
              note.actions << QObject::tr("Clear Cells");
            }
            return note;
          },
          [&host](int action, const CommandState&, const CommandContext&) {
            host.chooseInCommand(QString::fromLatin1(kMountPartCommand), kCellsAction,
                                 action == 0 ? QStringLiteral("fill") : QStringLiteral("clear"));
          })
          .withVisible([part](const CommandState& state) { return cellsShown(*part, state); })
          .withTooltip(QObject::tr("Fill Free Cells chooses every free cell the component fits on; "
                                   "Clear Cells clears the choice")),
      textInput(kCellsAction, QObject::tr("Cells"))
          .withVisible([](const CommandState&) { return false; })
          .withOnChange([part](CommandState& state, const CommandContext& context) {
            cellsAction(*part, state, context);
          }),
      choiceInput(kFrame, QObject::tr("Mount Frame"), {}, QString())
          .withChoices([part](const CommandState&) { return frameChoices(*part); })
          .withTooltip(QObject::tr("The component's frame that goes on the pick; "
                                   "Automatic: its first, or the edge frame facing a grid")),
      valueInput(QStringLiteral("rotate"), QObject::tr("Rotate"), ValueKind::Angle, QStringLiteral("0 deg"))
          .withTooltip(QObject::tr("About the frame's Z; on a grid in quarter turns")),
      valueInput(QStringLiteral("offset"), QObject::tr("Offset"), ValueKind::Length, QStringLiteral("0 mm"))
          .withTooltip(QObject::tr("Along the frame's Z: a gap from what it is on")),
      // Bolt/stud length: the arrow handle along the picked hole axis drags it;
      // the value snaps to the Size group's nearest standard length and writes
      // the closed-table row back (mitcad fastener adaptive placement).
      valueInput(kLength, QObject::tr("Length"), ValueKind::Length, QStringLiteral("0 mm"))
          .withTooltip(QObject::tr("Bolt length; the arrow handle drags it, snapped to a standard length"))
          .withVisible([part](const CommandState&) { return isBoltFamily(*part); })
          .withManipulator([part](const CommandState& state,
                                  const CommandContext& context) -> std::optional<Manipulator> {
            if (!isBoltFamily(*part)) {
              return std::nullopt;
            }
            const Selection& items = state.items(kAt);
            if (items.isEmpty()) {
              return std::nullopt;
            }
            const std::optional<HolePick> hole = holePick(items.first(), context, false);
            if (!hole) {
              return std::nullopt;
            }
            Manipulator handle = cmd::arrow(hole->origin, hole->axis);
            handle.scale = cmd::itemsScale(items, context);
            return handle;
          })
          .withOnChange([part](CommandState& state, const CommandContext&) {
            const BoltMatch match = boltMatch(*part);
            if (match.group < 0) {
              return;
            }
            const double target = state.value(kLength);
            if (!std::isfinite(target)) {
              return;
            }
            const std::optional<double> length = applyBoltLength(*part, match, target);
            if (length) {
              state.setValue(kLength, *length);
              state.setExpression(kLength, QStringLiteral("%1 mm").arg(*length));
            }
          }),
      checkInput(QStringLiteral("flip"), QObject::tr("Flip"))
          .withTooltip(QObject::tr("The plane's other side, or the hole's other end")),
      // mitcad#3997: a library component's origins hidden unless asked.
      checkInput(kShowOrigins, QObject::tr("Show Origins"))
          .withTooltip(QObject::tr("Shows the component's origin and mount frames; hidden, they still work for "
                                   "placing and joints")),
  };
  // A selection made before Insert from Library that Place On takes (a
  // hole's rim or round face, an axis, a flat face or a plane) is the pick
  // (mitcad#1197): the part shows there at once, Place (Enter) places it.
  // Its click's place and the way towards the viewer then, as a click's.
  def.preselected = [](const Selection&, CommandState& state, const CommandContext& context) {
    const Selection& items = state.items(kAt);
    if (items.isEmpty()) {
      return;
    }
    const SelectionItem item = items.first();
    build::recordPick(kAt, item, state, context);
    if (const std::optional<gp_Pnt> point = build::pickPoint(kAt, state, context)) {
      if (const std::optional<gp_Dir> toward = context.towardViewer(*point)) {
        state.setObject(kToward, {{QStringLiteral("item"), item.logDescription()},
                                  {QStringLiteral("toward"), xyzJson(toward->X(), toward->Y(), toward->Z())}});
      }
    }
    qInfo().noquote() << QStringLiteral("Place Component: Place On %1 from the selection").arg(item.logDescription());
  };
  def.init = [part](CommandState& state, const CommandContext& context) {
    state.setObject(kActive, {{QStringLiteral("path"), activeOf(context).path}});
    const QVector<MountFrameInfo> frames = framesOf(*part);
    if (!frames.isEmpty() && state.choice(kFrame).isEmpty()) {
      state.setChoice(kFrame, kAutoFrame); // mitcad#3997
    }
    const BoltMatch initial = boltMatch(*part);
    if (initial.length) {
      state.setValue(kLength, *initial.length);
      state.setExpression(kLength, QStringLiteral("%1 mm").arg(*initial.length));
    }
    QStringList names;
    for (const MountFrameInfo& frame : frames) {
      names << mountFrameLabel(frame);
    }
    qInfo().noquote() << QStringLiteral("Place Part %1 from %2 %3: frames %4")
                             .arg(part->name, str(part->library, "id"), part->version, names.join(QStringLiteral(", ")));
  };
  def.inspect = [part](const CommandState& state, const CommandContext& context) {
    return inspectPlacement(*part, state, context);
  };
  def.previewMarkers = markersOf;
  // Before a click, over an edge a grid component goes beside: the preview
  // follows the pointer cell by cell (mitcad#3997).
  def.hoverPreview = [part](const SelectionItem& item, CommandState& state, const CommandContext& context) {
    return hoverPlacement(*part, item, state, context);
  };
  // Placing by a foot on a grid (mitcad#3997): the pointer on the grid's
  // plane, whatever face is under it (the preview follows it before a
  // click; with cells chosen, the cell under it is drawn); a left drag
  // over the grid is the command's own, its block of cells drawn while it
  // moves and its free cells chosen when let go; both drawn without a
  // preview (viewZones). The clicks stay Place On's (no
  // cursorPlaneClicked).
  def.cursorPlane = [part](const CommandState& state) -> std::optional<gp_Ax3> {
    const GridOf grid = gridOf(workGrid(*part, state).value(QStringLiteral("zones")).toObject());
    return grid.ok ? std::optional<gp_Ax3>(gridPlane(grid)) : std::nullopt;
  };
  def.cursorPlaneMoved = [part](const std::optional<gp_Pnt>& point, CommandState& state,
                                const CommandContext& context) { return pointerOnGrid(*part, point, state, context); };
  def.dragPlane = def.cursorPlane;
  def.planeDragged = [part](const gp_Pnt& from, const gp_Pnt& to, PlaneDragPhase phase, CommandState& state,
                            const CommandContext& context) {
    return dragCells(*part, from, to, phase, state, context);
  };
  def.viewZones = [part](const CommandState& state, const CommandContext&) { return cellZones(*part, state); };
  // The card's options (mitcad#2778): a field typed in and Place pressed at
  // once is taken first, and the preview follows before it places.
  def.confirming = [part](CommandState&, const CommandContext&) { return part->takeEdits && part->takeEdits(); };
  def.apply = [part, &host](CommandState& state, const CommandContext& context) {
    return place(*part, host, state, context);
  };
  return def;
}

// ---------------------------------------------------------------------------
// Design generator pilot: Bolted Connection
//
// The command is the host side of a generator module. It collects a bearing
// face and connection data, asks the versioned generator for a standard plan,
// then makes only native features and library components: Hole + Pattern,
// the fastener stack at the seed, and a component Pattern that follows the
// hole pattern. Editing the hole quantity, spacing, angle or suppressed cells
// therefore moves every fastener through the model's ordinary evaluation.

const QString kConnectionFace = QStringLiteral("bolt_face");
const QString kConnectionPattern = QStringLiteral("bolt_pattern");
const QString kConnectionDirection1 = QStringLiteral("bolt_direction1");
const QString kConnectionDirection2 = QStringLiteral("bolt_direction2");
const QString kConnectionAxis = QStringLiteral("bolt_axis");

std::optional<double> faceMaterialThickness(const SelectionItem& face, const CommandContext& context) {
  const std::optional<cmd::PlaneFrame> frame = cmd::frameOf(face, context);
  const TopoDS_Shape body = placedBody(face, context);
  if (!frame || body.IsNull()) {
    return std::nullopt;
  }
  gp_Pnt point = frame->origin;
  if (face.at) {
    point = gp_Pnt((*face.at)[0], (*face.at)[1], (*face.at)[2]);
    if (const std::optional<gp_Trsf> world = build::worldOf(face.occurrence, context)) {
      point.Transform(*world);
    }
  }
  const gp_Dir inward = frame->normal.Reversed();
  const gp_Lin line(gp_Ax1(point.Translated(gp_Vec(inward) * 1e-4), inward));
  try {
    IntCurvesFace_ShapeIntersector hits;
    hits.Load(body, Precision::Confusion());
    hits.Perform(line, -1.0e6, 1.0e6);
    if (!hits.IsDone() || hits.NbPnt() < 2) {
      return std::nullopt;
    }
    std::vector<double> positions;
    for (int i = 1; i <= hits.NbPnt(); ++i) {
      positions.push_back(hits.WParameter(i));
    }
    std::sort(positions.begin(), positions.end());
    positions.erase(std::unique(positions.begin(), positions.end(),
                                [](double a, double b) { return std::abs(a - b) <= 1e-5; }),
                    positions.end());
    for (std::size_t i = 0; i + 1 < positions.size(); ++i) {
      const double low = positions[i];
      const double high = positions[i + 1];
      if (high - low <= 1e-6) {
        continue;
      }
      const gp_Pnt middle = point.Translated(gp_Vec(inward) * ((low + high) / 2.0));
      BRepClass3d_SolidClassifier inside(body, middle, Precision::Confusion());
      if (inside.State() == TopAbs_IN) {
        if (low <= 1e-3) {
          return high - low;
        }
      }
    }
  } catch (const Standard_Failure&) {
  }
  return std::nullopt;
}

QJsonObject holeSizeAnswer(const generator::BoltConnectionRequest& request, const CommandContext& context) {
  QJsonObject query{{QStringLiteral("query"), QStringLiteral("hole_sizes")}, {QStringLiteral("size"), request.size}};
  if (request.holeMode == generator::HoleMode::Tapped) {
    const QString thread = generator::coarseMetricThread(request.size);
    const QString nominal = request.size.trimmed().mid(1);
    if (!thread.isEmpty() && !nominal.isEmpty()) {
      query.insert(QStringLiteral("thread"),
                   QJsonObject{{QStringLiteral("standard"), QStringLiteral("iso_metric")},
                               {QStringLiteral("size"), nominal},
                               {QStringLiteral("designation"), thread}});
    }
  }
  try {
    return context.queryObject(query);
  } catch (const std::exception&) {
    return {};
  }
}

std::optional<MountPart> accessoryPart(const MountPart& bolt, const QString& family, const QString& size,
                                       double* thickness) {
  const QString library = str(bolt.library, "id");
  if (library.isEmpty()) {
    return std::nullopt;
  }
  struct AccessoryCache {
    QHash<QString, MountPart> found;
    QHash<QString, double> thickness;
    QSet<QString> missing;
  };
  static AccessoryCache cache;
  const QString cacheKey = library + QLatin1Char('|') + str(bolt.library, "rev") + QLatin1Char('|') + family +
                           QLatin1Char('|') + size;
  if (const auto known = cache.found.constFind(cacheKey); known != cache.found.cend()) {
    const FastenerTable table = fastenerTable(known->table);
    for (const FastenerSizeGroup& group : table.groups) {
      if (group.size == size && thickness != nullptr && group.thickness > 0.0) {
        *thickness = group.thickness;
      }
    }
    if (thickness != nullptr && !(*thickness > 0.0)) {
      *thickness = cache.thickness.value(cacheKey, 0.0);
    }
    return known.value();
  }
  if (cache.missing.contains(cacheKey)) {
    return std::nullopt;
  }
  const QJsonObject search = cachedLibrarySearch(
      {{QStringLiteral("text"), family},
       {QStringLiteral("libraries"), QJsonArray{library}},
       {QStringLiteral("unlicensed"), true}});
  const QJsonArray candidates = search.value(QStringLiteral("components")).toArray();
  const FastenerKind wanted = family == QLatin1String("washer") ? FastenerKind::Washer : FastenerKind::Nut;
  for (const QJsonValue& value : candidates) {
    const QJsonObject candidate = value.toObject();
    const QString path = str(candidate, "path");
    const QString head = path.section(QLatin1Char('/'), 0, 0);
    if ((wanted == FastenerKind::Washer && head != QLatin1String("washers")) ||
        (wanted == FastenerKind::Nut && head != QLatin1String("nuts"))) {
      continue;
    }
    const QJsonObject shown =
        libraryCommand({{QStringLiteral("cmd"), QStringLiteral("library_show")},
                        {QStringLiteral("id"), library},
                        {QStringLiteral("url"), str(candidate, "url")},
                        {QStringLiteral("rev"), str(candidate, "rev")},
                        {QStringLiteral("component"), str(candidate, "id")}});
    if (shown.contains(QStringLiteral("error")) || shown.value(QStringLiteral("components")).toArray().isEmpty()) {
      qDebug().noquote() << QStringLiteral("Bolt connection accessory %1/%2 not read: %3")
                                .arg(family, str(candidate, "id"),
                                     str(shown.value(QStringLiteral("error")).toObject(), "message"));
      continue;
    }
    const QJsonObject component = shown.value(QStringLiteral("components")).toArray().first().toObject();
    const FastenerTable table =
        fastenerTable(component.value(QStringLiteral("configurations")).toObject());
    QString row;
    for (const FastenerSizeGroup& group : table.groups) {
      if (group.size == size) {
        if (wanted == FastenerKind::Washer && thickness != nullptr && group.thickness > 0.0) {
          *thickness = group.thickness;
        }
        for (const QJsonValue& rowValue :
             component.value(QStringLiteral("configurations")).toObject().value(QStringLiteral("rows")).toArray()) {
          const QJsonObject candidateRow = rowValue.toObject();
          if (str(candidateRow, "name") == size ||
              candidateRow.value(QStringLiteral("select")).toObject().value(QStringLiteral("Size")).toString() ==
                  size) {
            row = str(candidateRow, "name");
            break;
          }
        }
        const QString candidateName = str(component, "name");
        const QString candidateId = str(candidate, "id").toLower();
        const bool flatWasher = candidateName.contains(QStringLiteral("flat"), Qt::CaseInsensitive) ||
                                candidateName.contains(QStringLiteral("plain"), Qt::CaseInsensitive) ||
                                candidateName.contains(QStringLiteral("平垫")) ||
                                candidateId.contains(QStringLiteral("gb95")) ||
                                candidateId.contains(QStringLiteral("din125")) ||
                                candidateId.contains(QStringLiteral("iso7089"));
        if (wanted == FastenerKind::Washer && thickness != nullptr && !(*thickness > 0.0) &&
            flatWasher) {
          static const QHash<QString, double> flatThickness{
              {QStringLiteral("M3"), 0.5}, {QStringLiteral("M4"), 0.8}, {QStringLiteral("M5"), 1.0},
              {QStringLiteral("M6"), 1.6}, {QStringLiteral("M8"), 1.6}, {QStringLiteral("M10"), 2.0},
              {QStringLiteral("M12"), 2.5}, {QStringLiteral("M16"), 3.0}, {QStringLiteral("M20"), 3.0},
              {QStringLiteral("M24"), 4.0},
          };
          *thickness = flatThickness.value(size, 0.0);
        }
        break;
      }
    }
    if (row.isEmpty()) {
      qDebug().noquote() << QStringLiteral("Bolt connection accessory %1/%2 has no %3 row")
                                .arg(family, str(candidate, "id"), size);
      continue;
    }
    MountPart part;
    part.name = str(candidate, "name");
    part.version = str(candidate, "version");
    part.license = str(candidate, "license");
    part.path = path;
    part.link = true;
    part.frames = component.value(QStringLiteral("mounts")).toArray();
    part.table = component.value(QStringLiteral("configurations")).toObject();
    part.library = {{QStringLiteral("id"), library},
                    {QStringLiteral("url"), str(candidate, "url")},
                    {QStringLiteral("rev"), str(candidate, "rev")},
                    {QStringLiteral("component"), str(candidate, "id")},
                    {QStringLiteral("config"), row}};
    cache.found.insert(cacheKey, part);
    if (thickness != nullptr) {
      cache.thickness.insert(cacheKey, *thickness);
    }
    return part;
  }
  cache.missing.insert(cacheKey);
  qDebug().noquote() << QStringLiteral("Bolt connection accessory %1 %2 not found in %3 (%4 candidate(s))")
                            .arg(family, size, library)
                            .arg(candidates.size());
  return std::nullopt;
}

struct ConnectionInputs {
  generator::BoltConnectionRequest request;
  generator::BoltConnectionPlan plan;
  std::optional<MountPart> washer;
  std::optional<MountPart> nut;
  double measuredGrip = 0.0;
};

ConnectionInputs connectionInputs(const MountPart& bolt, const CommandState& state,
                                  const CommandContext& context) {
  QElapsedTimer clock;
  clock.start();
  ConnectionInputs out;
  out.request.bolts = fastenerTable(bolt.table);
  out.request.size = state.choice(QStringLiteral("size"));
  out.request.holeMode = state.choice(QStringLiteral("hole_mode")) == QLatin1String("tapped")
                             ? generator::HoleMode::Tapped
                             : generator::HoleMode::Clearance;
  out.request.fit = state.choice(QStringLiteral("fit"));
  const QString seat = state.choice(QStringLiteral("head_seat"));
  out.request.head = seat == QLatin1String("plain")        ? generator::HeadSeat::Plain
                    : seat == QLatin1String("counterbore") ? generator::HeadSeat::Counterbore
                    : seat == QLatin1String("countersink") ? generator::HeadSeat::Countersink
                                                            : generator::HeadSeat::FromBolt;
  out.request.boltName = bolt.name;
  out.request.withNut = state.checked(QStringLiteral("nut"));
  out.request.withWasher = state.checked(QStringLiteral("washer"));
  out.request.protrusion = state.value(QStringLiteral("protrusion"));
  const Selection faces = state.items(kConnectionFace);
  if (!faces.isEmpty()) {
    if (const std::optional<double> measured = faceMaterialThickness(faces.first(), context)) {
      out.measuredGrip = *measured;
    }
  }
  const qint64 measuredAt = clock.elapsed();
  out.request.grip = state.value(QStringLiteral("grip"));
  if (!(out.request.grip > 0.0)) {
    out.request.grip = out.measuredGrip;
  }
  if (out.request.withWasher) {
    out.washer = accessoryPart(bolt, QStringLiteral("washer"), out.request.size, &out.request.washerThickness);
    const double entered = state.value(QStringLiteral("washer_thickness"));
    if (entered > 0.0) {
      out.request.washerThickness = entered;
    }
  }
  if (out.request.withNut) {
    out.nut = accessoryPart(bolt, QStringLiteral("nut"), out.request.size, nullptr);
  }
  const qint64 accessoriesAt = clock.elapsed();
  out.request.holeSizes = holeSizeAnswer(out.request, context);
  out.plan = generator::planBoltConnection(out.request);
  qDebug().noquote() << QStringLiteral("Bolt connection calculation: measure %1 ms, accessories %2 ms, "
                                       "standard hole %3 ms, total %4 ms")
                            .arg(measuredAt)
                            .arg(accessoriesAt - measuredAt)
                            .arg(clock.elapsed() - accessoriesAt)
                            .arg(clock.elapsed());
  return out;
}

QJsonValue fixedAxis(const gp_Pnt& origin, const gp_Dir& direction) {
  return QJsonObject{{QStringLiteral("origin"), xyzJson(origin.X(), origin.Y(), origin.Z())},
                     {QStringLiteral("direction"),
                      xyzJson(direction.X(), direction.Y(), direction.Z())}};
}

std::optional<gp_Dir> localDirection(const SelectionItem& item, const Active& active,
                                     const CommandContext& context) {
  const std::optional<std::pair<gp_Pnt, gp_Dir>> axis = cmd::axisOf(item, context);
  if (!axis) {
    return std::nullopt;
  }
  const gp_Dir local(gp_Vec(axis->second).Transformed(active.world.Inverted()));
  return local;
}

QJsonObject componentPatternDefinition(const QJsonArray& occurrences, const QString& followed) {
  return {{QStringLiteral("type"), QStringLiteral("rectangular_pattern")},
          {QStringLiteral("objects"),
           QJsonObject{{QStringLiteral("type"), QStringLiteral("components")},
                       {QStringLiteral("occurrences"), occurrences}}},
          {QStringLiteral("direction1"),
           QJsonObject{{QStringLiteral("axis"), QStringLiteral("x")},
                       {QStringLiteral("quantity"), 2},
                       {QStringLiteral("distance"), QStringLiteral("1 mm")}}},
          {QStringLiteral("distance_type"), QStringLiteral("spacing")},
          {QStringLiteral("follow"), QJsonObject{{QStringLiteral("feature"), followed}}}};
}

QSet<QString> occurrencePaths(const CommandContext& context) {
  QSet<QString> out;
  std::function<void(const QJsonArray&, const QString&)> walk = [&](const QJsonArray& level, const QString& parent) {
    for (const QJsonValue& value : level) {
      const QJsonObject node = value.toObject();
      const QString uid = str(node, "uid");
      const QString path = parent.isEmpty() ? uid : parent + QLatin1Char('/') + uid;
      if (!path.isEmpty()) {
        out.insert(path);
      }
      walk(node.value(QStringLiteral("children")).toArray(), path);
    }
  };
  try {
    walk(context.queryObject({{QStringLiteral("query"), QStringLiteral("components")}})
             .value(QStringLiteral("occurrences"))
             .toArray(),
         QString());
  } catch (const std::exception&) {
  }
  return out;
}

QList<QString> treeOccurrences(const CommandContext& context) {
  QList<QString> out;
  std::function<void(const QJsonArray&, const QString&)> walk = [&](const QJsonArray& level, const QString& parent) {
    for (const QJsonValue& value : level) {
      const QJsonObject node = value.toObject();
      const QString uid = str(node, "uid");
      const QString path = parent.isEmpty() ? uid : parent + QLatin1Char('/') + uid;
      if (!path.isEmpty()) {
        out.append(path);
      }
      walk(node.value(QStringLiteral("children")).toArray(), path);
    }
  };
  try {
    walk(context.queryObject({{QStringLiteral("query"), QStringLiteral("components")}})
             .value(QStringLiteral("occurrences"))
             .toArray(),
         QString());
  } catch (const std::exception&) {
  }
  return out;
}

int nextFeatureNumber(const CommandContext& context) {
  int next = 1;
  static const QRegularExpression number(QStringLiteral(R"(^F(\d+)$)"));
  try {
    const QJsonArray features =
        context.queryObject({{QStringLiteral("query"), QStringLiteral("timeline")}})
            .value(QStringLiteral("features"))
            .toArray();
    for (const QJsonValue& value : features) {
      const QRegularExpressionMatch match = number.match(str(value.toObject(), "uid"));
      if (match.hasMatch()) {
        next = std::max(next, match.captured(1).toInt() + 1);
      }
    }
  } catch (const std::exception&) {
  }
  return next;
}

QJsonObject connectionInsert(const MountPart& source, const QJsonObject& at, const QString& row,
                             const QString& offset) {
  MountPart part = source;
  part.library.insert(QStringLiteral("config"), row);
  QJsonObject mount{{QStringLiteral("at"), at}, {QStringLiteral("frame"), QStringLiteral("seat")}};
  if (!offset.trimmed().isEmpty() && offset != QLatin1String("0 mm") && offset != QLatin1String("0")) {
    mount.insert(QStringLiteral("offset"), offset);
  }
  return {{QStringLiteral("cmd"), QStringLiteral("insert_component")},
          {QStringLiteral("library"), part.library},
          {QStringLiteral("link"), true},
          {QStringLiteral("mount"), mount}};
}

QString connectionText(const ConnectionInputs& input) {
  if (!input.plan.ok) {
    return input.plan.error;
  }
  QStringList lines;
  lines << QObject::tr("<b>%1 bolted connection</b>").arg(input.plan.size.toHtmlEscaped());
  lines << QObject::tr("Grip %1 mm%2; standard bolt <b>%3</b>")
               .arg(input.plan.grip, 0, 'f', 2)
               .arg(input.request.withNut || input.request.withWasher
                        ? QObject::tr(" + washer/nut %1 mm")
                              .arg(input.plan.washerThickness + input.plan.nutHeight, 0, 'f', 2)
                        : QString())
               .arg(input.plan.row.toHtmlEscaped());
  if (input.request.holeMode == generator::HoleMode::Clearance) {
    QString hole = QObject::tr("Clearance hole Ø%1 mm (%2 fit)")
                       .arg(input.plan.holeDiameter, 0, 'g', 6)
                       .arg(input.plan.fit);
    if (input.plan.holeKind.value(QStringLiteral("type")).toString() == QLatin1String("counterbore")) {
      hole += QObject::tr(", counterbore Ø%1 × %2 mm")
                  .arg(input.plan.holeKind.value(QStringLiteral("diameter")).toDouble(), 0, 'g', 6)
                  .arg(input.plan.holeKind.value(QStringLiteral("depth")).toDouble(), 0, 'g', 6);
    } else if (input.plan.holeKind.value(QStringLiteral("type")).toString() == QLatin1String("countersink")) {
      hole += QObject::tr(", countersink Ø%1 mm")
                  .arg(input.plan.holeKind.value(QStringLiteral("diameter")).toDouble(), 0, 'g', 6);
    }
    lines << hole;
  } else {
    lines << QObject::tr("Tapped hole %1, drill Ø%2 mm")
                 .arg(input.plan.threadDesignation)
                 .arg(input.plan.drillDiameter, 0, 'g', 6);
  }
  if (input.request.withWasher) {
    lines << (input.washer ? QObject::tr("Washer: %1").arg(input.washer->name.toHtmlEscaped())
                           : QObject::tr("No matching washer in the bolt's library"));
  }
  if (input.request.withNut) {
    lines << (input.nut ? QObject::tr("Nut: %1").arg(input.nut->name.toHtmlEscaped())
                        : QObject::tr("No matching nut in the bolt's library"));
  }
  for (const QString& warning : input.plan.warnings) {
    lines << QObject::tr("<b>Warning:</b> %1").arg(warning.toHtmlEscaped());
  }
  return lines.join(QStringLiteral("<br>"));
}

CommandDef boltConnectionCommand(const std::shared_ptr<MountPart>& part, DocumentHost& host) {
  CommandDef def;
  def.id = QStringLiteral("insert.bolt_connection");
  def.name = QObject::tr("Bolted Connection");
  def.shortLabel = QCoreApplication::translate("RibbonLabel", "Bolted Connection");
  def.icon = QStringLiteral("build-fasteners");
  def.tooltip = QObject::tr("Design generator: choose a bearing face, calculate the standard bolt, "
                            "cut the holes and place a fastener set that follows the hole pattern");
  def.keywords = {QStringLiteral("bolt"), QStringLiteral("bolted connection"), QStringLiteral("fastener"),
                  QStringLiteral("hole pattern"), QStringLiteral("design generator")};
  def.okLabel = QObject::tr("Create Connection");
  def.enabled = [part] { return part && isBoltFamily(*part); };

  InputDef face = selectionInput(kConnectionFace, QObject::tr("Bearing Face"),
                                 SelectKind::Face | SelectKind::Plane, 1, 1)
                      .withOnPick([](const SelectionItem& item, CommandState& state,
                                     const CommandContext& context) {
                        build::recordPick(kConnectionFace, item, state, context);
                      })
                      .withTooltip(QObject::tr("The face the bolt head bears on. Click its hole centre; "
                                               "the hole axis points into the material"));
  QVector<InputDef> inputs{
      face,
      choiceInput(QStringLiteral("size"), QObject::tr("Bolt Size"), {}, QString())
          .withChoices([part](const CommandState&) {
            cmd::Choices choices;
            for (const FastenerSizeGroup& group : fastenerTable(part->table).groups) {
              if (!group.lengths.isEmpty()) {
                choices.append({group.size, group.size});
              }
            }
            return choices;
          }),
      choiceInput(QStringLiteral("hole_mode"), QObject::tr("Hole Type"),
                  {{QStringLiteral("clearance"), QObject::tr("Clearance")},
                   {QStringLiteral("tapped"), QObject::tr("Tapped")}},
                  QStringLiteral("clearance")),
      choiceInput(QStringLiteral("fit"), QObject::tr("Fit"),
                  {{QStringLiteral("fine"), QObject::tr("Fine")},
                   {QStringLiteral("normal"), QObject::tr("Normal")},
                   {QStringLiteral("coarse"), QObject::tr("Coarse")}},
                  QStringLiteral("normal"))
          .withVisible([](const CommandState& state) { return state.choice(QStringLiteral("hole_mode")) != QLatin1String("tapped"); }),
      choiceInput(QStringLiteral("head_seat"), QObject::tr("Head Seat"),
                  {{QStringLiteral("auto"), QObject::tr("Automatic")},
                   {QStringLiteral("plain"), QObject::tr("Plain")},
                   {QStringLiteral("counterbore"), QObject::tr("Counterbore")},
                   {QStringLiteral("countersink"), QObject::tr("Countersink")}},
                  QStringLiteral("auto")),
      valueInput(QStringLiteral("grip"), QObject::tr("Grip"), ValueKind::Length, QStringLiteral("0 mm"))
          .withTooltip(QObject::tr("Total clamped thickness through the bearing face; 0 measures the picked body")),
      checkInput(QStringLiteral("washer"), QObject::tr("Washer"), true)
          .withTooltip(QObject::tr("Use the matching washer from the bolt's library")),
      valueInput(QStringLiteral("washer_thickness"), QObject::tr("Washer Thickness"), ValueKind::Length,
                 QStringLiteral("0 mm"))
          .withTooltip(QObject::tr("0 reads the washer family's table; otherwise the entered thickness adds to the grip"))
          .withVisible([](const CommandState& state) { return state.checked(QStringLiteral("washer")); }),
      checkInput(QStringLiteral("nut"), QObject::tr("Nut"), true)
          .withTooltip(QObject::tr("Use the matching nut from the bolt's library for a through bolt"))
          .withVisible([](const CommandState& state) { return state.choice(QStringLiteral("hole_mode")) != QLatin1String("tapped"); }),
      valueInput(QStringLiteral("protrusion"), QObject::tr("Protrusion"), ValueKind::Length, QStringLiteral("2 mm"))
          .withTooltip(QObject::tr("Length past the nut, or past the material in a tapped hole")),
      valueInput(QStringLiteral("nut_offset"), QObject::tr("Nut Offset"), ValueKind::Length, QStringLiteral("0 mm"))
          .withTooltip(QObject::tr("Along the hole axis; 0 puts it at the far bearing face for the grip"))
          .withVisible([](const CommandState& state) {
            return state.checked(QStringLiteral("nut")) && state.choice(QStringLiteral("hole_mode")) != QLatin1String("tapped");
          }),
      choiceInput(kConnectionPattern, QObject::tr("Pattern"),
                  {{QStringLiteral("single"), QObject::tr("One")},
                   {QStringLiteral("rectangular"), QObject::tr("Rectangular")},
                   {QStringLiteral("circular"), QObject::tr("Circular")}},
                  QStringLiteral("single")),
      selectionInput(kConnectionDirection1, QObject::tr("Direction 1"), SelectKind::Axis | SelectKind::Edge, 0, 1)
          .withAccepts([](const SelectionItem& item) { return item.kind == SelectKind::Axis || cmd::isLine(item); })
          .withTooltip(QObject::tr("Direction 1; none uses the bearing face's X axis"))
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("rectangular"); }),
      valueInput(QStringLiteral("count1"), QObject::tr("Quantity 1"), ValueKind::Unitless, QStringLiteral("2"))
          .withStepMinimum(1)
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("rectangular"); }),
      valueInput(QStringLiteral("spacing1"), QObject::tr("Spacing 1"), ValueKind::Length, QStringLiteral("20 mm"))
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("rectangular"); }),
      selectionInput(kConnectionDirection2, QObject::tr("Direction 2"), SelectKind::Axis | SelectKind::Edge, 0, 1)
          .withAccepts([](const SelectionItem& item) { return item.kind == SelectKind::Axis || cmd::isLine(item); })
          .withTooltip(QObject::tr("Direction 2; none uses the bearing face's Y axis"))
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("rectangular"); }),
      valueInput(QStringLiteral("count2"), QObject::tr("Quantity 2"), ValueKind::Unitless, QStringLiteral("1"))
          .withStepMinimum(1)
          .withVisible([](const CommandState& state) {
            return state.choice(kConnectionPattern) == QLatin1String("rectangular") && state.value(QStringLiteral("count2")) > 1.0;
          }),
      valueInput(QStringLiteral("spacing2"), QObject::tr("Spacing 2"), ValueKind::Length, QStringLiteral("20 mm"))
          .withVisible([](const CommandState& state) {
            return state.choice(kConnectionPattern) == QLatin1String("rectangular") && state.value(QStringLiteral("count2")) > 1.0;
          }),
      selectionInput(kConnectionAxis, QObject::tr("Pattern Axis"), SelectKind::Axis | SelectKind::Edge, 1, 1)
          .withAccepts([](const SelectionItem& item) { return item.kind == SelectKind::Axis || cmd::isLine(item); })
          .withTooltip(QObject::tr("The centre axis for every copy of the seed hole"))
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("circular"); }),
      valueInput(QStringLiteral("count"), QObject::tr("Quantity"), ValueKind::Unitless, QStringLiteral("4"))
          .withStepMinimum(2)
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("circular"); }),
      valueInput(QStringLiteral("pattern_angle"), QObject::tr("Total Angle"), ValueKind::Angle, QStringLiteral("360 deg"))
          .withVisible([](const CommandState& state) { return state.choice(kConnectionPattern) == QLatin1String("circular"); }),
  };
  def.inputs = inputs;
  def.init = [part](CommandState& state, const CommandContext&) {
    const FastenerTable table = fastenerTable(part->table);
    const QString row = str(part->library, "config");
    QString size = row.section(QLatin1Char('x'), 0, 0);
    bool found = false;
    for (const FastenerSizeGroup& group : table.groups) {
      found = found || group.size == size;
    }
    if (!found && !table.groups.isEmpty()) {
      size = table.groups.first().size;
    }
    state.setChoice(QStringLiteral("size"), size);
    qInfo().noquote() << QStringLiteral("Design generator %1 %2 started for %3")
                             .arg(generator::boltConnectionModuleId(), generator::boltConnectionModuleVersion(),
                                  part->name);
  };
  def.inspect = [part](const CommandState& state, const CommandContext& context) {
    Inspection result;
    if (state.items(kConnectionFace).isEmpty()) {
      result.text = QObject::tr("Choose the bolt size, then click a planar bearing face at the hole centre.");
      result.log = QStringLiteral("Bolt connection preview: choose the bearing face");
      return result;
    }
    const ConnectionInputs input = connectionInputs(*part, state, context);
    result.text = connectionText(input);
    result.log = QStringLiteral("Bolt connection preview: %1").arg(
        input.plan.ok ? QStringLiteral("%1 %2, hole %3, grip %4").arg(input.plan.size, input.plan.row).arg(
                            input.plan.holeDiameter).arg(input.plan.grip)
                      : input.plan.error);
    if (!input.plan.ok) {
      result.error = input.plan.error;
    }
    return result;
  };
  def.apply = [part, &host](CommandState& state, const CommandContext& context) {
    const ConnectionInputs input = connectionInputs(*part, state, context);
    if (!input.plan.ok) {
      host.showStatus(input.plan.error, NoticeLevel::Error);
      return false;
    }
    const Selection faces = state.items(kConnectionFace);
    if (faces.isEmpty() || !faces.first().at) {
      host.showStatus(QObject::tr("Click the bearing face at the hole centre."), NoticeLevel::Error);
      return false;
    }
    const SelectionItem face = faces.first();
    const Active active = activeOf(context);
    if (!pathFromActive(face, active).value_or(QStringLiteral("x")).isEmpty()) {
      host.showStatus(QObject::tr("Activate the component that owns the bearing face; the connection is created there."),
                      NoticeLevel::Error);
      return false;
    }
    const gp_Pnt localPoint((*face.at)[0], (*face.at)[1], (*face.at)[2]);
    const int first = nextFeatureNumber(context);
    const QString holeUid = QStringLiteral("F%1").arg(first);
    const QString holePatternUid = QStringLiteral("F%1").arg(first + 1);
    QJsonArray clickPoint{localPoint.X(), localPoint.Y(), localPoint.Z()};
    QJsonArray holePoints;
    holePoints.append(clickPoint);

    QJsonObject holeDef{
        {QStringLiteral("type"), QStringLiteral("hole")},
        {QStringLiteral("placement"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("face")},
                     {QStringLiteral("body"), face.owner},
                     {QStringLiteral("face"), face.name},
                     {QStringLiteral("points"), holePoints}}},
        {QStringLiteral("diameter"), input.plan.drillDiameter},
        {QStringLiteral("kind"), input.plan.holeKind},
        {QStringLiteral("extent"), QJsonObject{{QStringLiteral("type"), QStringLiteral("through_all")}}},
        {QStringLiteral("cut_scope"),
         QJsonObject{{QStringLiteral("context"),
                      QJsonObject{{QStringLiteral("component"), active.component},
                                  {QStringLiteral("occurrence"), active.path}}},
                     {QStringLiteral("targets"), QJsonObject{{QStringLiteral("type"), QStringLiteral("automatic")}}}}},
    };
    if (input.request.holeMode == generator::HoleMode::Clearance) {
      holeDef.insert(QStringLiteral("clearance"),
                     QJsonObject{{QStringLiteral("size"), input.plan.size},
                                 {QStringLiteral("fit"), input.plan.fit}});
    } else {
      holeDef.insert(QStringLiteral("thread"),
                     QJsonObject{{QStringLiteral("standard"), QStringLiteral("iso_metric")},
                                 {QStringLiteral("designation"), input.plan.threadDesignation},
                                 {QStringLiteral("class"), QStringLiteral("6H")},
                                 {QStringLiteral("modeled"), false}});
    }

    QJsonArray commands{
        QJsonObject{{QStringLiteral("cmd"), QStringLiteral("add_feature")},
                    {QStringLiteral("def"), holeDef},
                    {QStringLiteral("uid"), holeUid},
                    {QStringLiteral("name"), QStringLiteral("Bolted Connection Hole")}}};

    const QString pattern = state.choice(kConnectionPattern);
    QJsonObject holePatternDef;
    bool patterned = false;
    int patternCopies = 0;
    if (pattern == QLatin1String("rectangular")) {
      const int count1 = std::max(1, static_cast<int>(std::lround(state.value(QStringLiteral("count1")))));
      const int count2 = std::max(1, static_cast<int>(std::lround(state.value(QStringLiteral("count2")))));
      const std::optional<cmd::PlaneFrame> frame = cmd::frameOf(face, context);
      if (!frame || (count1 < 2 && count2 < 2)) {
        host.showStatus(QObject::tr("A rectangular connection pattern needs a quantity of at least two."),
                        NoticeLevel::Error);
        return false;
      }
      const gp_Trsf back = active.world.Inverted();
      gp_Dir x = frame->x.Transformed(back);
      gp_Dir y = frame->y.Transformed(back);
      if (!state.items(kConnectionDirection1).isEmpty()) {
        const std::optional<gp_Dir> picked = localDirection(state.items(kConnectionDirection1).first(), active, context);
        if (!picked) {
          host.showStatus(QObject::tr("Choose a straight Direction 1 axis or edge."), NoticeLevel::Error);
          return false;
        }
        x = *picked;
      }
      if (!state.items(kConnectionDirection2).isEmpty()) {
        const std::optional<gp_Dir> picked = localDirection(state.items(kConnectionDirection2).first(), active, context);
        if (!picked) {
          host.showStatus(QObject::tr("Choose a straight Direction 2 axis or edge."), NoticeLevel::Error);
          return false;
        }
        y = *picked;
      }
      holePatternDef = {{QStringLiteral("type"), QStringLiteral("rectangular_pattern")},
                        {QStringLiteral("objects"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("features")},
                                     {QStringLiteral("features"), QJsonArray{holeUid}}}},
                        {QStringLiteral("direction1"),
                         QJsonObject{{QStringLiteral("axis"), fixedAxis(localPoint, x)},
                                     {QStringLiteral("quantity"), state.expression(QStringLiteral("count1"))},
                                     {QStringLiteral("distance"), state.expression(QStringLiteral("spacing1"))}}},
                        {QStringLiteral("distance_type"), QStringLiteral("spacing")}};
      if (count2 > 1) {
        holePatternDef.insert(
            QStringLiteral("direction2"),
            QJsonObject{{QStringLiteral("axis"), fixedAxis(localPoint, y)},
                        {QStringLiteral("quantity"), state.expression(QStringLiteral("count2"))},
                        {QStringLiteral("distance"), state.expression(QStringLiteral("spacing2"))}});
      }
      patterned = count1 > 1 || count2 > 1;
      patternCopies = count1 * count2 - 1;
    } else if (pattern == QLatin1String("circular")) {
      const Selection axes = state.items(kConnectionAxis);
      if (axes.isEmpty()) {
        host.showStatus(QObject::tr("Choose the Pattern Axis."), NoticeLevel::Error);
        return false;
      }
      const std::optional<gp_Dir> axis = localDirection(axes.first(), active, context);
      if (!axis) {
        host.showStatus(QObject::tr("The Pattern Axis must be a straight axis or edge."), NoticeLevel::Error);
        return false;
      }
      holePatternDef = {{QStringLiteral("type"), QStringLiteral("circular_pattern")},
                        {QStringLiteral("objects"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("features")},
                                     {QStringLiteral("features"), QJsonArray{holeUid}}}},
                        {QStringLiteral("axis"), fixedAxis(localPoint, *axis)},
                        {QStringLiteral("quantity"), state.expression(QStringLiteral("count"))},
                        {QStringLiteral("angle"), state.expression(QStringLiteral("pattern_angle"))}};
      patterned = true;
      patternCopies = std::max(0, static_cast<int>(std::lround(state.value(QStringLiteral("count")))) - 1);
    }
    if (patterned) {
      commands.append(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("add_feature")},
                                  {QStringLiteral("def"), holePatternDef},
                                  {QStringLiteral("uid"), holePatternUid},
                                  {QStringLiteral("name"), QStringLiteral("Bolted Connection Pattern")}});
    }

    SelectionItem wall{SelectKind::Face, face.owner, holeUid + QStringLiteral(":hole0.wall"), QStringLiteral("cylinder"),
                       face.occurrence};
    wall.at = face.at;
    QJsonObject at{{QStringLiteral("geometry"), wall.reference()},
                   {QStringLiteral("point"), xyzJson(localPoint.X(), localPoint.Y(), localPoint.Z())}};
    if (const std::optional<cmd::PlaneFrame> faceFrame = cmd::frameOf(face, context)) {
      const gp_Dir toward(gp_Vec(faceFrame->normal).Transformed(active.world.Inverted()));
      at.insert(QStringLiteral("toward"), xyzJson(toward.X(), toward.Y(), toward.Z()));
    }
    const QString boltOffset = QStringLiteral("0 mm");
    commands.append(connectionInsert(*part, at, input.plan.row, boltOffset));
    int hardware = 1;
    if (input.washer) {
      commands.append(connectionInsert(*input.washer, at, input.plan.size, QStringLiteral("0 mm")));
      ++hardware;
    }
    if (input.nut) {
      QString nutOffset = state.expression(QStringLiteral("nut_offset"));
      if (std::abs(state.value(QStringLiteral("nut_offset"))) <= 1e-9) {
        const double automatic = -input.plan.grip;
        nutOffset = QStringLiteral("%1 mm").arg(automatic, 0, 'g', 12);
      }
      commands.append(connectionInsert(*input.nut, at, input.plan.size, nutOffset));
      ++hardware;
    }

    const QSet<QString> before = occurrencePaths(context);
    if (!host.runModelCommands(commands, QObject::tr("Bolted Connection %1").arg(input.plan.row))) {
      return false;
    }
    QStringList added;
    for (const QString& path : treeOccurrences(context)) {
      if (!before.contains(path)) {
        added.append(path);
      }
    }

    int copies = 0;
    if (patterned && added.size() >= hardware) {
      added = added.mid(added.size() - hardware);
      QJsonObject follow = componentPatternDefinition(QJsonArray::fromStringList(added), holePatternUid);
      QJsonObject result;
      if (host.runModelCommand(
              {{QStringLiteral("cmd"), QStringLiteral("add_feature")},
               {QStringLiteral("def"), follow},
               {QStringLiteral("uid"), QStringLiteral("F%1").arg(nextFeatureNumber(context))},
               {QStringLiteral("name"), QStringLiteral("Bolted Connection Follow")}},
              &result)) {
        copies = patternCopies;
      }
    }
    qInfo().noquote()
        << QStringLiteral("Design generator %1 %2: bolted connection %3, grip %4 mm, hole %5 mm %6, "
                          "washers %7, nuts %8, patterned copies %9")
               .arg(generator::boltConnectionModuleId(), generator::boltConnectionModuleVersion(),
                    input.plan.row)
               .arg(input.plan.grip, 0, 'f', 3)
               .arg(input.plan.holeDiameter, 0, 'f', 3)
               .arg(input.plan.holeKind.value(QStringLiteral("type")).toString(),
                    input.washer ? input.washer->name : QStringLiteral("-"),
                    input.nut ? input.nut->name : QStringLiteral("-"))
               .arg(copies);
    QStringList notes;
    notes << QObject::tr("Created %1 bolted connection with a Ø%2 mm hole.")
                 .arg(input.plan.row)
                 .arg(input.plan.holeDiameter, 0, 'g', 6);
    notes += input.plan.warnings;
    if (input.request.withWasher && !input.washer) {
      notes << QObject::tr("No matching washer was found in the bolt's library.");
    }
    if (input.request.withNut && !input.nut) {
      notes << QObject::tr("No matching nut was found in the bolt's library.");
    }
    host.showStatus(notes.join(QLatin1Char(' ')), input.plan.warnings.isEmpty() ? NoticeLevel::Information
                                                                                : NoticeLevel::Warning);
    state.setItems(kConnectionFace, {});
    return true;
  };
  return def;
}

} // namespace

void registerMountCommands(CommandRegistry& registry, DocumentHost& host, std::shared_ptr<MountPart> part) {
  registry.add(mountPartCommand(part, host));
  registry.add(boltConnectionCommand(part, host));
}

} // namespace mitcad
