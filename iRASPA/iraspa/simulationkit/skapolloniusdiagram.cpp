/********************************************************************************************************************
    iRASPA: GPU-accelated visualisation software for materials scientists
    Copyright (c) 2016-2021 David Dubbeldam, Sofia Calero, Thijs J.H. Vlugt.
 ********************************************************************************************************************/

#include "skapolloniusdiagram.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "skvoronoi.h"

namespace
{
constexpr double kPi = 3.14159265358979323846;

// v - floor(v) rounds to 1.0 for tiny negative components (e.g. -5e-17); that is mapped to 0.0 to stay in [0, 1)
double3 skFract(const double3 &p)
{
  double3 s(p.x - std::floor(p.x), p.y - std::floor(p.y), p.z - std::floor(p.z));
  if (s.x >= 1.0)
    s.x = 0.0;
  if (s.y >= 1.0)
    s.y = 0.0;
  if (s.z >= 1.0)
    s.z = 0.0;
  return s;
}

// a zero vector stays zero instead of becoming NaN
double3 skNormalize(const double3 &v)
{
  const double length = std::sqrt((v.x * v.x) + (v.y * v.y) + (v.z * v.z));
  if (length == 0.0)
    return v;
  return double3(v.x / length, v.y / length, v.z / length);
}

bool skSiteImageLess(const std::pair<int, int3> &lhs, const std::pair<int, int3> &rhs)
{
  if (lhs.first != rhs.first)
    return lhs.first < rhs.first;
  if (lhs.second.x != rhs.second.x)
    return lhs.second.x < rhs.second.x;
  if (lhs.second.y != rhs.second.y)
    return lhs.second.y < rhs.second.y;
  return lhs.second.z < rhs.second.z;
}

bool skSiteImageEqual(const std::pair<int, int3> &lhs, const std::pair<int, int3> &rhs)
{
  return lhs.first == rhs.first && lhs.second == rhs.second;
}

std::vector<std::pair<int, int3>> skUniquedSiteImages(std::vector<std::pair<int, int3>> items)
{
  std::sort(items.begin(), items.end(), skSiteImageLess);
  std::vector<std::pair<int, int3>> unique;
  unique.reserve(items.size());
  for (const auto &item : items)
  {
    if (unique.empty() || !skSiteImageEqual(unique.back(), item))
      unique.push_back(item);
  }
  return unique;
}

std::pair<int32_t, int32_t> skSplitCoordinate(int32_t coordinate, int32_t extent)
{
  int32_t image = 0;
  if (coordinate >= 0)
    image = coordinate / extent;
  else
    image = -(((-coordinate) + extent - 1) / extent);
  return {coordinate - image * extent, image};
}

int skFindParent(std::vector<int> &parent, int node)
{
  int current = node;
  while (parent[static_cast<size_t>(current)] != current)
  {
    parent[static_cast<size_t>(current)] = parent[static_cast<size_t>(parent[static_cast<size_t>(current)])];
    current = parent[static_cast<size_t>(current)];
  }
  return current;
}

struct SKApolloniusSiteTuple
{
  std::array<int64_t, 16> data{};
  int64_t orientation = 0;

  bool operator==(const SKApolloniusSiteTuple &other) const
  {
    return data == other.data && orientation == other.orientation;
  }

