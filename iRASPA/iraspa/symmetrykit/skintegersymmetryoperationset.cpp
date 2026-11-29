#include <algorithm>
/********************************************************************************************************************
    iRASPA: GPU-accelated visualisation software for materials scientists
    Copyright (c) 2016-2021 David Dubbeldam, Sofia Calero, Thijs J.H. Vlugt.
    D.Dubbeldam@uva.nl            https://www.uva.nl/en/profile/d/u/d.dubbeldam/d.dubbeldam.html
    S.Calero@tue.nl               https://www.tue.nl/en/research/researchers/sofia-calero/
    t.j.h.vlugt@tudelft.nl        http://homepage.tudelft.nl/v9k6y

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
 ********************************************************************************************************************/

#include "skintegersymmetryoperationset.h"
#include "sksymmetrycell.h"
#include "skspacegroup.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <tuple>
#include <vector>

namespace
{
// The image of 'point' (shifted by whole cells along each axis) that lies in the asymmetric unit, if there is one.
// The unit may extend outside [0, 1) (141 settings do, e.g. z in [-1/2, 0]), so this image, not the point wrapped
// into the cell, is the representative. Closed bounds are widened by 'tolerance' so that round-off at a special
// position (-1e-17 for 0) does not put a whole orbit outside; open bounds stay exact.
std::optional<double> skCoordinateInsideAsymmetricRange(double point, std::pair<int, int> range, double tolerance)
{
  // the bounds are in units of 1/48; an odd value marks an open boundary one unit above the even bound it encodes
  // (49 is the open boundary at 48/48 = 1), so the parity is both the flag and an offset to strip
  const bool openLeft = range.first % 2 != 0;
  const bool openRight = range.second % 2 != 0;
  const double left = double(range.first - std::abs(range.first % 2)) / 48.0;
  const double right = double(range.second - std::abs(range.second % 2)) / 48.0;

  const auto inside = [&](double x)
  {
    const bool aboveLeft = openLeft ? left < x : left - tolerance <= x;
    const bool belowRight = openRight ? x < right : x <= right + tolerance;
    return aboveLeft && belowRight;
  };

  // a point already in the range is its own image: a unit wider than one cell (e.g. [-1/2, 1)) holds two images of
  // a point, and testing the shifted ones first moved points that needed no move
  if (inside(point)) return point;

  // the range may lie anywhere within [-1, 1], so the point is tested in all three of its images that can fall there
  const double centred = point - std::rint(point);
  for (const double shift : {0.0, 1.0, -1.0})
  {
    const double x = centred + shift;
    if (inside(x)) return x;
  }
  return std::nullopt;
}

std::optional<double3> skImageInsideAsymmetricUnit(const SKAsymmetricUnit &unit, double3 point, double tolerance = 1e-8)
{
  const std::optional<double> x = skCoordinateInsideAsymmetricRange(point.x, unit.a, tolerance);
  const std::optional<double> y = skCoordinateInsideAsymmetricRange(point.y, unit.b, tolerance);
  const std::optional<double> z = skCoordinateInsideAsymmetricRange(point.z, unit.c, tolerance);
  if (!x || !y || !z) return std::nullopt;
  return double3(*x, *y, *z);
}
} // namespace

SKIntegerSymmetryOperationSet::SKIntegerSymmetryOperationSet()
{

}

SKIntegerSymmetryOperationSet::SKIntegerSymmetryOperationSet(std::unordered_set<SKSeitzIntegerMatrix> operations)
{
  this->operations = operations;
  this->centring = Centring::primitive;
}

SKIntegerSymmetryOperationSet::SKIntegerSymmetryOperationSet(std::vector<SKSeitzIntegerMatrix> operations)
{
  this->operations = std::unordered_set<SKSeitzIntegerMatrix>(operations.begin(),operations.end());
}

SKIntegerSymmetryOperationSet SKIntegerSymmetryOperationSet::fullSeitzMatrices()
{
  // The operation set already holds the full group (see SKSpaceGroupSetting::fullSeitzMatrices).
  return *this;
}

