/********************************************************************************************************************
    iRASPA: GPU-accelated visualisation software for materials scientists
    Copyright (c) 2016-2021 David Dubbeldam, Sofia Calero, Thijs J.H. Vlugt.
 ********************************************************************************************************************/

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>
#include <mathkit.h>

/// The shortest lattice image of a displacement, in angstrom.
///
/// Ported from raspa3 UnitCell::settle / UnitCell::shortestImage. The image nearest in fractions of the cell
/// is not always the nearest in angstrom: in a skewed cell the two part company, and a point inside a wide
/// blocking pocket was put outside it. The cell is reduced once to an obtuse superbase (Selling's reduction);
/// a displacement is then brought to the image nearest in fractions of that base, and whichever of the base's
/// seven vectors shortens it most is taken off until none does, which leaves the shortest there is.
struct SKShortestImage
{
  /// The three vectors of the obtuse superbase, as columns, and the inverse of that matrix.
  double3x3 obtuseCell{};
  double3x3 obtuseInverse{};
  /// The seven lattice vectors of the obtuse superbase that can shorten a vector, and half their squares.
  std::array<double3, 7> shorteners{};
  std::array<double, 7> halfSquares{};
  /// A cell of no volume repeats nothing, and a displacement in it has no other image.
  bool hasVolume = false;

  SKShortestImage() = default;

  explicit SKShortestImage(const double3x3 &cell)
  {
    obtuseCell = cell;
    // (through a copy: determinant() has not always been a const member of double3x3)
    double3x3 measured = cell;
    const double volume = std::fabs(measured.determinant());
    if (!(volume > 0.0))
      return;
    hasVolume = true;

    // Selling's reduction. The three cell vectors and minus their sum are a superbase, four vectors adding to
    // nothing of which any three span the lattice. While two of them meet at an acute angle, one of the two is
    // turned round and added to the other two that are left, which is again a superbase of the same lattice
    // and shorter in the sum of its squares, so it ends, and it ends with no acute angle among them.
    std::array<double3, 4> base{cell[0], cell[1], cell[2], -1.0 * (cell[0] + cell[1] + cell[2])};
    for (int pass = 0; pass < 10000; ++pass)
    {
      size_t first = 4;
      size_t second = 4;
      double sharpest = 0.0;
      for (size_t i = 0; i < 4; ++i)
      {
        for (size_t j = i + 1; j < 4; ++j)
        {
          // a right angle is not acute, and one that is right to rounding is not to be chased for ever
          const double along = double3::dot(base[i], base[j]);
          const double cosine = along / (base[i].length() * base[j].length());
          if (cosine > 1.0e-12 && along > sharpest)
          {
            sharpest = along;
            first = i;
            second = j;
          }
        }
      }
      if (first == 4)
        break;

      for (size_t k = 0; k < 4; ++k)
      {
        if (k == first || k == second)
          continue;
        base[k] = base[k] + base[first];
      }
      base[first] = -1.0 * base[first];
    }

    obtuseCell = double3x3(base[0], base[1], base[2]);
    obtuseInverse = double3x3::inverse(obtuseCell);
    shorteners = {base[0],
                  base[1],
                  base[2],
                  base[0] + base[1],
                  base[0] + base[2],
                  base[1] + base[2],
                  base[0] + base[1] + base[2]};
    for (size_t k = 0; k < shorteners.size(); ++k)
      halfSquares[k] = 0.5 * double3::dot(shorteners[k], shorteners[k]);
  }

  /// The lattice image of `dr` (Cartesian, angstrom) that is shortest.
  double3 operator()(const double3 &dr) const
  {
    if (!hasVolume)
      return dr;

    // The image nearest in fractions of the obtuse superbase to begin with, which is the shortest outright
    // unless it lies out towards a corner of that cell, and then whichever of the seven vectors shortens it
    // most is taken off, until none of them does. Every step shortens it, so this ends.
    const double3 fractional = obtuseInverse * dr;
    double3 whole(std::round(fractional.x), std::round(fractional.y), std::round(fractional.z));
    double3 image = dr - obtuseCell * whole;

    static const int steps[7][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}};
    for (int step = 0; step < 64; ++step)
    {
      const double alongFirst = double3::dot(image, shorteners[0]);
      const double alongSecond = double3::dot(image, shorteners[1]);
      const double alongThird = double3::dot(image, shorteners[2]);
      const std::array<double, 7> along{alongFirst,
                                        alongSecond,
                                        alongThird,
                                        alongFirst + alongSecond,
                                        alongFirst + alongThird,
                                        alongSecond + alongThird,
                                        alongFirst + alongSecond + alongThird};

      // Taking a vector L off shortens the square of the image by 2 image.L - L.L, and adding it by the same
      // with the sign of image.L turned, so half the gain either way is |image.L| less half of L.L. One that
      // gains nothing to rounding is left: two images of one length are both the shortest.
      size_t best = shorteners.size();
      double mostGained = 0.0;
      for (size_t k = 0; k < shorteners.size(); ++k)
      {
        const double gained = std::fabs(along[k]) - halfSquares[k];
        if (gained > mostGained && gained > 1.0e-12 * halfSquares[k])
        {
          mostGained = gained;
          best = k;
        }
      }
      if (best == shorteners.size())
        break;

      const double direction = along[best] > 0.0 ? 1.0 : -1.0;
      whole = whole + direction * double3(double(steps[best][0]), double(steps[best][1]), double(steps[best][2]));
      image = dr - obtuseCell * whole;
    }
    return image;
  }
};

/// How far a point, in fractional coordinates of the unit cell, is in angstrom from the surface of the
/// nearest blocking pocket: negative inside one, and a large positive number when there are no pockets.
/// A pocket is a fractional position of the unit cell (xyz) with a radius in angstrom (w); it is a feature of
/// the framework and repeats with the unit cell. Ported from raspa3 blockingSphereDistance.
inline double SKBlockingPocketDistance(const double3 &unitCellFractional, const double3x3 &unitCell,
                                       const SKShortestImage &shortestImage,
                                       const std::vector<double4> &blockingPockets)
{
  double nearest = 1.0e10;
  for (const double4 &pocket : blockingPockets)
  {
    // The nearest copy of the sphere in angstrom, which in a skewed cell is not always the one nearest in
    // fractions: taking that one put a point inside a wide sphere outside it.
    const double3 dr = shortestImage(unitCell * (unitCellFractional - double3(pocket.x, pocket.y, pocket.z)));
    nearest = std::min(nearest, dr.length() - pocket.w);
  }
  return nearest;
}

/// The energy of a point that lies at signed distance `pocket` from the nearest blocking pocket, given what
/// the framework makes of it: inside a pocket the pocket's ramp, and no lower than the framework's own
/// energy. A sphere reaches into the walls round its pocket, and the foot of the ramp, nought at the sphere's
/// surface, written over the energy of an atom's core there left a rim of void inside the wall
/// (raspa3 applyBlockingSpheresToEnergy).
inline float SKBlockedEnergy(float frameworkEnergy, double pocket, double energyPerAngstrom, double ceiling)
{
  if (pocket < 0.0)
    return std::max(frameworkEnergy, static_cast<float>(std::min(-pocket * energyPerAngstrom, ceiling)));
  return frameworkEnergy;
}