  bool operator<(const SKApolloniusSiteTuple &other) const
  {
    if (data != other.data)
      return data < other.data;
    return orientation < other.orientation;
  }
};

struct SKApolloniusSiteTupleHash
{
  size_t operator()(const SKApolloniusSiteTuple &key) const
  {
    size_t h = 0;
    for (int64_t value : key.data)
      hash_combine(h, value);
    hash_combine(h, key.orientation);
    return h;
  }
};

struct Int64VectorHash
{
  size_t operator()(const std::vector<int64_t> &key) const
  {
    size_t h = 0;
    for (int64_t value : key)
      hash_combine(h, value);
    return h;
  }
};

struct Int3Hash
{
  size_t operator()(const int3 &key) const
  {
    size_t h = 0;
    hash_combine(h, key.x);
    hash_combine(h, key.y);
    hash_combine(h, key.z);
    return h;
  }
};

std::pair<SKApolloniusSiteTuple, int3> skCanonicalTuple(const std::vector<int> &indices,
                                                       const std::vector<int3> &images, int count,
                                                       std::array<int, 4> *permutation)
{
  struct Pair
  {
    int64_t a = 0, b = 0, c = 0, d = 0, e = 0;
  };
  std::array<Pair, 4> pairs{};
  for (int i = 0; i < count; ++i)
    pairs[static_cast<size_t>(i)] = {static_cast<int64_t>(indices[static_cast<size_t>(i)]),
                                     static_cast<int64_t>(images[static_cast<size_t>(i)].x),
                                     static_cast<int64_t>(images[static_cast<size_t>(i)].y),
                                     static_cast<int64_t>(images[static_cast<size_t>(i)].z),
                                     static_cast<int64_t>(i)};

  std::sort(pairs.begin(), pairs.begin() + count, [](const Pair &lhs, const Pair &rhs) {
    if (lhs.a != rhs.a)
      return lhs.a < rhs.a;
    if (lhs.b != rhs.b)
      return lhs.b < rhs.b;
    if (lhs.c != rhs.c)
      return lhs.c < rhs.c;
    return lhs.d < rhs.d;
  });

  const int3 appliedOffset(static_cast<int>(pairs[0].b), static_cast<int>(pairs[0].c),
                           static_cast<int>(pairs[0].d));
  SKApolloniusSiteTuple key;
  for (int i = 0; i < count; ++i)
  {
    key.data[static_cast<size_t>(4 * i + 0)] = pairs[static_cast<size_t>(i)].a;
    key.data[static_cast<size_t>(4 * i + 1)] = pairs[static_cast<size_t>(i)].b - appliedOffset.x;
    key.data[static_cast<size_t>(4 * i + 2)] = pairs[static_cast<size_t>(i)].c - appliedOffset.y;
    key.data[static_cast<size_t>(4 * i + 3)] = pairs[static_cast<size_t>(i)].d - appliedOffset.z;
    if (permutation != nullptr)
      (*permutation)[static_cast<size_t>(i)] = static_cast<int>(pairs[static_cast<size_t>(i)].e);
  }
  return {key, appliedOffset};
}

std::pair<SKApolloniusSiteTuple, int3> skCanonicalTuple(const std::vector<int> &indices,
                                                       const std::vector<int3> &images, int count)
{
  return skCanonicalTuple(indices, images, count, nullptr);
}

std::vector<int> skCoincidentGroups(double3x3 unitCell, double3x3 inverseCell,
                                    const double3 &perpendicularWidths, const std::vector<double3> &positions,
                                    double tolerance)
{
  // no positive tolerance: nothing coincides, and the bucket width below would divide by it
  if (!(tolerance > 0.0))
  {
    std::vector<int> alone(positions.size());
    std::iota(alone.begin(), alone.end(), 0);
    return alone;
  }

  const int32_t mostDivisions = 1 << 20;
  auto divisionsAlong = [&](double width) -> int32_t {
    const double raw = std::min(width / tolerance, 1.0e9);
    return std::max(int32_t(1), std::min(static_cast<int32_t>(raw), mostDivisions));
  };
  const int3 divisions(divisionsAlong(perpendicularWidths.x), divisionsAlong(perpendicularWidths.y),
                       divisionsAlong(perpendicularWidths.z));

  auto cellOf = [&](const double3 &position) -> int3 {
    const double3 fractional = skFract(inverseCell * position);
    return int3(std::min(divisions.x - 1, static_cast<int32_t>(fractional.x * double(divisions.x))),
                std::min(divisions.y - 1, static_cast<int32_t>(fractional.y * double(divisions.y))),
                std::min(divisions.z - 1, static_cast<int32_t>(fractional.z * double(divisions.z))));
  };

  std::unordered_map<int3, std::vector<int>, Int3Hash> occupants;
  // Coincidence is transitive: a vertex within tolerance of two earlier copies that are slightly further apart
  // than the tolerance from each other joins them into one group. Every match is united (union-find), not only
  // the first, which used to leave such copies in separate groups.
  std::vector<int> parent(positions.size(), 0);
  for (size_t p = 0; p < positions.size(); ++p)
    parent[p] = static_cast<int>(p);
  for (size_t p = 0; p < positions.size(); ++p)
  {
    const int3 own = cellOf(positions[p]);

    for (int32_t ox = -1; ox <= 1; ++ox)
    {
      for (int32_t oy = -1; oy <= 1; ++oy)
      {
        for (int32_t oz = -1; oz <= 1; ++oz)
        {
          const int3 neighbour(((own.x + ox + divisions.x) % divisions.x),
                               ((own.y + oy + divisions.y) % divisions.y),
                               ((own.z + oz + divisions.z) % divisions.z));
          const auto it = occupants.find(neighbour);
          if (it == occupants.end())
            continue;
          for (int other : it->second)
          {
            double3 delta = inverseCell * (positions[p] - positions[static_cast<size_t>(other)]);
            delta = double3(delta.x - std::round(delta.x), delta.y - std::round(delta.y),
                            delta.z - std::round(delta.z));
            if ((unitCell * delta).length() < tolerance)
            {
              const int left = skFindParent(parent, static_cast<int>(p));
              const int right = skFindParent(parent, other);
              if (left != right)
                parent[static_cast<size_t>(left)] = right;
            }
          }
        }
      }
    }
    occupants[own].push_back(static_cast<int>(p));
  }

  // the representative of each vertex's group (a vertex alone in its group is its own)
  std::vector<int> group(positions.size(), 0);
  for (size_t p = 0; p < positions.size(); ++p)
    group[p] = skFindParent(parent, static_cast<int>(p));
  return group;
}

// Whether site m, tangent where sites i, j and k are, lies on their curve all along it. The curve is what the two
// equations of the trisector cut out, and every one of them is a row (c_m - c_i, r_m - r_i, K_m - K_i). A site
// tangent at a point of the curve has its K settled by its other two entries, so it adds no equation exactly when
// its first two entries are a combination of those of the two others in the triple.
bool skOnCurveOf(const std::vector<double3> &centres, const std::vector<double> &radii, int i, int j, int k, int m)
{
  const double sameCurveTolerance = 1.0e-9;
  using Row = std::array<double, 4>;
  auto row = [&](int site) -> Row {
    const double3 offset = centres[static_cast<size_t>(site)] - centres[static_cast<size_t>(i)];
    return Row{{offset.x, offset.y, offset.z, radii[static_cast<size_t>(site)] - radii[static_cast<size_t>(i)]}};
  };
  auto inner = [](const Row &lhs, const Row &rhs) -> double {
    return lhs[0] * rhs[0] + lhs[1] * rhs[1] + lhs[2] * rhs[2] + lhs[3] * rhs[3];
  };
  // Gram-Schmidt. A zero row (a site coinciding with site i) has no direction to remove along; the division by its
  // norm gave 0/0.
  auto remove = [&](Row &from, const Row &along) {
    const double norm = inner(along, along);
    if (norm == 0.0)
      return;
    const double share = inner(from, along) / norm;
    for (size_t c = 0; c < 4; ++c)
      from[c] -= share * along[c];
  };

  const Row first = row(j);
  Row second = row(k);
  Row candidate = row(m);
  const double size = inner(candidate, candidate);
  const double secondSize = inner(second, second);
  remove(second, first);
  // a second row that is a multiple of the first (three sites in line with radii changing linearly) leaves only
  // round-off, along which the candidate would be divided by nearly nothing: the rows then span one direction and
  // the candidate is tested against that
  if (inner(second, second) <= sameCurveTolerance * sameCurveTolerance * secondSize)
    second = Row{{0.0, 0.0, 0.0, 0.0}};
  remove(candidate, first);
  remove(candidate, second);
  return inner(candidate, candidate) <= sameCurveTolerance * sameCurveTolerance * size;
}

// The sites on one curve in cyclic order round its direction, from their unit directions at a point of it.
std::vector<int> skCyclicOrder(const std::vector<double3> &unitToSite, std::vector<int> sites,
                               const double3 &direction)
{
  double3 middle(0.0, 0.0, 0.0);
  for (int s : sites)
    middle = middle + unitToSite[static_cast<size_t>(s)];
  middle = (1.0 / static_cast<double>(sites.size())) * middle;
  // the angles are measured from the first site that does not sit at the middle; when every site does (all their
  // directions coincide) there is no order to decide, and the normalisation divided by zero
  double3 across(0.0, 0.0, 0.0);
  for (int s : sites)
  {
    across = unitToSite[static_cast<size_t>(s)] - middle;
    if (across.length_squared() > 0.0)
      break;
  }
  if (!(across.length_squared() > 0.0))
    return sites;
  across = (1.0 / across.length()) * across;
  const double3 round = double3::cross(direction, across);
  std::vector<std::pair<double, int>> byAngle;
  for (int s : sites)
  {
    const double3 offset = unitToSite[static_cast<size_t>(s)] - middle;
    byAngle.emplace_back(std::atan2(double3::dot(offset, round), double3::dot(offset, across)), s);
  }
  std::sort(byAngle.begin(), byAngle.end());
  for (size_t s = 0; s < sites.size(); ++s)
    sites[s] = byAngle[s].second;
  return sites;
}

// A rate too small to have a reliable sign means one of two things. The site can lie on the same curve as the
// triple, in which case it is tied with them along the whole of it and there is nothing to decide: every triple
// of such a set names one curve, so they are one branch and it holds them all, in cyclic order round the direction.
// Otherwise the gap is governed by curvature rather than slope, which this test cannot see; such a branch is
// admitted and reported through `ambiguous`.
std::vector<SKApolloniusBranch> skVertexBranches(const double3 &centre, const std::vector<double3> &siteCentres,
                                                 const std::vector<double> &siteRadii, int &ambiguous)
{
  const int count = static_cast<int>(siteCentres.size());
  std::vector<double3> unitToSite(static_cast<size_t>(count));
  for (int s = 0; s < count; ++s)
  {
    const double3 delta = centre - siteCentres[static_cast<size_t>(s)];
    const double length = delta.length();
    unitToSite[static_cast<size_t>(s)] = (length > 1.0e-12) ? (1.0 / length) * delta : double3();
  }

  const double decidableRate = 1.0e-9;
  std::vector<SKApolloniusBranch> branches;
  std::vector<std::vector<int>> facets; // the sites of each branch by position, to know one seen before
  for (int i = 0; i < count; ++i)
  {
    for (int j = i + 1; j < count; ++j)
    {
      for (int k = j + 1; k < count; ++k)
      {
        double3 tangent = double3::cross(unitToSite[static_cast<size_t>(i)] - unitToSite[static_cast<size_t>(j)],
                                         unitToSite[static_cast<size_t>(j)] - unitToSite[static_cast<size_t>(k)]);
        const double length = tangent.length();
        if (length < 1.0e-14)
          continue;
        tangent = (1.0 / length) * tangent;

        for (double sign : {1.0, -1.0})
        {
          const double3 direction = sign * tangent;
          bool outgoing = true;
          bool undecided = false;
          std::vector<int> facet = {i, j, k};
          for (int m = 0; m < count && outgoing; ++m)
          {
            if (m == i || m == j || m == k)
              continue;
            const double rate =
                double3::dot(unitToSite[static_cast<size_t>(m)] - unitToSite[static_cast<size_t>(i)], direction);
            if (rate < -decidableRate)
              outgoing = false;
            else if (rate <= decidableRate)
            {
              if (skOnCurveOf(siteCentres, siteRadii, i, j, k, m))
                facet.push_back(m);
              else
                undecided = true;
            }
          }
          if (!outgoing)
            continue;

          // The same curve leaving the same way, reached again through another triple of its sites.
          std::sort(facet.begin(), facet.end());
          bool seen = false;
          for (size_t b = 0; b < branches.size() && !seen; ++b)
            seen = facets[b] == facet && double3::dot(branches[b].direction, direction) > 0.0;
          if (seen)
            continue;

          if (undecided)
            ++ambiguous;
          facets.push_back(facet);
          branches.emplace_back(skCyclicOrder(unitToSite, facet, direction), direction);
        }
      }
    }
  }
  return branches;
}

// Orientation of the tetrahedron of unit directions from the centre of a tangent sphere to its four sites, taken
// in canonical site order. The directions and not the tangency points themselves, which stand at the signed radius
// along them: a negative radius puts each point on the far side of the centre, turning the tetrahedron inside out,
// so one root of each sign would come out with the same sign here and the second to be found be taken for the
// first.
int64_t skTangencyOrientation(const double3 &centre, const std::vector<double3> &siteCentres,
                              const std::array<int, 4> &permutation)
{
  std::array<double3, 4> tangency{};
  for (int i = 0; i < 4; ++i)
  {
    const double3 delta = siteCentres[static_cast<size_t>(permutation[static_cast<size_t>(i)])] - centre;
    const double length = delta.length();
    tangency[static_cast<size_t>(i)] = (length > 1.0e-12) ? (1.0 / length) * delta : double3(0.0, 0.0, 0.0);
  }
  const double determinant =
      double3::dot(tangency[1] - tangency[0], double3::cross(tangency[2] - tangency[0], tangency[3] - tangency[0]));
  return (determinant >= 0.0) ? 1 : -1;
}

namespace SKApolloniusAlgebra
{
// The two roots of a s^2 + b s + c = 0, the one written (-b + root) / 2a first and the one with the root
// taken away second, for a not zero and `squareRoot` the root of the discriminant.
//
// Written that way, one of the two is a difference of numbers nearly alike whenever a c is small beside b^2,
// and what is left of it is the rounding of the other. So the sum that does not cancel is formed once, and
// gives one root divided by a and the other as c divided by it.
std::pair<double, double> quadraticRoots(double a, double b, double c, double squareRoot)
{
  const double sum = -0.5 * (b + std::copysign(squareRoot, b));
  if (sum == 0.0)
    return {0.0, 0.0}; // b and the discriminant both nothing, so c is too: a double root at zero
  return (b >= 0.0) ? std::pair<double, double>(c / sum, sum / a) : std::pair<double, double>(sum / a, c / sum);
}

std::vector<SKApolloniusTangentSphere> solveTangencyRows(const std::array<double3, 3> &rows,
                                                         const double3 &timeCoefficients, const double3 &constants,
                                                         const double3 &referenceCentre, double referenceRadius,
                                                         bool allowNegativeRadius)
{
  std::array<std::array<double, 4>, 3> system{};
  double scale = 0.0;
  for (int i = 0; i < 3; ++i)
  {
    system[static_cast<size_t>(i)] = {rows[static_cast<size_t>(i)].x, rows[static_cast<size_t>(i)].y,
                                      rows[static_cast<size_t>(i)].z, timeCoefficients[i]};
    scale = std::max(scale, std::sqrt(rows[static_cast<size_t>(i)].length_squared() +
                                      timeCoefficients[i] * timeCoefficients[i]));
  }

  auto minorWithout = [&](int skipped) -> double {
    std::array<int, 3> kept{};
    int written = 0;
    for (int column = 0; column < 4; ++column)
    {
      if (column != skipped)
      {
        kept[static_cast<size_t>(written)] = column;
        ++written;
      }
    }
    auto entry = [&](int row, int column) -> double {
      return system[static_cast<size_t>(row)][static_cast<size_t>(kept[static_cast<size_t>(column)])];
    };
    return entry(0, 0) * (entry(1, 1) * entry(2, 2) - entry(1, 2) * entry(2, 1)) -
           entry(0, 1) * (entry(1, 0) * entry(2, 2) - entry(1, 2) * entry(2, 0)) +
           entry(0, 2) * (entry(1, 0) * entry(2, 1) - entry(1, 1) * entry(2, 0));
  };

  std::array<double, 4> along = {minorWithout(0), -minorWithout(1), minorWithout(2), -minorWithout(3)};
  const double alongNorm =
      std::sqrt(along[0] * along[0] + along[1] * along[1] + along[2] * along[2] + along[3] * along[3]);

  if (scale <= 0.0 || alongNorm < 1.0e-12 * scale * scale * scale)
    return {};

  for (int i = 0; i < 4; ++i)
    along[static_cast<size_t>(i)] /= alongNorm;

  int held = 0;
  for (int column = 1; column < 4; ++column)
  {
    if (std::abs(along[static_cast<size_t>(column)]) > std::abs(along[static_cast<size_t>(held)]))
      held = column;
  }
  std::array<int, 3> kept{};
  int written = 0;
  for (int column = 0; column < 4; ++column)
  {
    if (column != held)
    {
      kept[static_cast<size_t>(written)] = column;
      ++written;
    }
  }

  double3x3 reduced(double3(system[0][static_cast<size_t>(kept[0])], system[1][static_cast<size_t>(kept[0])],
                            system[2][static_cast<size_t>(kept[0])]),
                    double3(system[0][static_cast<size_t>(kept[1])], system[1][static_cast<size_t>(kept[1])],
                            system[2][static_cast<size_t>(kept[1])]),
                    double3(system[0][static_cast<size_t>(kept[2])], system[1][static_cast<size_t>(kept[2])],
                            system[2][static_cast<size_t>(kept[2])]));
  const double3 solved = reduced.inverse() * constants;

  std::array<double, 4> base = {0.0, 0.0, 0.0, 0.0};
  base[static_cast<size_t>(held)] = 0.0;
  for (int column = 0; column < 3; ++column)
    base[static_cast<size_t>(kept[static_cast<size_t>(column)])] = solved[column];

  const double3 baseCentre(base[0], base[1], base[2]);
  const double baseRadius = base[3];
  const double3 alongCentre(along[0], along[1], along[2]);
  const double alongRadius = along[3];

  const double3 offset = baseCentre - referenceCentre;
  const double reach = referenceRadius + baseRadius;
  const double a = double3::dot(alongCentre, alongCentre) - alongRadius * alongRadius;
  const double b = 2.0 * (double3::dot(offset, alongCentre) - reach * alongRadius);
  const double c = double3::dot(offset, offset) - reach * reach;

  std::array<double, 2> roots = {0.0, 0.0};
  int rootCount = 0;
  if (std::abs(a) < 1.0e-14)
  {
    if (std::abs(b) > 1.0e-14 * scale)
    {
      roots[static_cast<size_t>(rootCount)] = -c / b;
      ++rootCount;
    }
  }
  else
  {
    double discriminant = b * b - 4.0 * a * c;
    // A double root is a discriminant of zero formed as the difference of two equal numbers, and comes out as
    // their rounding, of either sign: four spheres in a plane whose tangent sphere has its centre in that plane
    // lost it whenever the rounding fell below zero. What is nothing against the terms it is formed of is taken
    // as nothing; those are the two squares that c is itself the difference of, c being as small as b there.
    const double discriminantScale = b * b + 4.0 * std::abs(a) * (double3::dot(offset, offset) + reach * reach);
    if (discriminant < 0.0 && discriminant >= -1.0e-11 * discriminantScale)
      discriminant = 0.0;
    if (discriminant < 0.0)
      return {};
    const std::pair<double, double> bothRoots = quadraticRoots(a, b, c, std::sqrt(discriminant));
    roots[static_cast<size_t>(rootCount++)] = bothRoots.first;
    roots[static_cast<size_t>(rootCount++)] = bothRoots.second;
  }

  std::vector<SKApolloniusTangentSphere> spheres;
  for (int root = 0; root < rootCount; ++root)
  {
    const double s = roots[static_cast<size_t>(root)];
    const double t = baseRadius + s * alongRadius;
    if (t < 0.0 && !allowNegativeRadius)
      continue;
    if (referenceRadius + t < 0.0)
      continue;
    spheres.emplace_back(baseCentre + s * alongCentre, t);
  }
  return spheres;
}

void tangencyRow(const double3 &centre, double radius, const double3 &referenceCentre, double referenceRadius,
                 double3 &row, double &timeCoefficient, double &constant)
{
  row = 2.0 * (centre - referenceCentre);
  timeCoefficient = 2.0 * (radius - referenceRadius);
  constant = (double3::dot(centre, centre) - radius * radius) -
             (double3::dot(referenceCentre, referenceCentre) - referenceRadius * referenceRadius);
}

// The line the centre of a sphere tangent to three sites lies on at one clearance, and the quadratic that places
// it along that line: a t^2 + b t + c = 0 for the centre base + t direction. Nothing where the two linear
// conditions do not meet in a line, which is where the three centres are collinear.
//
// The base is linear in the clearance and the direction does not depend on it, so the discriminant
// b^2 - 4 a c is a quadratic polynomial of the clearance: the clearances at which the trisector exists are an
// interval between its roots (or what lies outside them).
struct TrisectorLevel
{
  double3 base{};
  double3 direction{};
  double directionLength = 0.0;
  double a = 0.0;
  double b = 0.0;
  double discriminant = 0.0;
};

std::optional<TrisectorLevel> trisectorLevel(const std::vector<double3> &centres, const std::vector<double> &radii,
                                             double clearance)
{
  const double referenceDistance = radii[0] + clearance;

  std::array<double3, 2> rows{};
  std::array<double, 2> constants = {0.0, 0.0};
  for (int i = 0; i < 2; ++i)
  {
    double timeCoefficient = 0.0;
    tangencyRow(centres[static_cast<size_t>(i + 1)], radii[static_cast<size_t>(i + 1)], centres[0], radii[0],
                rows[static_cast<size_t>(i)], timeCoefficient, constants[static_cast<size_t>(i)]);
    constants[static_cast<size_t>(i)] -= timeCoefficient * clearance;
  }

  const double3 direction = double3::cross(rows[0], rows[1]);
  const double directionLength = direction.length();
  const double scale = std::max(rows[0].length(), rows[1].length());
  if (scale <= 0.0 || directionLength < 1.0e-12 * scale * scale)
    return std::nullopt;

  double3x3 matrix(double3(rows[0].x, rows[1].x, direction.x), double3(rows[0].y, rows[1].y, direction.y),
                   double3(rows[0].z, rows[1].z, direction.z));
  if (std::abs(matrix.determinant()) < 1.0e-30)
    return std::nullopt;
  const double3 base = matrix.inverse() * double3(constants[0], constants[1], 0.0);

  const double3 offset = base - centres[0];
  const double a = double3::dot(direction, direction);
  const double b = 2.0 * double3::dot(offset, direction);
  const double c = double3::dot(offset, offset) - referenceDistance * referenceDistance;

  TrisectorLevel level;
  level.base = base;
  level.direction = direction;
  level.directionLength = directionLength;
  level.a = a;
  level.b = b;
  level.discriminant = b * b - 4.0 * a * c;
  return level;
}

std::vector<double3> trisectorPointsAtClearance(const std::vector<double3> &centres, const std::vector<double> &radii,
                                                double clearance)
{
  // The conditions below are the tangencies squared, so a clearance deeper than any of the three radii would be
  // answered with the extraneous roots of the squaring.
  const double referenceDistance = radii[0] + clearance;
  if (referenceDistance < 0.0 || radii[1] + clearance < 0.0 || radii[2] + clearance < 0.0)
    return {};

  const std::optional<TrisectorLevel> level = trisectorLevel(centres, radii, clearance);
  if (!level || level->discriminant < 0.0)
    return {};
  const double3 &base = level->base;
  const double3 &direction = level->direction;
  const double directionLength = level->directionLength;
  const double a = level->a;
  const double b = level->b;

  const double root = std::sqrt(level->discriminant);
  std::vector<double3> points;
  points.push_back(base + ((-b + root) / (2.0 * a)) * direction);

  // The two are one where they lie within a billionth of an Angstrom of each other. That is a distance and has to
  // be asked as one: the coefficients of the quadratic are of different powers of a length, so against a sum of
  // them how near the two have to be to count as one would depend on how large the structure is.
  if ((root / a) * directionLength > 1.0e-9)
    points.push_back(base + ((-b - root) / (2.0 * a)) * direction);
  return points;
}

// The trisector of three sites whose centres lie on one line: a circle about that line, of one clearance the
// whole way round. With x the place along the line and rho the distance from it, the tangencies are
// (x - t_i)^2 + rho^2 = (r_i + clearance)^2 with t_i the places of the centres, and the differences of them are
// two linear conditions on x and the clearance. Nothing where the centres are not on a line (to the tolerance at
// which 'trisectorLevel' gives up), or where there is no such circle.
struct TrisectorCircle
{
  double3 centre{};
  double3 axis{};
  double radius = 0.0;
  double clearance = 0.0;
};

std::optional<TrisectorCircle> collinearTrisectorCircle(const std::vector<double3> &centres,
                                                        const std::vector<double> &radii)
{
  const double3 first = centres[1] - centres[0];
  const double3 second = centres[2] - centres[0];
  const double scale = 2.0 * std::max(first.length(), second.length());
  if (scale <= 0.0 || 4.0 * double3::cross(first, second).length() >= 1.0e-12 * scale * scale)
    return std::nullopt;

  const double3 axis = skNormalize(first.length() > second.length() ? first : second);
  const double t1 = double3::dot(first, axis);
  const double t2 = double3::dot(second, axis);
  const double d1 = radii[1] - radii[0];
  const double d2 = radii[2] - radii[0];
  // -2 t_i x - 2 d_i clearance = r_i^2 - r_0^2 - t_i^2
  const double rhs1 = radii[1] * radii[1] - radii[0] * radii[0] - t1 * t1;
  const double rhs2 = radii[2] * radii[2] - radii[0] * radii[0] - t2 * t2;
  const double determinant = 4.0 * (t1 * d2 - t2 * d1);
  const double size = std::max(std::max(std::abs(t1), std::abs(t2)), std::max(std::abs(d1), std::abs(d2)));
  if (std::abs(determinant) <= 1.0e-12 * size * size)
    return std::nullopt;
  const double x = (-2.0 * d2 * rhs1 + 2.0 * d1 * rhs2) / determinant;
  const double clearance = (-2.0 * t1 * rhs2 + 2.0 * t2 * rhs1) / determinant;
  if (radii[0] + clearance < 0.0 || radii[1] + clearance < 0.0 || radii[2] + clearance < 0.0)
    return std::nullopt;
  const double radiusSquared = (radii[0] + clearance) * (radii[0] + clearance) - x * x;
  if (!(radiusSquared > 1.0e-18))
    return std::nullopt;

  TrisectorCircle circle;
  circle.centre = centres[0] + x * axis;
  circle.axis = axis;
  circle.radius = std::sqrt(radiusSquared);
  circle.clearance = clearance;
  return circle;
}

// The pair of directions the angle about the axis of a bisector sheet is measured in.
std::pair<double3, double3> sheetAngleFrame(const double3 &axis)
{
  const double3 reference = (std::abs(axis.x) < 0.9) ? double3(1.0, 0.0, 0.0) : double3(0.0, 1.0, 0.0);
  double3 inPlane = double3::cross(axis, reference);
  inPlane = (1.0 / inPlane.length()) * inPlane;
  return {inPlane, double3::cross(axis, inPlane)};
}

std::optional<double3> bisectorSheetPoint(const double3 &firstCentre, double firstRadius, const double3 &secondCentre,
                                          double secondRadius, double clearance, double angle)
{
  const double firstDistance = firstRadius + clearance;
  const double secondDistance = secondRadius + clearance;
  if (firstDistance < 0.0 || secondDistance < 0.0)
    return std::nullopt;

  double3 axis = secondCentre - firstCentre;
  const double separation = axis.length();
  if (separation < 1.0e-12)
    return std::nullopt;
  axis = (1.0 / separation) * axis;

  const double along =
      (separation * separation + firstDistance * firstDistance - secondDistance * secondDistance) / (2.0 * separation);
  const double radialSquared = firstDistance * firstDistance - along * along;
  if (radialSquared < 0.0)
    return std::nullopt;
  const double radial = std::sqrt(radialSquared);

  const std::pair<double3, double3> frame = sheetAngleFrame(axis);
  const double3 &inPlane = frame.first;
  const double3 &across = frame.second;
  return firstCentre + along * axis + (radial * std::cos(angle)) * inPlane + (radial * std::sin(angle)) * across;
}

// A point of a bisector sheet the other way about: the sheet laid flat as a disc, with the distance from the
// centre the clearance above the apex and the angle the angle about the axis. The sheet is one branch of a
// hyperboloid of revolution, or a plane, and either way this is one to one, so curves on the sheet keep their
// nesting on the disc.
double2 flattenedOnSheet(const double3 &firstCentre, double firstRadius, const double3 &secondCentre,
                         double secondRadius, const double3 &point)
{
  double3 axis = secondCentre - firstCentre;
  const double separation = axis.length();
  axis = (1.0 / separation) * axis;
  const std::pair<double3, double3> frame = sheetAngleFrame(axis);
  const double3 offset = point - firstCentre;
  const double apex = 0.5 * (separation - firstRadius - secondRadius);
  const double height = std::max(0.0, offset.length() - firstRadius - apex);
  const double angle = std::atan2(double3::dot(offset, frame.second), double3::dot(offset, frame.first));
  return double2(height * std::cos(angle), height * std::sin(angle));
}

std::vector<SKApolloniusTangentSphere> tangentSpheresOf(const std::vector<double3> &centres,
                                                        const std::vector<double> &radii, bool allowNegativeRadius)
{
  std::array<double3, 3> rows{};
  double3 timeArray{};
  double3 constantArray{};
  for (int i = 0; i < 3; ++i)
  {
    tangencyRow(centres[static_cast<size_t>(i + 1)], radii[static_cast<size_t>(i + 1)], centres[0], radii[0],
                rows[static_cast<size_t>(i)], timeArray[i], constantArray[i]);
  }

  const std::vector<SKApolloniusTangentSphere> solutions =
      solveTangencyRows(rows, timeArray, constantArray, centres[0], radii[0], allowNegativeRadius);

  std::vector<SKApolloniusTangentSphere> kept;
  for (const SKApolloniusTangentSphere &sphere : solutions)
  {
    bool tangent = true;
    for (int i = 0; i < 4 && tangent; ++i)
    {
      const double tangentDistance = radii[static_cast<size_t>(i)] + sphere.radius;
      if (tangentDistance < 0.0 ||
          std::abs((sphere.centre - centres[static_cast<size_t>(i)]).length() - tangentDistance) >
              1.0e-6 * std::max(1.0, tangentDistance))
      {
        tangent = false;
      }
    }
    if (tangent)
      kept.push_back(sphere);
  }
  return kept;
}
} // namespace SKApolloniusAlgebra

struct SKApolloniusSiteGrid
{
  double3x3 cell{};
  double3x3 inverseCell{};
  int3 binCount{1, 1, 1};
  double3 binWidth{1.0, 1.0, 1.0};
  std::vector<double3> positions;
  std::vector<std::vector<int>> bins;