std::vector<std::tuple<double3, int, double>>  SKIntegerSymmetryOperationSet::symmetrize(double3x3 lattice, const std::vector<std::tuple<double3, int, double>> &atoms, double symmetryPrecision = 1e-2)
{
  std::vector<std::tuple<double3, int, double>> symmetrizedAtoms{};
  symmetrizedAtoms.reserve(atoms.size());

  for(size_t i=0;i<atoms.size();i++)
  {
    SKRotationMatrix averageRotation = SKRotationMatrix::zero;
    double3 averageTranslation = double3(0.0,0.0,0.0);
    int count = 0;

    for(const SKSeitzIntegerMatrix& operation: this->operations)
    {
      double3 translation = double3(double(operation.translation.x)/24.0, double(operation.translation.y)/24.0, double(operation.translation.z)/24.0);
      double3 position = operation.rotation * std::get<0>(atoms[i]) + translation;

      if(SKSymmetryCell::isOverlap(position, std::get<0>(atoms[i]), lattice, symmetryPrecision))
      {
        averageRotation = averageRotation + operation.rotation;
        averageTranslation += translation - double3::rint(position - std::get<0>(atoms[i]));
        count = count + 1;
      }
    }

    if(count == 0)
    {
      // No operation (not even the identity) maps the atom onto itself: nothing to average.
      symmetrizedAtoms.push_back(atoms[i]);
      continue;
    }

    double3x3 averagedRotation = double3x3(averageRotation.int3x3) / double(count);
    double3 averagedTranslation = double3(double(averageTranslation.x), double(averageTranslation.y), double(averageTranslation.z)) / double(count);

    // wrapped into the cell: an atom at 0.9999 on a site at the origin is averaged to 1.0, outside [0, 1)
    std::tuple<double3, int, double> symmetrizedAtom = std::make_tuple(double3::fract(averagedRotation * std::get<0>(atoms[i]) + averagedTranslation), std::get<1>(atoms[i]), std::get<2>(atoms[i]));
    symmetrizedAtoms.push_back(symmetrizedAtom);
  }

  return symmetrizedAtoms;
}

std::vector<std::tuple<double3, int, double>> SKIntegerSymmetryOperationSet::asymmetricAtoms(int HallNumber, const std::vector<std::tuple<double3, int, double>> &atoms, double3x3 lattice, bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  (void)allowPartialOccupancies;

  std::vector<std::tuple<double3,int,double,int>> atomData{};
  std::transform(atoms.begin(), atoms.end(), std::back_inserter(atomData),
            [](const std::tuple<double3, int, double> &atom) {return std::make_tuple(std::get<0>(atom),std::get<1>(atom),std::get<2>(atom),-1);});

  if(atoms.empty()) return {};

  std::vector<std::tuple<double3, int, double>> asymmetricAtoms = {};

  // the images of an atom under the operations, the same whichever asymmetric atom they are compared with
  std::vector<double3> orbit;
  orbit.reserve(this->operations.size());

  // loop over all atoms. An atom is tagged when it is reached and never before, so the loop runs on from a new
  // asymmetric atom; it used to start over from the first atom, to skip past all the tagged ones again.
  for(size_t i=0;i<atoms.size();i++)
  {
    orbit.clear();
    for(const SKSeitzIntegerMatrix& operation: this->operations)
    {
      orbit.push_back(operation.rotation * std::get<0>(atomData[i]) + double3(double(operation.translation.x)/24.0, double(operation.translation.y)/24.0, double(operation.translation.z)/24.0));
    }

    // loop over all current asymmetric atoms, and see if one of the symmetry-copies matches with an asymmetric atom
    for(size_t j=0;j<asymmetricAtoms.size();j++)
    {
      // an atom is a copy of an asymmetric atom only when the types agree. Partial occupancies let the symmetry
      // search treat a site shared by several elements as one site, but each element on it still needs its own
      // representative, or the others vanish from the asymmetric unit
      if(std::get<1>(atomData[i]) == std::get<1>(asymmetricAtoms[j]))
      {
        for(const double3& position: orbit)
        {
          if(SKSymmetryCell::isOverlap(position, std::get<0>(asymmetricAtoms[j]), lattice, symmetryPrecision))
          {
            // overlap and of the same type: the atom is therefore a copy of the asymmetric atom 'j'
            std::get<3>(atomData[i]) = static_cast<int>(j);
            break;
          }
        }
      }
      // tagged: the remaining asymmetric atoms are not to retag it
      if(std::get<3>(atomData[i]) != -1) break;
    }

    // not typed yet
    if(std::get<3>(atomData[i]) == -1)
    {
      asymmetricAtoms.push_back(std::make_tuple(std::get<0>(atomData[i]), std::get<1>(atomData[i]), std::get<2>(atomData[i])));
      std::get<3>(atomData[i]) = static_cast<int>(asymmetricAtoms.size() - 1);
    }
  }

  // move each representative to the image of its orbit that lies in the asymmetric unit of the setting
  // (a Hall number past the table has no unit to move into: the representatives stay where they are)
  if(HallNumber < 0 || static_cast<size_t>(HallNumber) >= SKSpaceGroupDataBase::spaceGroupData.size())
  {
    return asymmetricAtoms;
  }
  const SKAsymmetricUnit asymmetricUnit = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)].asymmetricUnit();

  for(size_t i=0;i<asymmetricAtoms.size();i++)
  {
    for(const SKSeitzIntegerMatrix& operation: operations)
    {
      double3 position = operation.rotation * std::get<0>(asymmetricAtoms[i]) + double3(double(operation.translation.x)/24.0, double(operation.translation.y)/24.0, double(operation.translation.z)/24.0);

      // the image inside the unit itself: wrapping it into [0, 1) moved it back out for the units that extend
      // beyond the cell
      if(const std::optional<double3> image = skImageInsideAsymmetricUnit(asymmetricUnit, position))
      {
        std::get<0>(asymmetricAtoms[i]) = *image;
        break;
      }
    }
  }

  return asymmetricAtoms;
}