  void build(const double3x3 &unitCell, const double3x3 &unitCellInverse, const double3 &perpendicularWidths,
             const std::vector<double3> &fractionalPositions, double volume)
  {
    cell = unitCell;
    inverseCell = unitCellInverse;
    const int count = static_cast<int>(fractionalPositions.size());
    const double target = std::cbrt(volume / std::max(1.0, double(count) / 4.0));
    binCount = int3(std::max(1, static_cast<int32_t>(perpendicularWidths.x / target)),
                    std::max(1, static_cast<int32_t>(perpendicularWidths.y / target)),
                    std::max(1, static_cast<int32_t>(perpendicularWidths.z / target)));
    binWidth = double3(perpendicularWidths.x / double(binCount.x), perpendicularWidths.y / double(binCount.y),
                       perpendicularWidths.z / double(binCount.z));

    positions.assign(static_cast<size_t>(count), double3());
    bins.assign(static_cast<size_t>(binCount.x) * static_cast<size_t>(binCount.y) * static_cast<size_t>(binCount.z),
                {});
    for (int i = 0; i < count; ++i)
    {
      const double3 fractional = skFract(fractionalPositions[static_cast<size_t>(i)]);
      positions[static_cast<size_t>(i)] = cell * fractional;
      const int32_t bx = std::min(binCount.x - 1, static_cast<int32_t>(fractional.x * double(binCount.x)));
      const int32_t by = std::min(binCount.y - 1, static_cast<int32_t>(fractional.y * double(binCount.y)));
      const int32_t bz = std::min(binCount.z - 1, static_cast<int32_t>(fractional.z * double(binCount.z)));
      bins[static_cast<size_t>((bz * binCount.y + by) * binCount.x + bx)].push_back(i);
    }
  }

  template <typename Visitor>
  void forEachNear(const double3 &wrappedCentre, double searchRadius, Visitor &&visit) const
  {
    const double3 fractional = inverseCell * wrappedCentre;
    const int32_t cx = std::min(binCount.x - 1, static_cast<int32_t>(fractional.x * double(binCount.x)));
    const int32_t cy = std::min(binCount.y - 1, static_cast<int32_t>(fractional.y * double(binCount.y)));
    const int32_t cz = std::min(binCount.z - 1, static_cast<int32_t>(fractional.z * double(binCount.z)));

    const int3 span(static_cast<int32_t>(std::ceil(searchRadius / binWidth.x)) + 1,
                    static_cast<int32_t>(std::ceil(searchRadius / binWidth.y)) + 1,
                    static_cast<int32_t>(std::ceil(searchRadius / binWidth.z)) + 1);

    for (int32_t oz = -span.z; oz <= span.z; ++oz)
    {
      for (int32_t oy = -span.y; oy <= span.y; ++oy)
      {
        for (int32_t ox = -span.x; ox <= span.x; ++ox)
        {
          const auto x = skSplitCoordinate(cx + ox, binCount.x);
          const auto y = skSplitCoordinate(cy + oy, binCount.y);
          const auto z = skSplitCoordinate(cz + oz, binCount.z);
          const int3 image(x.second, y.second, z.second);
          const double3 shift = cell * double3(image);
          for (int j : bins[static_cast<size_t>((z.first * binCount.y + y.first) * binCount.x + x.first)])
            visit(j, positions[static_cast<size_t>(j)] + shift, image);
        }
      }
    }
  }

  bool intrudes(const double3 &wrappedCentre, double radius, const std::vector<double> &radii, double maximumRadius,
                double tolerance) const
  {
    const double searchRadius = std::max(0.0, radius + maximumRadius);
    const double3 fractional = inverseCell * wrappedCentre;
    const int32_t cx = std::min(binCount.x - 1, static_cast<int32_t>(fractional.x * double(binCount.x)));
    const int32_t cy = std::min(binCount.y - 1, static_cast<int32_t>(fractional.y * double(binCount.y)));
    const int32_t cz = std::min(binCount.z - 1, static_cast<int32_t>(fractional.z * double(binCount.z)));

    const int3 span(static_cast<int32_t>(std::ceil(searchRadius / binWidth.x)) + 1,
                    static_cast<int32_t>(std::ceil(searchRadius / binWidth.y)) + 1,
                    static_cast<int32_t>(std::ceil(searchRadius / binWidth.z)) + 1);
    const int32_t widest = std::max(span.x, std::max(span.y, span.z));

    for (int32_t shell = 0; shell <= widest; ++shell)
    {
      const int32_t zLimit = std::min(shell, span.z);
      for (int32_t oz = -zLimit; oz <= zLimit; ++oz)
      {
        const int32_t yLimit = std::min(shell, span.y);
        for (int32_t oy = -yLimit; oy <= yLimit; ++oy)
        {
          const int32_t xLimit = std::min(shell, span.x);
          for (int32_t ox = -xLimit; ox <= xLimit; ++ox)
          {
            if (std::max(std::abs(ox), std::max(std::abs(oy), std::abs(oz))) != shell)
              continue;

            const auto x = skSplitCoordinate(cx + ox, binCount.x);
            const auto y = skSplitCoordinate(cy + oy, binCount.y);
            const auto z = skSplitCoordinate(cz + oz, binCount.z);
            const double3 shift = cell * double3(double(x.second), double(y.second), double(z.second));
            for (int j : bins[static_cast<size_t>((z.first * binCount.y + y.first) * binCount.x + x.first)])
            {
              if ((wrappedCentre - (positions[static_cast<size_t>(j)] + shift)).length() <
                  radii[static_cast<size_t>(j)] + radius - tolerance)
                return true;
            }
          }
        }
      }
    }
    return false;
  }

  double clearance(const double3 &wrappedPoint, const std::vector<double> &radii, double upperBound,
                   double maximumRadius, int &nearestIndex, int3 &nearestImage) const
  {
    double best = upperBound;
    nearestIndex = std::numeric_limits<int>::max();
    forEachNear(wrappedPoint, upperBound + maximumRadius,
                [&](int j, const double3 &image, const int3 &latticeImage) {
                  const double value = (wrappedPoint - image).length() - radii[static_cast<size_t>(j)];
                  if (value < best)
                  {
                    best = value;
                    nearestIndex = j;
                    nearestImage = latticeImage;
                  }
                });
    return best;
  }
};

namespace SKApolloniusBuild
{
struct IncidentBranch
{
  int vertex = 0;
  int branch = 0;
  int3 offset{};
};

struct CandidateSite
{
  int index = 0;
  int3 image{};
  double3 position{};
};

struct Cube
{
  double3 originFractional{};
  int level = 0;
  int parentNearestCount = 0;
};

struct PatchEdge
{
  int edgeIndex = 0;
  int ownerLocal = 0;
  int otherLocal = 0;
};

struct PrimitivePatch
{
  int owner = 0;
  int other = 0;
  int3 relativeImage{};
  std::vector<PatchEdge> edges;
};

void storeCertifiedVertex(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                          double maximumRadius, double emptyRadiusBound, double emptinessTolerance,
                          const SKApolloniusSiteGrid &grid, const std::vector<int> &siteIndices,
                          const std::vector<int3> &siteImages, const std::vector<double3> &centres,
                          const SKApolloniusTangentSphere &sphere, SKApolloniusDiagram &diagram,
                          std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup);

void certifyAndStore(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                     double maximumRadius, double emptyRadiusBound, double emptinessTolerance,
                     bool allowNegativeRadius, const SKApolloniusSiteGrid &grid, const std::vector<int> &quadIndices,
                     const std::vector<int3> &quadImages, const std::vector<CandidateSite> &nearby,
                     SKApolloniusDiagram &diagram,
                     std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup,
                     std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &solvedQuadruples);

void sweepCell(const double3x3 &unitCell, const double3x3 &inverseCell, const double3 &perpendicularWidths,
               const std::vector<double> &radii, double maximumRadius, double emptyRadiusBound,
               double emptinessTolerance, bool allowNegativeRadius, const SKApolloniusSiteGrid &grid,
               SKApolloniusDiagram &diagram,
               std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup,
               std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &solvedQuadruples,
               std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &candidateTriples);

void mergeCotangentVertices(const double3x3 &unitCell, const double3x3 &inverseCell,
                            const double3 &perpendicularWidths, const std::vector<double> &radii,
                            const SKApolloniusSiteGrid &grid, SKApolloniusDiagram &diagram);

void pairEdges(
    const double3x3 &unitCell, const std::vector<double> &radii, const SKApolloniusSiteGrid &grid,
    const std::map<SKApolloniusSiteTuple, std::vector<IncidentBranch>> &tripleLookup, SKApolloniusRegion region,
    SKApolloniusDiagram &diagram, std::map<int, std::vector<double3>> &arcPaths);

void recoverRings(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                  double maximumRadius, double emptyRadiusBound, bool allowNegativeRadius,
                  const SKApolloniusSiteGrid &grid,
                  const std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &candidateTriples,
                  std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &carriedTriples,
                  SKApolloniusDiagram &diagram, std::unordered_map<int, double> &ringTopClearance);

void assembleFacesAndCells(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                           double maximumRadius, const SKApolloniusSiteGrid &grid, int siteCount,
                           const std::unordered_map<int, double> &ringTopClearance,
                           const std::map<int, std::vector<double3>> &arcPaths, SKApolloniusDiagram &diagram);

void verifyDiagram(const double3x3 &unitCell, const double3x3 &inverseCell, const double3 &perpendicularWidths,
                   SKApolloniusDiagram &diagram);

SKApolloniusDiagram create(const double3x3 &unitCell, const std::vector<double3> &fractionalPositions,
                           const std::vector<double> &radii, int neighbourRings, SKApolloniusRegion region)
{
  const bool allowNegativeRadius = (region == SKApolloniusRegion::EntireSpace);

  SKApolloniusDiagram diagram;
  const int siteCount = static_cast<int>(fractionalPositions.size());
  if (siteCount == 0 || static_cast<int>(radii.size()) != siteCount)
    return diagram;

  double3x3 mutableCell = unitCell;
  // A cell without volume has no inverse: its 0 / 0 went on into the bin counts, the conversion of a NaN to an
  // integer, before anything refused the cell.
  if (!(std::abs(mutableCell.determinant()) > 1.0e-12))
    throw std::invalid_argument("SKApolloniusDiagram: the unit cell has no volume");
  const double3x3 inverseCell = mutableCell.inverse();
  const double volume = std::abs(mutableCell.determinant());

  const double3 a = unitCell[0];
  const double3 b = unitCell[1];
  const double3 c = unitCell[2];
  const double3 perpendicularWidths(volume / double3::cross(b, c).length(), volume / double3::cross(c, a).length(),
                                    volume / double3::cross(a, b).length());

  double maximumRadius = 0.0;
  for (double radius : radii)
    maximumRadius = std::max(maximumRadius, radius);

  const double emptyRadiusBound = 0.5 * (a.length() + b.length() + c.length());

  SKApolloniusSiteGrid grid;
  grid.build(unitCell, inverseCell, perpendicularWidths, fractionalPositions, volume);

  std::vector<std::vector<std::pair<int, int3>>> adjacency(static_cast<size_t>(siteCount));
  try
  {
    const SKVoronoi radical(unitCell, fractionalPositions, radii);
    const std::vector<SKVoronoiCell> radicalCells = radical.computeAllCells();
    for (int i = 0; i < siteCount; ++i)
    {
      for (const SKVoronoiFace &face : radicalCells[static_cast<size_t>(i)].faces)
        adjacency[static_cast<size_t>(i)].emplace_back(face.neighborIndex, face.neighborImage);
    }

    // Whether the spheres leave any free space at all, which the radical cells say exactly. A point is outside
    // every sphere when its power to the nearest site is positive; within a cell that power is the cell's own
    // site's, |x - c|^2 - r^2, a convex function, so over the cell it is greatest at a corner. Where no corner
    // of any cell is outside its own sphere the spheres cover the crystal, and a diagram of the free space
    // then has no vertex because there is none to have, not because one was missed.
    bool anyFreeCorner = false;
    for (int i = 0; i < siteCount && !anyFreeCorner; ++i)
    {
      // (the corners of a cell are given from its site)
      for (const double3 &corner : radicalCells[static_cast<size_t>(i)].verticesCartesian)
      {
        if (corner.length_squared() >
            radii[static_cast<size_t>(i)] * radii[static_cast<size_t>(i)] * (1.0 + 1.0e-12))
        {
          anyFreeCorner = true;
          break;
        }
      }
    }
    diagram.verification.solidThroughout = !anyFreeCorner;
  }
  catch (...)
  {
  }

  int ring = 1;
  while (ring < std::max(1, neighbourRings))
  {
    auto widened = adjacency;
    for (int i = 0; i < siteCount; ++i)
    {
      for (const auto &pairJ : adjacency[static_cast<size_t>(i)])
      {
        const int j = pairJ.first;
        const int3 imageJ = pairJ.second;
        for (const auto &pairK : adjacency[static_cast<size_t>(j)])
        {
          const int k = pairK.first;
          const int3 imageK = pairK.second;
          const int3 image(imageJ.x + imageK.x, imageJ.y + imageK.y, imageJ.z + imageK.z);
          if (k == i && image.x == 0 && image.y == 0 && image.z == 0)
            continue;
          widened[static_cast<size_t>(i)].emplace_back(k, image);
        }
      }
      widened[static_cast<size_t>(i)] = skUniquedSiteImages(std::move(widened[static_cast<size_t>(i)]));
    }
    adjacency = std::move(widened);
    ++ring;
  }

  std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> vertexLookup;
  const double emptinessTolerance = 1.0e-7;

  std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> solvedQuadruples;
  auto quadrupleIsNew = [&](const std::vector<int> &indices, const std::vector<int3> &images) -> bool {
    const auto result = skCanonicalTuple(indices, images, 4);
    return solvedQuadruples.insert(result.first).second;
  };

  for (int i = 0; i < siteCount; ++i)
  {
    const auto &neighbours = adjacency[static_cast<size_t>(i)];
    const int count = static_cast<int>(neighbours.size());
    const double3 centreI = grid.positions[static_cast<size_t>(i)];

    if (count < 3)
      continue;
    for (int p = 0; p < count; ++p)
    {
      for (int q = p + 1; q < count; ++q)
      {
        for (int r = q + 1; r < count; ++r)
        {
          const std::vector<int> siteIndices = {i, neighbours[static_cast<size_t>(p)].first,
                                                neighbours[static_cast<size_t>(q)].first,
                                                neighbours[static_cast<size_t>(r)].first};
          const std::vector<int3> siteImages = {int3(), neighbours[static_cast<size_t>(p)].second,
                                                neighbours[static_cast<size_t>(q)].second,
                                                neighbours[static_cast<size_t>(r)].second};

          if (!quadrupleIsNew(siteIndices, siteImages))
            continue;

          std::vector<double3> centres(4);
          std::vector<double> tangentRadii(4, 0.0);
          centres[0] = centreI;
          tangentRadii[0] = radii[static_cast<size_t>(i)];
          for (int s = 1; s < 4; ++s)
          {
            centres[static_cast<size_t>(s)] =
                grid.positions[static_cast<size_t>(siteIndices[static_cast<size_t>(s)])] +
                unitCell * double3(siteImages[static_cast<size_t>(s)]);
            tangentRadii[static_cast<size_t>(s)] = radii[static_cast<size_t>(siteIndices[static_cast<size_t>(s)])];
          }

          for (const SKApolloniusTangentSphere &sphere :
               SKApolloniusAlgebra::tangentSpheresOf(centres, tangentRadii, allowNegativeRadius))
          {
            storeCertifiedVertex(unitCell, inverseCell, radii, maximumRadius, emptyRadiusBound, emptinessTolerance,
                                 grid, siteIndices, siteImages, centres, sphere, diagram, vertexLookup);
          }
        }
      }
    }
  }

  // A curve with more than three sites on it is named by three of them, the first three once its sites are
  // sorted. Sorting by site and then by image is unmoved by a lattice translation, so both ends of an arc, which
  // see the same sites in frames a translation apart, pick the same three. `carriedTriples` has every triple of
  // a curve's sites, for the search below for curves that carry no vertex, to which any of them would otherwise
  // look like a curve of its own.
  std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> carriedTriples;
  auto buildTripleLookup = [&]() -> std::map<SKApolloniusSiteTuple, std::vector<IncidentBranch>> {
    std::map<SKApolloniusSiteTuple, std::vector<IncidentBranch>> lookup;
    for (size_t v = 0; v < diagram.vertices.size(); ++v)
    {
      const SKApolloniusVertex &vertex = diagram.vertices[v];
      for (size_t b = 0; b < vertex.branches.size(); ++b)
      {
        std::vector<std::pair<int, int3>> curveSites;
        for (int position : vertex.branches[b].sites)
        {
          curveSites.emplace_back(vertex.siteIndices[static_cast<size_t>(position)],
                                  vertex.siteImages[static_cast<size_t>(position)]);
        }
        std::sort(curveSites.begin(), curveSites.end(), skSiteImageLess);

        auto keyOf = [&](size_t first, size_t second, size_t third) -> std::pair<SKApolloniusSiteTuple, int3> {
          const std::vector<int> indices = {curveSites[first].first, curveSites[second].first,
                                            curveSites[third].first};
          const std::vector<int3> images = {curveSites[first].second, curveSites[second].second,
                                            curveSites[third].second};
          return skCanonicalTuple(indices, images, 3);
        };

        for (size_t first = 0; first < curveSites.size(); ++first)
        {
          for (size_t second = first + 1; second < curveSites.size(); ++second)
          {
            for (size_t third = second + 1; third < curveSites.size(); ++third)
              carriedTriples.insert(keyOf(first, second, third).first);
          }
        }

        const auto result = keyOf(0, 1, 2);
        lookup[result.first].push_back(
            IncidentBranch{static_cast<int>(v), static_cast<int>(b), result.second});
      }
    }
    return lookup;
  };

  std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> candidateTriples;
  sweepCell(unitCell, inverseCell, perpendicularWidths, radii, maximumRadius, emptyRadiusBound, emptinessTolerance,
            allowNegativeRadius, grid, diagram, vertexLookup, solvedQuadruples, candidateTriples);

  mergeCotangentVertices(unitCell, inverseCell, perpendicularWidths, radii, grid, diagram);

  const auto tripleLookup = buildTripleLookup();

  // Each arc's samples in order, in its own frame, for what the faces below need to know about where it runs.
  std::map<int, std::vector<double3>> arcPaths;
  pairEdges(unitCell, radii, grid, tripleLookup, region, diagram, arcPaths);

  std::unordered_map<int, double> ringTopClearance;
  recoverRings(unitCell, inverseCell, radii, maximumRadius, emptyRadiusBound, allowNegativeRadius, grid,
               candidateTriples, carriedTriples, diagram, ringTopClearance);

  assembleFacesAndCells(unitCell, inverseCell, radii, maximumRadius, grid, siteCount, ringTopClearance, arcPaths,
                        diagram);

  verifyDiagram(unitCell, inverseCell, perpendicularWidths, diagram);

  return diagram;
}

void storeCertifiedVertex(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                          double maximumRadius, double emptyRadiusBound, double emptinessTolerance,
                          const SKApolloniusSiteGrid &grid, const std::vector<int> &siteIndices,
                          const std::vector<int3> &siteImages, const std::vector<double3> &centres,
                          const SKApolloniusTangentSphere &sphere, SKApolloniusDiagram &diagram,
                          std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup)
{
  if (sphere.radius > emptyRadiusBound)
    return;

  const double3 wrappedCentre = unitCell * skFract(inverseCell * sphere.centre);
  const double3 latticeShift = wrappedCentre - sphere.centre;
  if (grid.intrudes(wrappedCentre, sphere.radius, radii, maximumRadius, emptinessTolerance))
    return;

  const double3 shiftFractional = inverseCell * latticeShift;
  const int3 shift(static_cast<int>(std::llround(shiftFractional.x)), static_cast<int>(std::llround(shiftFractional.y)),
                   static_cast<int>(std::llround(shiftFractional.z)));
  std::vector<int3> shiftedImages(4);
  for (int s = 0; s < 4; ++s)
  {
    shiftedImages[static_cast<size_t>(s)] =
        int3(siteImages[static_cast<size_t>(s)].x + shift.x, siteImages[static_cast<size_t>(s)].y + shift.y,
             siteImages[static_cast<size_t>(s)].z + shift.z);
  }

  std::array<int, 4> permutation = {0, 0, 0, 0};
  SKApolloniusSiteTuple key = skCanonicalTuple(siteIndices, shiftedImages, 4, &permutation).first;
  std::vector<double3> shiftedCentres(4);
  for (int s = 0; s < 4; ++s)
    shiftedCentres[static_cast<size_t>(s)] = centres[static_cast<size_t>(s)] + latticeShift;
  key.orientation = skTangencyOrientation(wrappedCentre, shiftedCentres, permutation);
  if (vertexLookup.find(key) != vertexLookup.end())
    return;

  vertexLookup[key] = static_cast<int>(diagram.vertices.size());
  diagram.vertices.emplace_back(wrappedCentre, sphere.radius, siteIndices, shiftedImages,
                                std::vector<SKApolloniusBranch>{});
}

void certifyAndStore(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                     double maximumRadius, double emptyRadiusBound, double emptinessTolerance,
                     bool allowNegativeRadius, const SKApolloniusSiteGrid &grid, const std::vector<int> &quadIndices,
                     const std::vector<int3> &quadImages, const std::vector<CandidateSite> &nearby,
                     SKApolloniusDiagram &diagram,
                     std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup,
                     std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &solvedQuadruples)
{
  const auto result = skCanonicalTuple(quadIndices, quadImages, 4);
  if (!solvedQuadruples.insert(result.first).second)
    return;

  std::vector<double3> quadCentres(4);
  std::vector<double> quadRadii(4, 0.0);
  for (int s = 0; s < 4; ++s)
  {
    quadCentres[static_cast<size_t>(s)] =
        grid.positions[static_cast<size_t>(quadIndices[static_cast<size_t>(s)])] +
        unitCell * double3(quadImages[static_cast<size_t>(s)]);
    quadRadii[static_cast<size_t>(s)] = radii[static_cast<size_t>(quadIndices[static_cast<size_t>(s)])];
  }

  for (const SKApolloniusTangentSphere &sphere :
       SKApolloniusAlgebra::tangentSpheresOf(quadCentres, quadRadii, allowNegativeRadius))
  {
    if (sphere.radius > emptyRadiusBound)
      continue;

    bool spoiled = false;
    for (size_t s = 0; s < nearby.size() && !spoiled; ++s)
    {
      spoiled = (sphere.centre - nearby[s].position).length() <
                radii[static_cast<size_t>(nearby[s].index)] + sphere.radius - emptinessTolerance;
    }
    if (spoiled)
      continue;

    storeCertifiedVertex(unitCell, inverseCell, radii, maximumRadius, emptyRadiusBound, emptinessTolerance, grid,
                         quadIndices, quadImages, quadCentres, sphere, diagram, vertexLookup);
  }
}

void sweepCell(const double3x3 &unitCell, const double3x3 &inverseCell, const double3 &perpendicularWidths,
               const std::vector<double> &radii, double maximumRadius, double emptyRadiusBound,
               double emptinessTolerance, bool allowNegativeRadius, const SKApolloniusSiteGrid &grid,
               SKApolloniusDiagram &diagram,
               std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> &vertexLookup,
               std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &solvedQuadruples,
               std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &candidateTriples)
{
  auto circumradius = [&](const double3 &sizeFractional) -> double {
    double largest = 0.0;
    for (double sx : {-0.5, 0.5})
    {
      for (double sy : {-0.5, 0.5})
      {
        for (double sz : {-0.5, 0.5})
        {
          largest = std::max(largest, (unitCell * double3(sx * sizeFractional.x, sy * sizeFractional.y,
                                                          sz * sizeFractional.z))
                                          .length());
        }
      }
    }
    return largest;
  };

  auto gatherFromGrid = [&](const double3 &centre, double radius, std::vector<CandidateSite> &out) {
    out.clear();
    double searchRadius = maximumRadius + 4.0 * radius + 1.0;
    double smallest = 0.0;
    bool found = false;
    // (one attempt more than the doublings: a site first found on the last doubling still has the nearest
    // looked for again at the radius that follows from it, which used to be skipped)
    for (int attempt = 0; attempt < 9; ++attempt)
    {
      found = false;
      smallest = std::numeric_limits<double>::max();
      grid.forEachNear(centre, searchRadius, [&](int j, const double3 &image, const int3 &) {
        found = true;
        smallest = std::min(smallest, (centre - image).length() - radii[static_cast<size_t>(j)]);
      });
      if (found && searchRadius >= smallest + 4.0 * radius + maximumRadius)
        break;
      if (!found && attempt >= 7)
        break;
      searchRadius = found ? (smallest + 4.0 * radius + maximumRadius + 1.0e-6) : (2.0 * searchRadius);
    }
    if (!found)
      return;

    const double threshold = smallest + 4.0 * radius;
    grid.forEachNear(centre, searchRadius, [&](int j, const double3 &image, const int3 &imageOffset) {
      if ((centre - image).length() - radii[static_cast<size_t>(j)] <= threshold)
        out.push_back(CandidateSite{j, imageOffset, image});
    });
  };

  const double smallestBoxCircumradius = 1.0e-3;
  const double initialBoxEdge = 3.0;
  const int3 initialDivisions(std::max(1, static_cast<int>(std::llround(perpendicularWidths.x / initialBoxEdge))),
                              std::max(1, static_cast<int>(std::llround(perpendicularWidths.y / initialBoxEdge))),
                              std::max(1, static_cast<int>(std::llround(perpendicularWidths.z / initialBoxEdge))));
  const double3 initialSize(1.0 / double(initialDivisions.x), 1.0 / double(initialDivisions.y),
                            1.0 / double(initialDivisions.z));

  std::vector<Cube> stack;
  std::vector<std::vector<CandidateSite>> levelReachable(1);
  std::vector<double3> levelSize = {initialSize};
  std::vector<double> levelRadius = {circumradius(initialSize)};

  auto reachLevel = [&](int level) {
    while (static_cast<int>(levelSize.size()) <= level)
    {
      levelSize.push_back(0.5 * levelSize.back());
      levelRadius.push_back(0.5 * levelRadius.back());
    }
    if (static_cast<int>(levelReachable.size()) <= level)
      levelReachable.resize(static_cast<size_t>(level) + 1);
  };

  for (int32_t ix = 0; ix < initialDivisions.x; ++ix)
  {
    for (int32_t iy = 0; iy < initialDivisions.y; ++iy)
    {
      for (int32_t iz = 0; iz < initialDivisions.z; ++iz)
      {
        stack.push_back(Cube{double3(double(ix) * initialSize.x, double(iy) * initialSize.y, double(iz) * initialSize.z),
                             0, std::numeric_limits<int>::max()});
      }
    }
  }

  std::vector<double> clearances;
  std::vector<std::pair<int, int3>> nearestSites;
  std::unordered_set<std::vector<int64_t>, Int64VectorHash> finishedSets;

  while (!stack.empty())
  {
    const Cube cube = stack.back();
    stack.pop_back();

    reachLevel(cube.level + 1);

    const double3 centre = unitCell * (cube.originFractional + 0.5 * levelSize[static_cast<size_t>(cube.level)]);
    const double radius = levelRadius[static_cast<size_t>(cube.level)];

    if (cube.level == 0)
      gatherFromGrid(centre, radius, levelReachable[0]);
    const std::vector<CandidateSite> &reachable = levelReachable[static_cast<size_t>(cube.level)];

    clearances.assign(reachable.size(), 0.0);
    double smallest = std::numeric_limits<double>::max();
    for (size_t s = 0; s < reachable.size(); ++s)
    {
      clearances[s] = (centre - reachable[s].position).length() - radii[static_cast<size_t>(reachable[s].index)];
      smallest = std::min(smallest, clearances[s]);
    }
    if (reachable.empty())
      continue;

    if (!allowNegativeRadius && smallest + radius < 0.0)
      continue;

    nearestSites.clear();
    for (size_t s = 0; s < reachable.size(); ++s)
    {
      if (clearances[s] < smallest + 2.0 * radius)
        nearestSites.emplace_back(reachable[s].index, reachable[s].image);
    }

    const int fewSites = 8;
    const int affordableSites = 16;
    const bool splittingIsHelping = static_cast<int>(nearestSites.size()) < cube.parentNearestCount;
    if (static_cast<int>(nearestSites.size()) <= fewSites || radius < smallestBoxCircumradius || !splittingIsHelping)
    {
      if (static_cast<int>(nearestSites.size()) > fewSites)
        ++diagram.verification.degenerateSweepBoxes;

      if (nearestSites.size() >= 3)
      {
        std::sort(nearestSites.begin(), nearestSites.end(), skSiteImageLess);
        const int3 base = nearestSites[0].second;
        std::vector<int64_t> finishedKey;
        finishedKey.reserve(nearestSites.size() * 4);
        for (const auto &pair : nearestSites)
        {
          finishedKey.push_back(static_cast<int64_t>(pair.first));
          finishedKey.push_back(static_cast<int64_t>(pair.second.x - base.x));
          finishedKey.push_back(static_cast<int64_t>(pair.second.y - base.y));
          finishedKey.push_back(static_cast<int64_t>(pair.second.z - base.z));
        }
        if (!finishedSets.insert(finishedKey).second)
          continue;

        const auto sites = nearestSites;
        for (size_t i = 0; i < sites.size(); ++i)
        {
          for (size_t j = i + 1; j < sites.size(); ++j)
          {
            for (size_t k = j + 1; k < sites.size(); ++k)
            {
              const std::vector<int> tripleIndices = {sites[i].first, sites[j].first, sites[k].first};
              const std::vector<int3> tripleImages = {sites[i].second, sites[j].second, sites[k].second};
              candidateTriples.insert(skCanonicalTuple(tripleIndices, tripleImages, 3).first);

              if (static_cast<int>(sites.size()) <= affordableSites)
              {
                for (size_t l = k + 1; l < sites.size(); ++l)
                {
                  certifyAndStore(unitCell, inverseCell, radii, maximumRadius, emptyRadiusBound, emptinessTolerance,
                                  allowNegativeRadius, grid,
                                  {sites[i].first, sites[j].first, sites[k].first, sites[l].first},
                                  {sites[i].second, sites[j].second, sites[k].second, sites[l].second}, reachable,
                                  diagram, vertexLookup, solvedQuadruples);
                }
              }
            }
          }
        }
      }
      continue;
    }

    std::vector<CandidateSite> childReachable;
    for (size_t s = 0; s < reachable.size(); ++s)
    {
      if (clearances[s] <= smallest + 4.0 * radius)
        childReachable.push_back(reachable[s]);
    }
    levelReachable[static_cast<size_t>(cube.level + 1)] = childReachable;

    const double3 half = levelSize[static_cast<size_t>(cube.level + 1)];
    for (int ix = 0; ix < 2; ++ix)
    {
      for (int iy = 0; iy < 2; ++iy)
      {
        for (int iz = 0; iz < 2; ++iz)
        {
          stack.push_back(Cube{cube.originFractional + double3(double(ix) * half.x, double(iy) * half.y, double(iz) * half.z),
                               cube.level + 1, static_cast<int>(nearestSites.size())});
        }
      }
    }
  }
}

void mergeCotangentVertices(const double3x3 &unitCell, const double3x3 &inverseCell,
                            const double3 &perpendicularWidths, const std::vector<double> &radii,
                            const SKApolloniusSiteGrid &grid, SKApolloniusDiagram &diagram)
{
  const double coincidenceTolerance = 1.0e-6;
  const int rawCount = static_cast<int>(diagram.vertices.size());
  std::vector<int> parent(static_cast<size_t>(rawCount), 0);
  for (int v = 0; v < rawCount; ++v)
    parent[static_cast<size_t>(v)] = v;

  std::vector<double3> rawPositions;
  rawPositions.reserve(static_cast<size_t>(rawCount));
  for (const SKApolloniusVertex &vertex : diagram.vertices)
    rawPositions.push_back(vertex.position);

  const std::vector<int> groupOf =
      skCoincidentGroups(unitCell, inverseCell, perpendicularWidths, rawPositions, coincidenceTolerance);
  for (int v = 0; v < rawCount; ++v)
  {
    const int left = skFindParent(parent, v);
    const int right = skFindParent(parent, groupOf[static_cast<size_t>(v)]);
    if (left != right)
      parent[static_cast<size_t>(left)] = right;
  }

  std::map<int, std::vector<int>> groups;
  for (int v = 0; v < rawCount; ++v)
    groups[skFindParent(parent, v)].push_back(v);

  std::vector<SKApolloniusVertex> merged;
  merged.reserve(groups.size());
  for (const auto &entry : groups)
  {
    const std::vector<int> &members = entry.second;
    const SKApolloniusVertex &leader = diagram.vertices[static_cast<size_t>(members[0])];
    std::vector<std::pair<int, int3>> cotangent;
    for (int member : members)
    {
      const SKApolloniusVertex &copy = diagram.vertices[static_cast<size_t>(member)];
      const double3 delta = inverseCell * (leader.position - copy.position);
      const int3 shift(static_cast<int>(std::llround(delta.x)), static_cast<int>(std::llround(delta.y)),
                       static_cast<int>(std::llround(delta.z)));
      for (size_t s = 0; s < copy.siteIndices.size(); ++s)
      {
        cotangent.emplace_back(copy.siteIndices[s],
                               int3(copy.siteImages[s].x + shift.x, copy.siteImages[s].y + shift.y,
                                    copy.siteImages[s].z + shift.z));
      }
    }
    cotangent = skUniquedSiteImages(std::move(cotangent));

    SKApolloniusVertex vertex(leader.position, leader.radius, {}, {}, {});
    std::vector<double3> siteCentres;
    std::vector<double> siteRadii;
    for (const auto &pair : cotangent)
    {
      vertex.siteIndices.push_back(pair.first);
      vertex.siteImages.push_back(pair.second);
      siteCentres.push_back(grid.positions[static_cast<size_t>(pair.first)] + unitCell * double3(pair.second));
      siteRadii.push_back(radii[static_cast<size_t>(pair.first)]);
    }
    vertex.branches =
        skVertexBranches(vertex.position, siteCentres, siteRadii, diagram.verification.ambiguousBranches);
    if (vertex.siteIndices.size() > 4)
      ++diagram.verification.degenerateVertices;
    merged.push_back(std::move(vertex));
  }
  diagram.vertices = std::move(merged);
}

void pairEdges(const double3x3 &unitCell, const std::vector<double> &radii, const SKApolloniusSiteGrid &grid,
               const std::map<SKApolloniusSiteTuple, std::vector<IncidentBranch>> &tripleLookup,
               SKApolloniusRegion region, SKApolloniusDiagram &diagram,
               std::map<int, std::vector<double3>> &arcPaths)
{
  enum class Shape
  {
    Line,
    Ellipse,
    Branch
  };

  struct OrderedVertex
  {
    int vertex = 0;
    int branch = 0;
    int3 offset{};
    double along = 0.0;
    bool forward = false;
  };

  for (const auto &entry : tripleLookup)
  {
    const SKApolloniusSiteTuple &key = entry.first;
    const std::vector<IncidentBranch> &incident = entry.second;
    if (incident.size() < 2)
    {
      // A triple with a single vertex is an arc clipped by the boundary of the free region. That is the free
      // region's excuse and no other's. Over all of space the vertices of negative clearance are in the diagram,
      // nothing is clipped, and an arc with one end is an arc whose other end was not found.
      if (region == SKApolloniusRegion::EntireSpace)
      {
        ++diagram.verification.unpairedTriples;
        continue;
      }
      ++diagram.verification.truncatedTriples;
      if (!incident.empty())
      {
        diagram.verification.truncatedSheets += static_cast<int>(
            diagram.vertices[static_cast<size_t>(incident.front().vertex)]
                .branches[static_cast<size_t>(incident.front().branch)]
                .sites.size());
      }
      continue;
    }

    std::array<int, 3> baseIndices = {0, 0, 0};
    std::array<int3, 3> baseImages{};
    std::array<double3, 3> baseCentres{};
    std::array<double, 3> tangentRadii = {0.0, 0.0, 0.0};
    for (int s = 0; s < 3; ++s)
    {
      baseIndices[static_cast<size_t>(s)] = static_cast<int>(key.data[static_cast<size_t>(4 * s + 0)]);
      baseImages[static_cast<size_t>(s)] =
          int3(static_cast<int>(key.data[static_cast<size_t>(4 * s + 1)]),
               static_cast<int>(key.data[static_cast<size_t>(4 * s + 2)]),
               static_cast<int>(key.data[static_cast<size_t>(4 * s + 3)]));
      baseCentres[static_cast<size_t>(s)] =
          grid.positions[static_cast<size_t>(baseIndices[static_cast<size_t>(s)])] +
          unitCell * double3(baseImages[static_cast<size_t>(s)]);
      tangentRadii[static_cast<size_t>(s)] = radii[static_cast<size_t>(baseIndices[static_cast<size_t>(s)])];
    }

    std::array<double3, 2> difference{};
    std::array<double, 2> radiusDifference = {0.0, 0.0};
    std::array<double, 2> constants = {0.0, 0.0};
    for (int i = 0; i < 2; ++i)
    {
      difference[static_cast<size_t>(i)] =
          2.0 * (baseCentres[static_cast<size_t>(i + 1)] - baseCentres[0]);
      radiusDifference[static_cast<size_t>(i)] =
          2.0 * (tangentRadii[static_cast<size_t>(i + 1)] - tangentRadii[0]);
      constants[static_cast<size_t>(i)] =
          double3::dot(baseCentres[static_cast<size_t>(i + 1)], baseCentres[static_cast<size_t>(i + 1)]) -
          double3::dot(baseCentres[0], baseCentres[0]) -
          tangentRadii[static_cast<size_t>(i + 1)] * tangentRadii[static_cast<size_t>(i + 1)] +
          tangentRadii[0] * tangentRadii[0];
    }
    if (std::abs(radiusDifference[1]) > std::abs(radiusDifference[0]))
    {
      std::swap(difference[0], difference[1]);
      std::swap(radiusDifference[0], radiusDifference[1]);
      std::swap(constants[0], constants[1]);
    }

    Shape shape = Shape::Line;
    double3 lineDirection{};
    double3 planeOrigin{};
    double3 firstAxis{};
    double3 secondAxis{};
    double centreOffset = 0.0;
    double firstSemiAxis = 0.0;
    double secondSemiAxis = 0.0;
    double rate = 0.0;
    double originClearance = 0.0;
    double reach = 0.0;
    double flattening = 0.0;
    double extent = 0.0;
    double heightSquared = 0.0;
    bool nearlyParabolic = false; // the conic's centre is too far off to measure from; see below

    const double radiusScale =
        std::max(std::max(tangentRadii[0], tangentRadii[1]), std::max(tangentRadii[2], 1.0));
    if (std::abs(radiusDifference[0]) < 1.0e-14 * radiusScale)
    {
      lineDirection = double3::cross(difference[0], difference[1]);
      const double straightness = difference[0].length() * difference[1].length();
      if (lineDirection.length() < 1.0e-12 * straightness)
      {
        ++diagram.verification.unpairedTriples;
        continue;
      }
      lineDirection = lineDirection / lineDirection.length();
    }
    else
    {
      double3 planeNormal = radiusDifference[0] * difference[1] - radiusDifference[1] * difference[0];
      const double planeScale = std::abs(radiusDifference[0]) * difference[1].length() +
                                std::abs(radiusDifference[1]) * difference[0].length();
      if (planeNormal.length() < 1.0e-12 * planeScale)
      {
        ++diagram.verification.unpairedTriples;
        continue;
      }
      const double planeConstant =
          (radiusDifference[0] * constants[1] - radiusDifference[1] * constants[0]) / planeNormal.length();
      planeNormal = planeNormal / planeNormal.length();

      planeOrigin = baseCentres[0] + (planeConstant - double3::dot(planeNormal, baseCentres[0])) * planeNormal;
      const double3 fromSite = planeOrigin - baseCentres[0];

      const double3 gradient =
          -(difference[0] - double3::dot(difference[0], planeNormal) * planeNormal) / radiusDifference[0];
      rate = gradient.length();
      if (rate > 0.0)
        firstAxis = gradient / rate;
      else
        firstAxis = double3::cross(planeNormal, (std::abs(planeNormal.x) < 0.9) ? double3(1.0, 0.0, 0.0)
                                                                                : double3(0.0, 1.0, 0.0));
      firstAxis = firstAxis / firstAxis.length();
      secondAxis = double3::cross(planeNormal, firstAxis);

      originClearance = (constants[0] - double3::dot(difference[0], planeOrigin)) / radiusDifference[0];
      reach = tangentRadii[0] + originClearance;
      heightSquared = double3::dot(fromSite, fromSite);
      flattening = 1.0 - rate * rate;

      // Both closed forms below measure along the first axis from the centre of the conic, which stands at
      // h g / (1 - g^2) for h the reach. As g comes to one that runs off to infinity, on the ellipse's side
      // as on the hyperbola's, and a coordinate of a few Angstrom taken as the difference of two numbers
      // that large has no digits left. The stretch is told by what goes wrong in it: the centre being further
      // off than ten thousand times as far as any vertex on the curve is from the plane's origin. Past it every
      // vertex is on the one part of the conic that passes near the origin; that part is a graph over the second
      // axis, which orders it, and it is placed from the tangency to site 0 directly, with no centre in it.
      double span = radiusScale;
      for (const IncidentBranch &branchEntry : incident)
      {
        const double3 position =
            diagram.vertices[static_cast<size_t>(branchEntry.vertex)].position - unitCell * double3(branchEntry.offset);
        span = std::max(span, (position - planeOrigin).length());
      }
      const double centreTooFarOff = 1.0e4;
      nearlyParabolic = std::abs(reach * rate) >= centreTooFarOff * span * std::abs(flattening);

      if (nearlyParabolic)
      {
        shape = Shape::Branch;
      }
      else if (rate < 1.0)
      {
        shape = Shape::Ellipse;
        centreOffset = reach * rate / flattening;
        extent = reach * reach / flattening - heightSquared;
        if (extent <= 0.0)
        {
          ++diagram.verification.unpairedTriples;
          continue;
        }
        secondSemiAxis = std::sqrt(extent);
        firstSemiAxis = std::sqrt(extent / flattening);
      }
      else
      {
        shape = Shape::Branch;
        // The same constants as the ellipse's, and used the same way to place a point on the curve.
        centreOffset = reach * rate / flattening;
        extent = reach * reach / flattening - heightSquared;
      }
    }

    std::vector<OrderedVertex> ordered;
    ordered.reserve(incident.size());
    for (const IncidentBranch &branchEntry : incident)
    {
      const SKApolloniusVertex &incidentVertex = diagram.vertices[static_cast<size_t>(branchEntry.vertex)];
      const double3 position = incidentVertex.position - unitCell * double3(branchEntry.offset);
      const double3 outgoing = incidentVertex.branches[static_cast<size_t>(branchEntry.branch)].direction;

      double along = 0.0;
      bool forward = false;
      if (shape == Shape::Line)
      {
        along = double3::dot(position, lineDirection);
        forward = double3::dot(outgoing, lineDirection) > 0.0;
      }
      else
      {
        const double first = double3::dot(position - planeOrigin, firstAxis) - centreOffset;
        const double second = double3::dot(position - planeOrigin, secondAxis);
        const double firstStep = double3::dot(outgoing, firstAxis);
        const double secondStep = double3::dot(outgoing, secondAxis);
        if (shape == Shape::Ellipse)
        {
          along = std::atan2(second / secondSemiAxis, first / firstSemiAxis);
          forward = secondSemiAxis * secondSemiAxis * first * secondStep -
                        firstSemiAxis * firstSemiAxis * second * firstStep >
                    0.0;
        }
        else
        {
          along = second;
          forward = secondStep > 0.0;
        }
      }
      ordered.push_back(OrderedVertex{branchEntry.vertex, branchEntry.branch, branchEntry.offset, along, forward});
    }
    if (ordered.size() < 2)
    {
      ++diagram.verification.unpairedTriples;
      continue;
    }
    // A curve that runs straight through a vertex of more than four sites has that vertex on it twice, at one
    // and the same place: once for the half that arrives and once for the half that leaves. The half that
    // arrives is the one whose edge leaves the vertex against the ordering, and it comes first.
    std::sort(ordered.begin(), ordered.end(), [](const OrderedVertex &lhs, const OrderedVertex &rhs) {
      if (lhs.along != rhs.along)
        return lhs.along < rhs.along;
      return !lhs.forward && rhs.forward;
    });

    double3 lineBase{};
    double branchSign = 1.0;
    const OrderedVertex &reference = ordered[0];
    const double3 referencePosition =
        diagram.vertices[static_cast<size_t>(reference.vertex)].position - unitCell * double3(reference.offset);
    if (shape == Shape::Line)
      lineBase = referencePosition - reference.along * lineDirection;
    else if (shape == Shape::Branch && !nearlyParabolic)
    {
      const double first = double3::dot(referencePosition - planeOrigin, firstAxis) - centreOffset;
      branchSign = (first < 0.0) ? -1.0 : 1.0;
    }

    auto curvePoint = [&](double alongParam) -> std::optional<std::pair<double3, double>> {
      if (shape == Shape::Line)
      {
        const double3 position = lineBase + alongParam * lineDirection;
        return std::make_pair(position, (position - baseCentres[0]).length() - tangentRadii[0]);
      }

      double first = 0.0;
      double second = 0.0;
      if (shape == Shape::Ellipse)
      {
        first = firstSemiAxis * std::cos(alongParam);
        second = secondSemiAxis * std::sin(alongParam);
      }
      else
      {
        second = alongParam;
        if (!nearlyParabolic)
        {
          const double squared = (extent - second * second) / flattening;
          if (squared < 0.0)
            return std::nullopt;
          first = branchSign * std::sqrt(squared);
        }
        else
        {
          // With no centre to measure from, straight from the tangency to site 0: u^2 + v^2 + |c_0 - o|^2 =
          // (h + g u)^2 for h the reach, which is (1 - g^2) u^2 - 2 h g u + w = 0 with w = v^2 + |c_0 - o|^2
          // - h^2. Of its two roots the one wanted is the one that stays where it is as g goes to one, where
          // the other goes to infinity; it is taken as w over the larger of the two sums the formula offers,
          // which loses nothing however small 1 - g^2 is and is the parabola's own 2 h u = w when it is zero.
          const double remainder = second * second + heightSquared - reach * reach;
          const double discriminant = reach * reach * rate * rate - flattening * remainder;
          if (discriminant < 0.0)
            return std::nullopt;
          const double denominator = reach * rate + std::copysign(std::sqrt(discriminant), reach);
          if (std::abs(denominator) < 1.0e-12)
            return std::nullopt;
          first = remainder / denominator;
        }
      }

      const double alongFirstAxis = centreOffset + first;
      return std::make_pair(planeOrigin + alongFirstAxis * firstAxis + second * secondAxis,
                            originClearance + rate * alongFirstAxis);
    };

    std::array<double, 3> turningPoints = {0.0, 0.0, 0.0};
    int turningCount = 0;
    if (shape == Shape::Line)
    {
      turningPoints[static_cast<size_t>(turningCount++)] = double3::dot(baseCentres[0] - lineBase, lineDirection);
    }
    else if (shape == Shape::Ellipse)
    {
      if (rate > 0.0)
      {
        turningPoints[static_cast<size_t>(turningCount++)] = -kPi;
        turningPoints[static_cast<size_t>(turningCount++)] = kPi;
        turningPoints[static_cast<size_t>(turningCount++)] = 3.0 * kPi;
      }
    }
    else
    {
      turningPoints[static_cast<size_t>(turningCount++)] = 0.0;
    }

    std::vector<char> paired(ordered.size(), 0);
    for (size_t p = 0; p < ordered.size(); ++p)
    {
      const size_t q = (p + 1) % ordered.size();
      if (q == p)
        continue;

      if (!ordered[p].forward)
        continue;
      if (ordered[q].forward)
        continue;

      const int fromVertex = ordered[p].vertex;
      const int toVertex = ordered[q].vertex;
      const int3 fromOffset = ordered[p].offset;
      const int3 toOffset = ordered[q].offset;

      // The pair that closes the ordering, from its last vertex round to its first.
      const bool wraps = q < p;

      // An open curve has no such arc: it is ordered one way only, and its clearance grows without bound
      // towards both of its ends, so an edge that runs outwards from an extreme vertex has to end at a vertex
      // further out, of positive clearance, that was not found.
      if (wraps && shape != Shape::Ellipse)
      {
        ++diagram.verification.unpairedTriples;
        continue;
      }

      // The two halves of a trisector that runs through a vertex are consecutive in this ordering, and
      // the arc between them is the point itself rather than an edge. Not so round the closing pair of an
      // ellipse: with that vertex the only one on it, the arc from the half that leaves round to the half
      // that arrives is the whole of the curve, and an edge.
      if (!wraps && fromVertex == toVertex && fromOffset.x == toOffset.x && fromOffset.y == toOffset.y &&
          fromOffset.z == toOffset.z)
        continue;

      paired[p] = 1;
      paired[q] = 1;

      const int3 toImage(fromOffset.x - toOffset.x, fromOffset.y - toOffset.y, fromOffset.z - toOffset.z);

      std::array<int3, 3> images{};
      std::array<double3, 3> centres{};
      for (int s = 0; s < 3; ++s)
      {
        images[static_cast<size_t>(s)] =
            int3(baseImages[static_cast<size_t>(s)].x + fromOffset.x,
                 baseImages[static_cast<size_t>(s)].y + fromOffset.y,
                 baseImages[static_cast<size_t>(s)].z + fromOffset.z);
        centres[static_cast<size_t>(s)] =
            grid.positions[static_cast<size_t>(baseIndices[static_cast<size_t>(s)])] +
            unitCell * double3(images[static_cast<size_t>(s)]);
      }

      const double3 from = diagram.vertices[static_cast<size_t>(fromVertex)].position;
      const double3 to = diagram.vertices[static_cast<size_t>(toVertex)].position + unitCell * double3(toImage);

      const int sampleCount = 16;
      std::vector<double3> curve(static_cast<size_t>(sampleCount + 1 + 3));
      std::vector<double> clearance(static_cast<size_t>(sampleCount + 1 + 3), 0.0);

      const double alongFrom = ordered[p].along;
      double alongTo = ordered[q].along;
      const bool spanned = true;
      if (wraps)
        alongTo += 2.0 * kPi;

      const double3 toArcFrame = unitCell * double3(fromOffset);

      curve[0] = from;
      clearance[0] = diagram.vertices[static_cast<size_t>(fromVertex)].radius;
      curve[static_cast<size_t>(sampleCount)] = to;
      clearance[static_cast<size_t>(sampleCount)] = diagram.vertices[static_cast<size_t>(toVertex)].radius;

      double length = 0.0;
      bool sampled = spanned;
      for (int s = 1; s <= sampleCount; ++s)
      {
        const double parameter = double(s) / double(sampleCount);
        std::optional<std::pair<double3, double>> point;
        if (spanned)
          point = curvePoint(alongFrom + parameter * (alongTo - alongFrom));
        if (point && s < sampleCount)
        {
          curve[static_cast<size_t>(s)] = point->first + toArcFrame;
          clearance[static_cast<size_t>(s)] = point->second;
        }
        else if (s < sampleCount)
        {
          curve[static_cast<size_t>(s)] = from + parameter * (to - from);
          clearance[static_cast<size_t>(s)] = std::numeric_limits<double>::max();
          sampled = false;
        }
        length += (curve[static_cast<size_t>(s)] - curve[static_cast<size_t>(s - 1)]).length();
      }

      int sampleTotal = sampleCount + 1;
      std::array<double3, 3> turningChord{};
      if (spanned)
      {
        for (int k = 0; k < turningCount; ++k)
        {
          const double turn = turningPoints[static_cast<size_t>(k)];
          if (turn <= alongFrom || turn >= alongTo)
            continue;
          const auto point = curvePoint(turn);
          if (!point)
          {
            sampled = false;
            continue;
          }
          const double step = 1.0e-4 * std::max(std::abs(alongTo - alongFrom), 1.0e-6);
          const auto before = curvePoint(std::max(turn - step, alongFrom));
          const auto after = curvePoint(std::min(turn + step, alongTo));
          turningChord[static_cast<size_t>(sampleTotal - (sampleCount + 1))] =
              (before && after) ? (after->first - before->first) : (to - from);
          curve[static_cast<size_t>(sampleTotal)] = point->first + toArcFrame;
          clearance[static_cast<size_t>(sampleTotal)] = point->second;
          ++sampleTotal;
        }
      }
      if (!sampled)
        ++diagram.verification.unsampledArcs;

      int narrowest = 0;
      for (int s = 1; s < sampleTotal; ++s)
      {
        if (clearance[static_cast<size_t>(s)] < clearance[static_cast<size_t>(narrowest)])
          narrowest = s;
      }

      double3 chord;
      if (narrowest > sampleCount)
        chord = turningChord[static_cast<size_t>(narrowest - (sampleCount + 1))];
      else
        chord = curve[static_cast<size_t>(std::min(narrowest + 1, sampleCount))] -
                curve[static_cast<size_t>(narrowest > 0 ? narrowest - 1 : 0)];

      std::array<double3, 3> fromSite{};
      for (int s = 0; s < 3; ++s)
      {
        const double3 offset = curve[static_cast<size_t>(narrowest)] - centres[static_cast<size_t>(s)];
        const double offsetLength = offset.length();
        fromSite[static_cast<size_t>(s)] = offsetLength > 0.0 ? offset / offsetLength : double3();
      }
      double3 tangent = double3::cross(fromSite[0] - fromSite[1], fromSite[0] - fromSite[2]);
      if (tangent.length() < 1.0e-10)
        tangent = chord;
      if (double3::dot(tangent, chord) < 0.0)
        tangent = -tangent;

      const double tangentLength = tangent.length();
      const double3 direction = tangentLength > 0.0 ? tangent / tangentLength : double3();

      arcPaths[static_cast<int>(diagram.edges.size())] =
          std::vector<double3>(curve.begin(), curve.begin() + sampleCount + 1);

      // Every site on the curve rather than the three that named it, as the vertex it leaves sees them, which is
      // the frame the edge records them in.
      const SKApolloniusVertex &start = diagram.vertices[static_cast<size_t>(fromVertex)];
      std::vector<int> curveIndices;
      std::vector<int3> curveImages;
      for (int position : start.branches[static_cast<size_t>(ordered[p].branch)].sites)
      {
        curveIndices.push_back(start.siteIndices[static_cast<size_t>(position)]);
        curveImages.push_back(start.siteImages[static_cast<size_t>(position)]);
      }

      diagram.edges.emplace_back(fromVertex, toVertex, toImage, curveIndices, curveImages,
                                 clearance[static_cast<size_t>(narrowest)], curve[static_cast<size_t>(narrowest)],
                                 direction, length, false);
    }

    // A branch left without an edge. Over the free region its arc runs into the spheres and ends there at a
    // vertex of negative clearance, which is not in this diagram: the arc is clipped, as the arc of a triple with
    // a single vertex is, and is counted with those. Over all of space nothing is clipped and the branch shows as
    // the valence its vertex is short of.
    if (region != SKApolloniusRegion::EntireSpace)
    {
      for (size_t p = 0; p < ordered.size(); ++p)
      {
        if (paired[p])
          continue;
        // an edge running outwards from the end of an open curve is not clipped but short of its far vertex
        if (shape != Shape::Ellipse &&
            ((p == 0 && !ordered[p].forward) || (p + 1 == ordered.size() && ordered[p].forward)))
          continue;
        ++diagram.verification.truncatedTriples;
        diagram.verification.truncatedSheets += static_cast<int>(
            diagram.vertices[static_cast<size_t>(ordered[p].vertex)]
                .branches[static_cast<size_t>(ordered[p].branch)]
                .sites.size());
      }
    }
  }
}

void recoverRings(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                  double maximumRadius, double emptyRadiusBound, bool allowNegativeRadius,
                  const SKApolloniusSiteGrid &grid,
                  const std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &candidateTriples,
                  std::unordered_set<SKApolloniusSiteTuple, SKApolloniusSiteTupleHash> &carriedTriples,
                  SKApolloniusDiagram &diagram, std::unordered_map<int, double> &ringTopClearance)
{
  const int bracketSamples = 192;
  const int traverseSamples = 96;
  const int bisectionSteps = 40;
  const double intrusionTolerance = 1.0e-7;

  std::vector<SKApolloniusSiteTuple> ringCandidates(candidateTriples.begin(), candidateTriples.end());
  std::sort(ringCandidates.begin(), ringCandidates.end());

  for (const SKApolloniusSiteTuple &key : ringCandidates)
  {
    if (carriedTriples.find(key) != carriedTriples.end())
      continue; // the curve already carries vertices

    std::vector<int> indices = {0, 0, 0};
    std::vector<int3> images = {int3(), int3(), int3()};
    std::vector<double3> centres = {double3(), double3(), double3()};
    std::vector<double> tripleRadii = {0.0, 0.0, 0.0};
    for (int s = 0; s < 3; ++s)
    {
      indices[static_cast<size_t>(s)] = static_cast<int>(key.data[static_cast<size_t>(4 * s + 0)]);
      images[static_cast<size_t>(s)] =
          int3(static_cast<int>(key.data[static_cast<size_t>(4 * s + 1)]),
               static_cast<int>(key.data[static_cast<size_t>(4 * s + 2)]),
               static_cast<int>(key.data[static_cast<size_t>(4 * s + 3)]));
      centres[static_cast<size_t>(s)] =
          grid.positions[static_cast<size_t>(indices[static_cast<size_t>(s)])] +
          unitCell * double3(images[static_cast<size_t>(s)]);
      tripleRadii[static_cast<size_t>(s)] = radii[static_cast<size_t>(indices[static_cast<size_t>(s)])];
    }

    // How deep the curve can go inside the sites is limited by its own three alone, each being tangent only
    // as far as its own radius. Another site, however small, has no say in it.
    const double smallestOfTriple = std::min(tripleRadii[0], std::min(tripleRadii[1], tripleRadii[2]));
    double lowestClearance = allowNegativeRadius ? -smallestOfTriple : 0.0;

    double minimumClearance = 0.0;
    double maximumClearance = 0.0;
    double length = 0.0;
    double3 pinch(0.0, 0.0, 0.0);
    double3 chord(0.0, 0.0, 0.0);
    double3 onRing(0.0, 0.0, 0.0);

    // Centres on one line: the trisector is a circle about the line, of one clearance all the way round. The
    // sweep of the clearance below has nothing to hold on to there (the two linear conditions of a level are
    // parallel, and a curve of one clearance has no band to bracket), and such a ring, the channel about a
    // linear chain of three atoms that nothing cuts, was not found at all. It is walked by its angle instead.
    const std::optional<SKApolloniusAlgebra::TrisectorCircle> circle =
        SKApolloniusAlgebra::collinearTrisectorCircle(centres, tripleRadii);
    if (circle)
    {
      if (circle->clearance < lowestClearance || circle->clearance > emptyRadiusBound)
        continue;

      const std::pair<double3, double3> frame = SKApolloniusAlgebra::sheetAngleFrame(circle->axis);
      auto onCircle = [&](double angle) -> double3 {
        return circle->centre + circle->radius * (std::cos(angle) * frame.first + std::sin(angle) * frame.second);
      };
      bool intruded = false;
      for (int sample = 0; sample < 2 * traverseSamples && !intruded; ++sample)
      {
        const double angle = 2.0 * kPi * double(sample) / double(2 * traverseSamples);
        const double3 wrapped = unitCell * skFract(inverseCell * onCircle(angle));
        grid.forEachNear(wrapped, std::max(0.0, circle->clearance + maximumRadius),
                         [&](int j, const double3 &image, const int3 &) {
                           if ((wrapped - image).length() - radii[static_cast<size_t>(j)] <
                               circle->clearance - intrusionTolerance)
                             intruded = true;
                         });
      }
      if (intruded)
        continue;

      minimumClearance = circle->clearance;
      maximumClearance = circle->clearance;
      length = 2.0 * kPi * circle->radius;
      pinch = onCircle(0.0);
      onRing = pinch;
      chord = frame.second; // the tangent of the circle at angle zero
    }
    else
    {
      // An open trisector reaches every clearance above its minimum, so if the curve still exists at the
      // largest clearance any empty sphere can have, it is not closed and is not what is sought here.
      if (!SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, emptyRadiusBound).empty())
        continue;

      // Over the free region the sweep starts at a clearance of zero, which is the bottom of a ring only when
      // the ring lies outside the spheres. A curve that is there at zero in two places goes on inside them:
      // such a curve is followed all the way down, as an arc between two vertices is followed through its dip:
      // it is a ring whose bottleneck is negative, which no probe passes, or, with a site intruding on the part
      // inside the spheres, no ring at all.
      if (!allowNegativeRadius &&
          SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, 0.0).size() == 2)
      {
        lowestClearance = -smallestOfTriple;
      }

      // Bracket the clearances the curve occupies. The discriminant of the level quadratic is a quadratic
      // polynomial of the clearance (see 'trisectorLevel'), so three values of it give the interval in closed
      // form. Looked for at evenly spaced clearances alone, a ring whose band of clearances is narrower than
      // their spacing was not there at any of them and was dropped.
      double firstPresent = 0.0;
      double lastPresent = 0.0;
      bool anyPresent = false;
      bool bracketedInClosedForm = false;
      {
        const double low = lowestClearance;
        const double high = emptyRadiusBound;
        const double middle = 0.5 * (low + high);
        const std::optional<SKApolloniusAlgebra::TrisectorLevel> atLow =
            SKApolloniusAlgebra::trisectorLevel(centres, tripleRadii, low);
        const std::optional<SKApolloniusAlgebra::TrisectorLevel> atMiddle =
            SKApolloniusAlgebra::trisectorLevel(centres, tripleRadii, middle);
        const std::optional<SKApolloniusAlgebra::TrisectorLevel> atHigh =
            SKApolloniusAlgebra::trisectorLevel(centres, tripleRadii, high);
        if (atLow && atMiddle && atHigh && high > low)
        {
          // the polynomial through the three values, in the clearance measured from the lower end
          const double span = high - low;
          const double firstSlope = (atMiddle->discriminant - atLow->discriminant) / (middle - low);
          const double secondSlope = (atHigh->discriminant - atMiddle->discriminant) / (high - middle);
          const double quadratic = (secondSlope - firstSlope) / span;
          const double linear = firstSlope - quadratic * (middle - low);
          const double constant = atLow->discriminant;
          auto polynomial = [&](double t) -> double { return (quadratic * t + linear) * t + constant; };

          std::vector<double> breaks = {0.0, span};
          const double magnitude = std::max(std::abs(atLow->discriminant),
                                            std::max(std::abs(atMiddle->discriminant), std::abs(atHigh->discriminant)));
          if (std::abs(quadratic) * span * span > 1.0e-14 * magnitude)
          {
            const double inner = linear * linear - 4.0 * quadratic * constant;
            if (inner >= 0.0)
            {
              // the root of larger magnitude first, the other from the product of the two
              const double q = -0.5 * (linear + (linear < 0.0 ? -1.0 : 1.0) * std::sqrt(inner));
              breaks.push_back(q / quadratic);
              if (q != 0.0)
                breaks.push_back(constant / q);
            }
          }
          else if (linear != 0.0)
          {
            breaks.push_back(-constant / linear);
          }
          breaks.erase(std::remove_if(breaks.begin(), breaks.end(),
                                      [&](double t) { return !(t >= 0.0 && t <= span); }),
                       breaks.end());
          std::sort(breaks.begin(), breaks.end());
          for (size_t piece = 0; piece + 1 < breaks.size() && !anyPresent; ++piece)
          {
            if (!(breaks[piece + 1] > breaks[piece]))
              continue;
            const double inside = 0.5 * (breaks[piece] + breaks[piece + 1]);
            if (polynomial(inside) < 0.0)
              continue;
            if (SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, low + inside).empty())
              continue;
            firstPresent = low + inside;
            lastPresent = low + inside;
            anyPresent = true;
            bracketedInClosedForm = true;
          }
        }
      }
      for (int sample = 0; sample <= bracketSamples && !bracketedInClosedForm; ++sample)
      {
        const double clearance =
            lowestClearance + (emptyRadiusBound - lowestClearance) * double(sample) / double(bracketSamples);
        if (SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, clearance).empty())
          continue;
        if (!anyPresent)
          firstPresent = clearance;
        lastPresent = clearance;
        anyPresent = true;
      }
      if (!anyPresent)
        continue;

      // Refine the two ends of that range. They are where the branches meet, so the lower end is the
      // bottleneck of the ring and the upper end its widest point.
      // (bracketed in closed form the curve is at one clearance inside its band, and the ends are sought from
      // there to the ends of the whole range: the curve is not there at the largest clearance, as was asked above)
      double clearanceBelow =
          bracketedInClosedForm
              ? lowestClearance
              : std::max(lowestClearance,
                         firstPresent - (emptyRadiusBound - lowestClearance) / double(bracketSamples));
      minimumClearance = firstPresent;
      for (int step = 0; step < bisectionSteps; ++step)
      {
        const double middle = 0.5 * (clearanceBelow + minimumClearance);
        if (SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, middle).empty())
          clearanceBelow = middle;
        else
          minimumClearance = middle;
      }
      double clearanceAbove =
          bracketedInClosedForm ? emptyRadiusBound
                                : lastPresent + (emptyRadiusBound - lowestClearance) / double(bracketSamples);
      maximumClearance = lastPresent;
      for (int step = 0; step < bisectionSteps; ++step)
      {
        const double middle = 0.5 * (maximumClearance + clearanceAbove);
        if (SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, middle).empty())
          clearanceAbove = middle;
        else
          maximumClearance = middle;
      }
      if (maximumClearance <= minimumClearance)
        continue;

      // Traverse the ring, on both branches, and reject it the moment any site is nearer than the
      // clearance the three defining sites share.
      bool intruded = false;
      length = 0.0;
      std::array<std::optional<double3>, 2> previousOnBranch = {std::nullopt, std::nullopt};
      std::array<double3, 2> firstOnBranch = {double3(), double3()};
      std::array<std::optional<double3>, 2> secondOnBranch = {std::nullopt, std::nullopt};
      for (int sample = 0; sample <= traverseSamples && !intruded; ++sample)
      {
        const double clearance =
            minimumClearance + (maximumClearance - minimumClearance) * double(sample) / double(traverseSamples);
        const std::vector<double3> points =
            SKApolloniusAlgebra::trisectorPointsAtClearance(centres, tripleRadii, clearance);
        if (points.empty())
          continue;

        // Where the two branches have met the one point is on both of them. Taken as on the first alone, the
        // second would start a sample late and be a sample behind from there on, and what is read off the two
        // together at the same clearance, the pinch and the direction there, would come from two different
        // clearances.
        for (size_t branch = 0; branch < 2 && !intruded; ++branch)
        {
          const double3 &point = points[std::min(branch, points.size() - 1)];
          const double3 wrapped = unitCell * skFract(inverseCell * point);
          grid.forEachNear(wrapped, std::max(0.0, clearance + maximumRadius),
                           [&](int j, const double3 &image, const int3 &) {
                             if ((wrapped - image).length() - radii[static_cast<size_t>(j)] <
                                 clearance - intrusionTolerance)
                               intruded = true;
                           });

          if (previousOnBranch[branch])
          {
            length += (point - *previousOnBranch[branch]).length();
            if (!secondOnBranch[branch])
              secondOnBranch[branch] = point;
          }
          else
          {
            firstOnBranch[branch] = point;
          }
          previousOnBranch[branch] = point;
        }
      }
      if (intruded)
        continue;

      // The two branches meet at both ends, so closing the ring joins their far ends to each other.
      if (previousOnBranch[0] && previousOnBranch[1])
      {
        length += (*previousOnBranch[0] - *previousOnBranch[1]).length();
        length += (firstOnBranch[0] - firstOnBranch[1]).length();
      }

      // The narrowest point of a ring is the pinch where its two branches meet, at the lowest clearance
      // it reaches. The ring runs from one branch to the other through that point, so the chord between
      // the branches just above the pinch is the direction it runs in there.
      pinch = previousOnBranch[0] ? firstOnBranch[0] : firstOnBranch[1];
      onRing = pinch;
      if (previousOnBranch[0] && previousOnBranch[1])
      {
        pinch = 0.5 * (firstOnBranch[0] + firstOnBranch[1]);
        if (secondOnBranch[0] && secondOnBranch[1])
          chord = *secondOnBranch[0] - *secondOnBranch[1];
      }
    }
    const double chordLength = chord.length();

    // Further sites on the same curve make it the curve of every triple of them, and it is one ring. They are
    // all tied with the three at any point of it, and the triples of them are then not to be tried again.
    const double3 wrappedOnRing = unitCell * skFract(inverseCell * onRing);
    const double3 wrapFractional = inverseCell * (wrappedOnRing - onRing);
    const int3 wrap(static_cast<int>(std::llround(wrapFractional.x)), static_cast<int>(std::llround(wrapFractional.y)),
                    static_cast<int>(std::llround(wrapFractional.z)));
    std::vector<int> ringIndices(indices.begin(), indices.end());
    std::vector<int3> ringImages(images.begin(), images.end());
    std::vector<double3> ringCentres(centres.begin(), centres.end());
    std::vector<double> ringRadii(tripleRadii.begin(), tripleRadii.end());
    grid.forEachNear(wrappedOnRing, std::max(0.0, minimumClearance + maximumRadius) + intrusionTolerance,
                     [&](int j, const double3 &image, const int3 &imageOffset) {
                       if (std::abs((wrappedOnRing - image).length() - radii[static_cast<size_t>(j)] -
                                    minimumClearance) > intrusionTolerance)
                         return;
                       const int3 inFrame(imageOffset.x - wrap.x, imageOffset.y - wrap.y, imageOffset.z - wrap.z);
                       for (size_t s = 0; s < 3; ++s)
                       {
                         if (indices[s] == j && images[s].x == inFrame.x && images[s].y == inFrame.y &&
                             images[s].z == inFrame.z)
                           return;
                       }
                       ringCentres.push_back(grid.positions[static_cast<size_t>(j)] + unitCell * double3(inFrame));
                       ringRadii.push_back(radii[static_cast<size_t>(j)]);
                       if (!skOnCurveOf(ringCentres, ringRadii, 0, 1, 2, static_cast<int>(ringCentres.size()) - 1))
                       {
                         ringCentres.pop_back();
                         ringRadii.pop_back();
                         return;
                       }
                       ringIndices.push_back(j);
                       ringImages.push_back(inFrame);
                     });
    if (ringIndices.size() > 3)
    {
      for (size_t first = 0; first < ringIndices.size(); ++first)
      {
        for (size_t second = first + 1; second < ringIndices.size(); ++second)
        {
          for (size_t third = second + 1; third < ringIndices.size(); ++third)
          {
            const std::vector<int> tripleIndices = {ringIndices[first], ringIndices[second], ringIndices[third]};
            const std::vector<int3> tripleImages = {ringImages[first], ringImages[second], ringImages[third]};
            carriedTriples.insert(skCanonicalTuple(tripleIndices, tripleImages, 3).first);
          }
        }
      }

      std::vector<double3> unitToSite;
      for (const double3 &site : ringCentres)
      {
        unitToSite.push_back(skNormalize(onRing - site));
      }
      // the loop's direction at this point, for ordering the sites around it; the cross product vanishes when
      // the three unit vectors are coplanar, and the loop's chord stands in then, as for the bottleneck tangent
      // of an edge (a zero tangent would leave the order undecided)
      double3 tangent = double3::cross(unitToSite[0] - unitToSite[1], unitToSite[1] - unitToSite[2]);
      if (tangent.length() < 1.0e-10)
        tangent = chord;
      tangent = skNormalize(tangent);
      std::vector<int> positions(ringIndices.size());
      std::iota(positions.begin(), positions.end(), 0);
      positions = skCyclicOrder(unitToSite, positions, tangent);
      std::vector<int> orderedIndices;
      std::vector<int3> orderedImages;
      for (int position : positions)
      {
        orderedIndices.push_back(ringIndices[static_cast<size_t>(position)]);
        orderedImages.push_back(ringImages[static_cast<size_t>(position)]);
      }
      ringIndices = std::move(orderedIndices);
      ringImages = std::move(orderedImages);
    }

    ringTopClearance[static_cast<int>(diagram.edges.size())] = maximumClearance;
    diagram.edges.emplace_back(std::numeric_limits<int>::max(), std::numeric_limits<int>::max(), int3(), ringIndices,
                               ringImages, minimumClearance, pinch,
                               chordLength > 0.0 ? chord / chordLength : double3(), length, true);
    ++diagram.verification.vertexlessLoops;
  }
}

void assembleFacesAndCells(const double3x3 &unitCell, const double3x3 &inverseCell, const std::vector<double> &radii,
                           double maximumRadius, const SKApolloniusSiteGrid &grid, int siteCount,
                           const std::unordered_map<int, double> &ringTopClearance,
                           const std::map<int, std::vector<double3>> &arcPaths, SKApolloniusDiagram &diagram)
{
  auto faceKey = [](int owner, int other, const int3 &relativeImage) -> SKApolloniusSiteTuple {
    SKApolloniusSiteTuple key;
    key.data[0] = static_cast<int64_t>(owner);
    key.data[4] = static_cast<int64_t>(other);
    key.data[5] = static_cast<int64_t>(relativeImage.x);
    key.data[6] = static_cast<int64_t>(relativeImage.y);
    key.data[7] = static_cast<int64_t>(relativeImage.z);
    return key;
  };

  std::vector<PrimitivePatch> patches;
  std::unordered_map<SKApolloniusSiteTuple, int, SKApolloniusSiteTupleHash> patchLookup;

  for (size_t e = 0; e < diagram.edges.size(); ++e)
  {
    // Only neighbours round an edge share a surface along it. With three sites every pair is that.
    const SKApolloniusEdge &edge = diagram.edges[e];
    const int edgeSiteCount = static_cast<int>(edge.siteIndices.size());
    for (int s = 0; s < edgeSiteCount; ++s)
    {
      for (int o : {(s + 1) % edgeSiteCount, (s + edgeSiteCount - 1) % edgeSiteCount})
      {
        const int3 &imageS = edge.siteImages[static_cast<size_t>(s)];
        const int3 &imageO = edge.siteImages[static_cast<size_t>(o)];
        const int3 relative(imageO.x - imageS.x, imageO.y - imageS.y, imageO.z - imageS.z);
        const int siteS = edge.siteIndices[static_cast<size_t>(s)];
        const int siteO = edge.siteIndices[static_cast<size_t>(o)];
        const SKApolloniusSiteTuple key = faceKey(siteS, siteO, relative);
        const auto existing = patchLookup.find(key);
        if (existing != patchLookup.end())
        {
          patches[static_cast<size_t>(existing->second)].edges.push_back(PatchEdge{static_cast<int>(e), s, o});
        }
        else
        {
          patchLookup[key] = static_cast<int>(patches.size());
          patches.push_back(PrimitivePatch{siteS, siteO, relative, {PatchEdge{static_cast<int>(e), s, o}}});
        }
      }
    }
  }

  // A ring is a closed curve confined to the band of clearances it spans, and its own trisector is the
  // only place on the surface where the third site is exactly as near, so the parts of the surface below
  // and above that band each lie wholly on one side of the ring. The diagram keeps the side where the
  // third site is the farther one, so testing that site just outside the band settles which side that is. With
  // more sites on the curve every one of the others has to be the farther.
  auto ringBoundsOwnFace = [&](const PatchEdge &patchEdge) -> bool {
    const SKApolloniusEdge &ring = diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)];
    const auto topIt = ringTopClearance.find(patchEdge.edgeIndex);
    if (topIt == ringTopClearance.end())
      return true;
    const double top = topIt->second;

    auto centreOf = [&](int local) -> double3 {
      return grid.positions[static_cast<size_t>(ring.siteIndices[static_cast<size_t>(local)])] +
             unitCell * double3(ring.siteImages[static_cast<size_t>(local)]);
    };

    const double margin = std::max(1.0e-6, 1.0e-3 * (top - ring.bottleneckRadius));
    for (double clearance : {ring.bottleneckRadius - margin, top + margin})
    {
      const auto point = SKApolloniusAlgebra::bisectorSheetPoint(
          centreOf(patchEdge.ownerLocal),
          radii[static_cast<size_t>(ring.siteIndices[static_cast<size_t>(patchEdge.ownerLocal)])],
          centreOf(patchEdge.otherLocal),
          radii[static_cast<size_t>(ring.siteIndices[static_cast<size_t>(patchEdge.otherLocal)])], clearance, 0.0);
      if (!point)
        continue;

      bool kept = true;
      for (int local = 0; local < static_cast<int>(ring.siteIndices.size()) && kept; ++local)
      {
        if (local == patchEdge.ownerLocal || local == patchEdge.otherLocal)
          continue;
        kept = (*point - centreOf(local)).length() -
                   radii[static_cast<size_t>(ring.siteIndices[static_cast<size_t>(local)])] >
               clearance;
      }
      if (kept)
        return false;
    }
    return true;
  };

  // A surface lives in the frame of its owning site, and in that frame a corner is a vertex together with the
  // lattice image it is seen in. Edges record their sites as seen from `from` where it stands and `to` at
  // `toImage` from it, so the owner's own image is what is taken off both. Different images of one vertex are
  // different corners, which a small or symmetric cell can put several of on one surface: read as one corner,
  // they would join regions that do not meet and leave a closed face looking as if four edges met at a corner.
  using FaceCorner = std::array<int64_t, 4>;
  using CornerParents = std::map<FaceCorner, FaceCorner>;
  auto cornersOf = [&](const PatchEdge &patchEdge) -> std::array<FaceCorner, 2> {
    const SKApolloniusEdge &edge = diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)];
    const int3 &owner = edge.siteImages[static_cast<size_t>(patchEdge.ownerLocal)];
    return std::array<FaceCorner, 2>{
        {FaceCorner{{static_cast<int64_t>(edge.from), static_cast<int64_t>(-owner.x), static_cast<int64_t>(-owner.y),
                     static_cast<int64_t>(-owner.z)}},
         FaceCorner{{static_cast<int64_t>(edge.to), static_cast<int64_t>(edge.toImage.x - owner.x),
                     static_cast<int64_t>(edge.toImage.y - owner.y),
                     static_cast<int64_t>(edge.toImage.z - owner.z)}}}};
  };
  auto findCorner = [](CornerParents &parent, FaceCorner node) -> FaceCorner {
    while (parent[node] != node)
    {
      parent[node] = parent[parent[node]];
      node = parent[node];
    }
    return node;
  };

  // A region of a surface can have several boundaries with vertices on them, an outer rim and a hole bitten out of
  // the middle, and those are not connected through any corner. On the surface laid flat a closed boundary is a
  // loop, and a loop directly inside another bounds the same region exactly when the surface between them is in
  // the diagram, which a point just outside the inner one settles.
  //
  // A boundary that does not close, cut off by the free region, has no inside to speak of and is left as it is.
  auto joinLoopsOfOneRegion = [&](const PrimitivePatch &patch, CornerParents &parent) {
    std::map<FaceCorner, std::vector<size_t>> edgesOfComponent;
    for (size_t e = 0; e < patch.edges.size(); ++e)
    {
      if (!diagram.edges[static_cast<size_t>(patch.edges[e].edgeIndex)].isLoop)
        edgesOfComponent[findCorner(parent, cornersOf(patch.edges[e])[0])].push_back(e);
    }
    if (edgesOfComponent.size() < 2)
      return;

    const double3 ownerCentre = grid.positions[static_cast<size_t>(patch.owner)];
    const double3 otherCentre = grid.positions[static_cast<size_t>(patch.other)] + unitCell * double3(patch.relativeImage);
    const double ownerRadius = radii[static_cast<size_t>(patch.owner)];
    const double otherRadius = radii[static_cast<size_t>(patch.other)];

    struct Loop
    {
      FaceCorner member{};
      std::vector<double2> outline;
      std::vector<size_t> arcMiddles; // samples in the middle of an arc, where the curve has no corner
      double area = 0.0;
    };
    std::vector<Loop> loops;
    for (const auto &component : edgesOfComponent)
    {
      const FaceCorner &root = component.first;
      const std::vector<size_t> &members = component.second;

      // Each corner of a closed boundary is met by two of its edges, so walking from one comes back to it.
      std::map<FaceCorner, std::vector<size_t>> atCorner;
      for (size_t e : members)
      {
        for (const FaceCorner &corner : cornersOf(patch.edges[e]))
          atCorner[corner].push_back(e);
      }
      bool closed = true;
      for (const auto &meeting : atCorner)
        closed = closed && meeting.second.size() == 2;
      if (!closed)
        continue;

      Loop loop;
      loop.member = root;
      std::set<size_t> walked;
      FaceCorner corner = cornersOf(patch.edges[members.front()])[0];
      for (size_t step = 0; step < members.size(); ++step)
      {
        const std::vector<size_t> &meeting = atCorner[corner];
        const size_t e = (walked.find(meeting[0]) != walked.end()) ? meeting[1] : meeting[0];
        if (!walked.insert(e).second)
          break;
        const PatchEdge &patchEdge = patch.edges[e];
        const std::array<FaceCorner, 2> corners = cornersOf(patchEdge);
        const bool forwards = corners[0] == corner;
        const int3 &owner =
            diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)].siteImages[static_cast<size_t>(patchEdge.ownerLocal)];
        const double3 toOwner = unitCell * double3(owner);
        std::vector<double3> path = arcPaths.at(patchEdge.edgeIndex);
        if (!forwards)
          std::reverse(path.begin(), path.end());
        loop.arcMiddles.push_back(loop.outline.size() + path.size() / 2);
        for (size_t sample = 0; sample + 1 < path.size(); ++sample)
        {
          loop.outline.push_back(SKApolloniusAlgebra::flattenedOnSheet(ownerCentre, ownerRadius, otherCentre,
                                                                      otherRadius, path[sample] - toOwner));
        }
        corner = forwards ? corners[1] : corners[0];
      }
      for (size_t i = 0; i < loop.outline.size(); ++i)
      {
        const double2 &a = loop.outline[i];
        const double2 &b = loop.outline[(i + 1) % loop.outline.size()];
        loop.area += 0.5 * (a.x * b.y - a.y * b.x);
      }
      loop.area = std::abs(loop.area);
      loops.push_back(std::move(loop));
    }

    auto inside = [](const std::vector<double2> &outline, const double2 &point) -> bool {
      bool in = false;
      for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++)
      {
        if ((outline[i].y > point.y) != (outline[j].y > point.y) &&
            point.x < outline[i].x + (outline[j].x - outline[i].x) * (point.y - outline[i].y) /
                                         (outline[j].y - outline[i].y))
          in = !in;
      }
      return in;
    };

    for (const Loop &hole : loops)
    {
      // The smallest of the loops holding this one is the one directly around it.
      const Loop *around = nullptr;
      for (const Loop &candidate : loops)
      {
        if (&candidate != &hole && candidate.area > hole.area && inside(candidate.outline, hole.outline.front()) &&
            (around == nullptr || candidate.area < around->area))
          around = &candidate;
      }
      if (around == nullptr)
        continue;

      // Off the loop on the side away from its inside, from where it runs longest between samples. The start has to
      // be a sample, which is on the curve; the outline between two samples cuts inside a curved hole by more than
      // a small step off it, so that a point just outside the outline there may still be in the hole.
      const size_t count = hole.outline.size();
      size_t longest = count;
      double longestLength = 0.0;
      for (size_t i : hole.arcMiddles)
      {
        const double2 chord = hole.outline[(i + 1) % count] - hole.outline[(i + count - 1) % count];
        const double stretch = std::sqrt(double2::dot(chord, chord));
        if (stretch > longestLength)
        {
          longestLength = stretch;
          longest = i;
        }
      }
      if (longest == count)
        continue;
      const double2 &onLoop = hole.outline[longest];
      const double2 chord = hole.outline[(longest + 1) % count] - hole.outline[(longest + count - 1) % count];
      const double stepOff = std::min(1.0e-4, 0.25 * longestLength);
      const double2 normal(-chord.y * stepOff / longestLength, chord.x * stepOff / longestLength);
      double2 outside = onLoop + normal;
      if (inside(hole.outline, outside))
        outside = onLoop - normal;

      const double height = std::sqrt(double2::dot(outside, outside));
      const double apex = 0.5 * ((otherCentre - ownerCentre).length() - ownerRadius - otherRadius);
      const double clearance = apex + height;
      const std::optional<double3> point = SKApolloniusAlgebra::bisectorSheetPoint(
          ownerCentre, ownerRadius, otherCentre, otherRadius, clearance, std::atan2(outside.y, outside.x));
      if (!point)
        continue;

      const double3 wrapped = unitCell * skFract(inverseCell * (*point));
      bool kept = true;
      grid.forEachNear(wrapped, std::max(0.0, clearance + maximumRadius),
                       [&](int j, const double3 &image, const int3 &) {
                         if ((wrapped - image).length() - radii[static_cast<size_t>(j)] < clearance - 1.0e-9)
                           kept = false;
                       });
      if (!kept)
        continue;

      const FaceCorner left = findCorner(parent, hole.member);
      const FaceCorner right = findCorner(parent, around->member);
      if (left != right)
        parent[left] = right;
    }
  };

  // Per face, how many of its edges meet each of its corners, kept alongside the faces because only here is it
  // known which of an edge's sites the face belongs to. An edge whose sites are images of one another can lie on
  // the same surface twice, in two different lifts.
  std::vector<std::map<FaceCorner, int>> cornerDegrees;

  for (const PrimitivePatch &patch : patches)
  {
    CornerParents parent;
    for (const PatchEdge &patchEdge : patch.edges)
    {
      if (diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)].isLoop)
        continue;
      for (const FaceCorner &corner : cornersOf(patchEdge))
        parent.emplace(corner, corner);
    }
    for (const PatchEdge &patchEdge : patch.edges)
    {
      if (diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)].isLoop)
        continue;
      const std::array<FaceCorner, 2> corners = cornersOf(patchEdge);
      const FaceCorner left = findCorner(parent, corners[0]);
      const FaceCorner right = findCorner(parent, corners[1]);
      if (left != right)
        parent[left] = right;
    }
    joinLoopsOfOneRegion(patch, parent);

    std::map<FaceCorner, int> componentFace;
    for (const PatchEdge &patchEdge : patch.edges)
    {
      if (diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)].isLoop)
        continue;
      const std::array<FaceCorner, 2> corners = cornersOf(patchEdge);
      const FaceCorner root = findCorner(parent, corners[0]);
      const auto inserted = componentFace.emplace(root, static_cast<int>(diagram.faces.size()));
      if (inserted.second)
      {
        diagram.faces.emplace_back(patch.owner, patch.other, patch.relativeImage, std::vector<int>{}, false);
        cornerDegrees.emplace_back();
      }
      const size_t face = static_cast<size_t>(inserted.first->second);
      diagram.faces[face].edgeIndices.push_back(patchEdge.edgeIndex);
      for (const FaceCorner &corner : corners)
        ++cornerDegrees[face][corner];
    }

    // A region bounded by rings alone: the annulus between an outer ring and a hole in it, with no vertex on
    // either. Each of its rings has the surface beyond it in the diagram on one side, so none bounds a face of its
    // own, and with no face of vertices to be put on each was given one all the same: two faces for the one
    // region, and Euler's formula one over.
    int faceOfRingsAlone = -1;
    int ringsOnThatFace = 0;

    for (const PatchEdge &patchEdge : patch.edges)
    {
      if (!diagram.edges[static_cast<size_t>(patchEdge.edgeIndex)].isLoop)
        continue;

      const bool boundsOwnFace = ringBoundsOwnFace(patchEdge);
      if (componentFace.empty() && !boundsOwnFace)
      {
        if (faceOfRingsAlone < 0)
        {
          faceOfRingsAlone = static_cast<int>(diagram.faces.size());
          diagram.faces.emplace_back(patch.owner, patch.other, patch.relativeImage, std::vector<int>{}, true);
          cornerDegrees.emplace_back();
        }
        diagram.faces[static_cast<size_t>(faceOfRingsAlone)].edgeIndices.push_back(patchEdge.edgeIndex);
        // Three rings are one region with two holes; with four they could as well be two annuli, which has not
        // been seen and is counted rather than guessed at.
        if (++ringsOnThatFace == 4)
          ++diagram.verification.ringsOfUncertainFace;
        continue;
      }

      if (!componentFace.empty() && !boundsOwnFace)
      {
        // A hole belongs to the region around it. Deciding which region that is only takes work when the
        // surface carries several; that has not been seen, and rather than guess it is counted.
        if (componentFace.size() > 1)
          ++diagram.verification.ringsOfUncertainFace;
        diagram.faces[static_cast<size_t>(componentFace.begin()->second)].edgeIndices.push_back(patchEdge.edgeIndex);
        continue;
      }

      diagram.faces.emplace_back(patch.owner, patch.other, patch.relativeImage,
                                 std::vector<int>{patchEdge.edgeIndex}, true);
      cornerDegrees.emplace_back();
    }
  }

  // A patch closes when every corner on its boundary is met by exactly two of its edges. A ring carries no
  // vertex, so it neither satisfies nor violates that condition, and a face bounded only by rings is closed
  // by construction.
  for (size_t f = 0; f < diagram.faces.size(); ++f)
  {
    diagram.faces[f].isClosed = !diagram.faces[f].edgeIndices.empty();
    for (const auto &entry : cornerDegrees[f])
    {
      if (entry.second != 2)
        diagram.faces[f].isClosed = false;
    }
    if (!diagram.faces[f].isClosed)
      ++diagram.verification.unclosedFaces;
  }

  diagram.cells.clear();
  diagram.cells.reserve(static_cast<size_t>(siteCount));
  for (int i = 0; i < siteCount; ++i)
    diagram.cells.emplace_back(i, std::vector<int>{}, std::vector<int>{}, true);

  for (size_t f = 0; f < diagram.faces.size(); ++f)
  {
    diagram.cells[static_cast<size_t>(diagram.faces[f].site1)].faceIndices.push_back(static_cast<int>(f));
    diagram.cells[static_cast<size_t>(diagram.faces[f].site1)].isEmpty = false;
  }
  for (size_t v = 0; v < diagram.vertices.size(); ++v)
  {
    for (int site : diagram.vertices[v].siteIndices)
    {
      diagram.cells[static_cast<size_t>(site)].vertexIndices.push_back(static_cast<int>(v));
      // a site with a vertex has a cell, also where every face of it was clipped away with its arcs
      diagram.cells[static_cast<size_t>(site)].isEmpty = false;
    }
  }
  for (size_t i = 0; i < diagram.cells.size(); ++i)
  {
    std::sort(diagram.cells[i].vertexIndices.begin(), diagram.cells[i].vertexIndices.end());
    std::vector<int> unique;
    for (int vertex : diagram.cells[i].vertexIndices)
    {
      if (unique.empty() || unique.back() != vertex)
        unique.push_back(vertex);
    }
    diagram.cells[i].vertexIndices = std::move(unique);
  }
}

void verifyDiagram(const double3x3 &unitCell, const double3x3 &inverseCell, const double3 &perpendicularWidths,
                   SKApolloniusDiagram &diagram)
{
  std::vector<int> valence(diagram.vertices.size(), 0);
  for (const SKApolloniusEdge &edge : diagram.edges)
  {
    if (edge.isLoop)
      continue;
    ++valence[static_cast<size_t>(edge.from)];
    ++valence[static_cast<size_t>(edge.to)];
  }
  diagram.verification.vertexCount = static_cast<int>(diagram.vertices.size());
  for (size_t v = 0; v < diagram.vertices.size(); ++v)
  {
    const int branches = static_cast<int>(diagram.vertices[v].branches.size());
    if (valence[v] == branches)
      ++diagram.verification.verticesOfFullValence;
    if (valence[v] < branches)
      diagram.verification.branchesWithoutEdge += branches - valence[v];
  }

  std::vector<double3> mergedPositions;
  mergedPositions.reserve(diagram.vertices.size());
  for (const SKApolloniusVertex &vertex : diagram.vertices)
    mergedPositions.push_back(vertex.position);
  const std::vector<int> coincidentWith =
      skCoincidentGroups(unitCell, inverseCell, perpendicularWidths, mergedPositions, 1.0e-6);
  for (size_t v = 0; v < coincidentWith.size(); ++v)
  {
    if (coincidentWith[v] != static_cast<int>(v))
      ++diagram.verification.coincidentVertices;
  }
}
} // namespace SKApolloniusBuild
} // namespace

SKApolloniusDiagram SKApolloniusDiagram::create(const double3x3 &unitCell,
                                                const std::vector<double3> &fractionalPositions,
                                                const std::vector<double> &radii, int neighbourRings,
                                                SKApolloniusRegion region)
{
  return SKApolloniusBuild::create(unitCell, fractionalPositions, radii, neighbourRings, region);
}

std::vector<SKApolloniusTangentSphere> skApolloniusTangentSpheres(const std::array<double3, 4> &centres,
                                                                  const std::array<double, 4> &radii,
                                                                  bool allowNegativeRadius)
{
  const std::vector<double3> centreArray = {centres[0], centres[1], centres[2], centres[3]};
  const std::vector<double> radiusArray = {radii[0], radii[1], radii[2], radii[3]};
  return SKApolloniusAlgebra::tangentSpheresOf(centreArray, radiusArray, allowNegativeRadius);
}

std::optional<SKApolloniusTangentSphere> skApolloniusTrisectorPoint(const std::array<double3, 3> &centres,
                                                                    const std::array<double, 3> &radii,
                                                                    const double3 &from, const double3 &to, double t,
                                                                    bool allowNegativeRadius)
{
  const double3 chord = to - from;
  const double chordLength = chord.length();
  if (chordLength < 1.0e-12)
    return std::nullopt;
  const double3 normal = chord / chordLength;
  const double3 planePoint = from + t * chord;

  std::array<double3, 3> rows{};
  double3 timeArray{};
  double3 constantArray{};
  const std::array<double3, 3> centreArray = centres;
  const std::array<double, 3> radiusArray = radii;
  for (int i = 0; i < 2; ++i)
  {
    SKApolloniusAlgebra::tangencyRow(centreArray[static_cast<size_t>(i + 1)], radiusArray[static_cast<size_t>(i + 1)],
                                     centreArray[0], radiusArray[0], rows[static_cast<size_t>(i)], timeArray[i],
                                     constantArray[i]);
  }
  rows[2] = normal;
  timeArray[2] = 0.0;
  constantArray[2] = double3::dot(normal, planePoint);

  const std::vector<SKApolloniusTangentSphere> solutions = SKApolloniusAlgebra::solveTangencyRows(
      rows, timeArray, constantArray, centreArray[0], radiusArray[0], allowNegativeRadius);

  std::optional<SKApolloniusTangentSphere> best;
  double bestDistance = std::numeric_limits<double>::max();
  for (const SKApolloniusTangentSphere &sphere : solutions)
  {
    bool tangent = true;
    for (int i = 0; i < 3 && tangent; ++i)
    {
      const double tangentDistance = radiusArray[static_cast<size_t>(i)] + sphere.radius;
      if (tangentDistance < 0.0 ||
          std::abs((sphere.centre - centreArray[static_cast<size_t>(i)]).length() - tangentDistance) >
              1.0e-6 * std::max(1.0, tangentDistance))
      {
        tangent = false;
      }
    }
    if (!tangent)
      continue;

    const double distance = (sphere.centre - planePoint).length();
    if (distance < bestDistance)
    {
      bestDistance = distance;
      best = sphere;
    }
  }
  return best;
}

std::vector<int> skApolloniusCoincidentGroups(const double3x3 &unitCell, const double3x3 &inverseCell,
                                              const double3 &perpendicularWidths,
                                              const std::vector<double3> &positions, double tolerance)
{
  return skCoincidentGroups(unitCell, inverseCell, perpendicularWidths, positions, tolerance);
}

bool skApolloniusOnCurveOf(const std::vector<double3> &centres, const std::vector<double> &radii, int i, int j, int k,
                           int m)
{
  return skOnCurveOf(centres, radii, i, j, k, m);
}

std::vector<int> skApolloniusCyclicOrder(const std::vector<double3> &unitToSite, std::vector<int> sites,
                                         const double3 &direction)
{
  return skCyclicOrder(unitToSite, std::move(sites), direction);
}
