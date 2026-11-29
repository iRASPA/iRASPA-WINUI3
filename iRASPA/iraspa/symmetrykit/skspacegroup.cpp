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

#include "skspacegroup.h"
#include "rkstring.h"
#include "sksymmetrycell.h"
#include "skseitzmatrix.h"
#include <iostream>
#include "skpointgroup.h"
#include "skintegerchangeofbasis.h"
#include <assert.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
inline std::string simplified(const std::string &a)
{
  return RKString(a).simplified().utf8();
}

inline std::string toLower(const std::string &a)
{
  return RKString(a).toLower().utf8();
}

inline void eraseSpaces(std::string &s)
{
  s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
}
} // namespace

SKSpaceGroup::SKSpaceGroup(int HallNumber)
{
  // the table holds the settings 1..530 (and a placeholder at 0); anything beyond used to be read past its end
  if (HallNumber < 0 || static_cast<size_t>(HallNumber) >= SKSpaceGroupDataBase::spaceGroupData.size())
  {
    throw std::out_of_range("Hall number " + std::to_string(HallNumber) + " is out of range (the settings are numbered 1 to " +
                            std::to_string(SKSpaceGroupDataBase::spaceGroupData.size() - 1) + ")");
  }
  _spaceGroupSetting = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)];
}

bool SKSpaceGroup::matchSpacegroup(RKString spaceSearchGroupStringRK, RKString storedSpaceGroupStringRK)
{
  const std::string &spaceSearchGroupString = spaceSearchGroupStringRK.utf8();
  const std::string &storedSpaceGroupString = storedSpaceGroupStringRK.utf8();
  if (storedSpaceGroupString == spaceSearchGroupString)
  {
    return true;
  }

  if ("'" + storedSpaceGroupString + "'" == spaceSearchGroupString)
  {
    return true;
  }

  if ("\"" + storedSpaceGroupString + "\"" == spaceSearchGroupString)
  {
    return true;
  }
  return false;
}

namespace
{
// whether 'qualifier' (lower case, as "ba-c", "2" or "r") names this setting: its axis qualifier, or its origin
// choice (stored as the number 1 or 2) or axes ('H' or 'R')
bool settingHasQualifier(const SKSpaceGroupSetting& setting, const std::string& qualifier)
{
  if (toLower(setting.qualifier().utf8()) == qualifier) return true;
  const char ext = setting.extension();
  if (ext == 0) return false;
  const std::string extQualifier =
      (ext > 0 && ext < 10) ? std::to_string(static_cast<int>(ext))
                            : std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(ext))));
  return extQualifier == qualifier;
}

// splits a trailing ":qualifier" off a (lower-case, simplified) symbol; a quoted symbol closes after the qualifier
std::string splitQualifier(std::string& symbol)
{
  std::string qualifier{};
  if (const size_t colon = symbol.rfind(':'); colon != std::string::npos)
  {
    qualifier = simplified(symbol.substr(colon + 1));
    symbol = simplified(symbol.substr(0, colon));
    if (!qualifier.empty() && (qualifier.back() == '\'' || qualifier.back() == '"') && !symbol.empty() &&
        symbol.front() == qualifier.back())
    {
      symbol.push_back(qualifier.back());
      qualifier.pop_back();
      qualifier = simplified(qualifier);
    }
  }
  return qualifier;
}
}  // namespace

std::optional<int> SKSpaceGroup::HallNumber(RKString inputString)
{
  const std::string string = inputString.utf8();
  // Three pairs of origin-choice-1 settings of group 68 (C c c a / C c c b, A b a a / A c a a, B b c b / B b a b)
  // share a Hall symbol, their operations being identical; the bare symbol gives the first of a pair, and a
  // setting qualifier after a colon ("C 2 2 -1ac :ba-c") selects the other, as for the Hermann-Mauguin symbols.
  std::string spaceSearchGroupString = toLower(simplified(string));
  const std::string qualifier = splitQualifier(spaceSearchGroupString);
  std::string spaceStrippedSearchString = spaceSearchGroupString;
  eraseSpaces(spaceStrippedSearchString);

  // Every symbol is compared as written before any is compared with its spaces removed: the stripped forms collide
  // (" P 3 2" of P 3 1 2 and " P 32" of P 3_2 both become "p32"), so a stripped match of an earlier setting must not
  // pre-empt an exact match of a later one. The stripped pass serves symbols written like "P21/c".
  for (const bool stripped : {false, true})
  {
    // entry 0 is the placeholder "unknown", which has no operations: matched, it expanded every atom to none
    for (int i = 1; i <= 530; i++)
    {
      const SKSpaceGroupSetting& setting = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(i)];
      if (!qualifier.empty() && !settingHasQualifier(setting, qualifier)) continue;
      std::string storedSpaceGroupString = toLower(simplified(setting.HallString().utf8()));
      if (stripped) eraseSpaces(storedSpaceGroupString);
      if (SKSpaceGroup::matchSpacegroup(stripped ? spaceStrippedSearchString : spaceSearchGroupString,
                                        storedSpaceGroupString))
      {
        return i;
      }
    }
  }

  return std::nullopt;
}

std::optional<int> SKSpaceGroup::HallNumberFromHMString(RKString inputString)
{
  const std::string string = inputString.utf8();
  // The symbol may carry a setting qualifier after a colon, as in "F d -3 m :2" or "R -3 m :R"; several settings
  // share a bare symbol (the two origin choices, the hexagonal and rhombohedral axes, the axis permutations), so
  // the qualifier selects among them and, without one, the standard setting is preferred. The qualifier used to be
  // ignored, which made such symbols unreadable and left the alternative settings unreachable.
  std::string spaceSearchGroupString = toLower(simplified(string));
  const std::string qualifier = splitQualifier(spaceSearchGroupString);
  std::string spaceStrippedSearchString = spaceSearchGroupString;
  eraseSpaces(spaceStrippedSearchString);

  // Two passes, as in HallNumber: the symbols as written first, and only when none matches, with the spaces removed
  // (the stripped forms collide, "P 3 1 2" and "P 31 1 2" both becoming "p312")
  for (const bool stripped : {false, true})
  {
    std::optional<int> firstMatch{};
    // entry 0 is the placeholder "unknown", which has no operations: matched, it expanded every atom to none
    for (int i = 1; i <= 530; i++)
    {
      const SKSpaceGroupSetting& setting = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(i)];
      std::string storedSpaceGroupString = toLower(simplified(setting.HMString().utf8()));

      bool matches = false;
      if (!stripped)
      {
        matches = SKSpaceGroup::matchSpacegroup(spaceSearchGroupString, storedSpaceGroupString);
        if (!matches && setting.qualifier() == "H")
        {
          matches = SKSpaceGroup::matchSpacegroup(spaceSearchGroupString, storedSpaceGroupString.replace(0, 1, "h"));
        }
      }
      else
      {
        // the symbol with its spaces removed, as "Fm-3m" is written (see HallNumber)
        eraseSpaces(storedSpaceGroupString);
        matches = SKSpaceGroup::matchSpacegroup(spaceStrippedSearchString, storedSpaceGroupString);
        // the H-prefixed symbol of the hexagonal-axes setting, as in the pass above: "H-3m" was not read while
        // "H -3 m" was
        if (!matches && setting.qualifier() == "H")
        {
          matches =
              SKSpaceGroup::matchSpacegroup(spaceStrippedSearchString, storedSpaceGroupString.replace(0, 1, "h"));
        }
      }
      if (!matches) continue;

      if (!qualifier.empty())
      {
        if (settingHasQualifier(setting, qualifier)) return i;
        continue;
      }
      if (setting.standardSetting()) return i;
      if (!firstMatch) firstMatch = i;
    }
    if (firstMatch) return firstMatch;
  }

  return std::nullopt;
}

std::optional<int> SKSpaceGroup::HallNumberFromSpaceGroupNumber(int number)
{
  if (number > 0 && number <= 230)
  {
    std::vector<int> hall_numbers = SKSpaceGroupDataBase::spaceGroupHallData[number];
    if (hall_numbers.size() > 0)
    {
      return hall_numbers.front();
    }
  }
  return std::nullopt;
}

std::vector<double3> SKSpaceGroup::listOfSymmetricPositions(double3 pos)
{
  std::unordered_set<SKSeitzIntegerMatrix> seitzMatrices =
      _spaceGroupSetting.fullSeitzMatrices().operations;
  size_t m = seitzMatrices.size();

  std::vector<double3> positions = std::vector<double3>{};
  positions.reserve(m);

  for (const SKSeitzIntegerMatrix& elem : seitzMatrices)
  {
    positions.push_back(elem * pos);
  }
  return positions;
}

std::vector<RKString> SKSpaceGroup::latticeTranslationStrings(int HallNumber)
{
  std::vector<RKString> latticeStrings{"", "", "", ""};

  SKSpaceGroupSetting setting = SKSpaceGroup(HallNumber).spaceGroupSetting();  // range-checked
  // the translations and the inversion centre are stored in units of 1/24 of the cell
  std::vector<int3> latticeVectors = setting.latticeTranslations();

  size_t index = 0;
  for (int3 latticeVector : latticeVectors)
  {
    int3 gcd = int3::greatestCommonDivisor(latticeVector, 24);
    std::string latticeStringX =
        latticeVector.x == 0 ? "0" : std::to_string(latticeVector.x / gcd.x) + "/" + std::to_string(24 / gcd.x);
    std::string latticeStringY =
        latticeVector.y == 0 ? "0" : std::to_string(latticeVector.y / gcd.y) + "/" + std::to_string(24 / gcd.y);
    std::string latticeStringZ =
        latticeVector.z == 0 ? "0" : std::to_string(latticeVector.z / gcd.z) + "/" + std::to_string(24 / gcd.z);
    latticeStrings[index] = RKString("(" + latticeStringX + "," + latticeStringY + "," + latticeStringZ + ")");
    index++;
  }

  return latticeStrings;
}

RKString SKSpaceGroup::inversionCenterString(int HallNumber)
{
  SKSpaceGroupSetting setting = SKSpaceGroup(HallNumber).spaceGroupSetting();  // range-checked
  int3 inversionCenter = setting.inversionCenter();
  int3 gcd = int3::greatestCommonDivisor(inversionCenter, 24);
  std::string latticeStringX =
      inversionCenter.x == 0 ? "0" : std::to_string(inversionCenter.x / gcd.x) + "/" + std::to_string(24 / gcd.x);
  std::string latticeStringY =
      inversionCenter.y == 0 ? "0" : std::to_string(inversionCenter.y / gcd.y) + "/" + std::to_string(24 / gcd.y);
  std::string latticeStringZ =
      inversionCenter.z == 0 ? "0" : std::to_string(inversionCenter.z / gcd.z) + "/" + std::to_string(24 / gcd.z);
  return RKString("(" + latticeStringX + "," + latticeStringY + "," + latticeStringZ + ")");
}

SKSymmetryOperationSet SKSpaceGroup::findSpaceGroupSymmetry(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& reducedAtoms,
    const std::vector<std::tuple<double3, int, double>>& atoms, SKPointSymmetrySet latticeSymmetries,
    bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  std::vector<SKSeitzMatrix> spaceGroupSymmetries{};

  for (const SKRotationMatrix& rotationMatrix : latticeSymmetries.rotations())
  {
    std::vector<double3> translations = SKSymmetryCell::primitiveTranslationVectors(
        unitCell, reducedAtoms, atoms, rotationMatrix, allowPartialOccupancies, symmetryPrecision);

    for (const double3& translation : translations)
    {
      SKSeitzMatrix matrix = SKSeitzMatrix(rotationMatrix, translation);

      // avoid duplicate Seitz-matrices: the same rotation with a translation within the precision, as a distance.
      // The translations are accepted within that distance, so two of one operation can be that far apart; the
      // fixed fractional tolerance of the equality operator is a different distance in every cell, which kept
      // both in a small cell (two identities, and no point group) and merged the centring translations of a
      // large one with the identity
      const auto sameOperation = [&](const SKSeitzMatrix& other)
      {
        if (!(other.rotation == matrix.rotation)) return false;
        double3 dr = other.translation - matrix.translation;
        dr = dr - double3::rint(dr);
        return (unitCell * dr).length_squared() < symmetryPrecision * symmetryPrecision;
      };
      if (std::none_of(spaceGroupSymmetries.begin(), spaceGroupSymmetries.end(), sameOperation))
      {
        spaceGroupSymmetries.push_back(matrix);
      }
    }
  }
  return SKSymmetryOperationSet(spaceGroupSymmetries);
}

std::optional<SKSpaceGroup::FoundPrimitiveCellInfo> SKSpaceGroup::SKFindPrimitive(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  std::optional<FoundSpaceGroupInfo> foundSpaceGroup =
      findSpaceGroup(unitCell, atoms, allowPartialOccupancies, symmetryPrecision);
  if (foundSpaceGroup)
  {
    const auto& [HallNumber, origin, cell, changeOfBasis, transformationMatrix, rotationMatrix, atoms1, asymemtricAtoms,
                 foundPrecision] = *foundSpaceGroup;

    SKSpaceGroup spaceGroup = SKSpaceGroup(HallNumber);
    Centring centring = spaceGroup.spaceGroupSetting().centring();

    double3x3 transformation = double3x3::identity();
    switch (centring)
    {
      case Centring::primitive:
        transformation = double3x3::identity();
        break;
      case Centring::body:
        transformation = SKTransformationMatrix::bodyCenteredToPrimitive;
        break;
      case Centring::face:
        transformation = SKTransformationMatrix::faceCenteredToPrimitive;
        break;
      case Centring::a_face:
        transformation = SKTransformationMatrix::ACenteredToPrimitive;
        break;
      case Centring::b_face:
        transformation = SKTransformationMatrix::BCenteredToPrimitive;
        break;
      case Centring::c_face:
        transformation = SKTransformationMatrix::CCenteredToPrimitive;
        break;
      case Centring::r:
        transformation = SKTransformationMatrix::rhombohedralToPrimitive;
        break;
      case Centring::h:
        transformation = SKTransformationMatrix::hexagonalToPrimitive;
        break;
      default:
        transformation = double3x3::identity();
        break;
    }

    double3x3 primitiveUnitCell = cell.unitCell() * transformation;

    SKSymmetryCell primitiveCell = SKSymmetryCell::createFromUnitCell(primitiveUnitCell);

    // at the precision the group was found at: the requested one merged atoms that the shrunken search had kept
    // apart
    std::vector<std::tuple<double3, int, double>> positionInPrimitiveCell =
        SKSymmetryCell::trim(atoms1, cell.unitCell(), primitiveUnitCell, allowPartialOccupancies, foundPrecision);

    return SKSpaceGroup::FoundPrimitiveCellInfo{primitiveCell, positionInPrimitiveCell};
  }

  return std::nullopt;
}

// The search at the requested precision and, when that finds no consistent group, at a precision shrunk by five
// percent at a time, up to thirty times, as spglib does. Coordinates whose errors are around the precision give some
// rotations a translation and others none; the operations then do not close into a group, match no setting, and the
// search came back with nothing. At a smaller precision the doubtful operations drop out and the group the structure
// does support is found, at worst P 1. The result carries the precision it was found at.
std::optional<SKSpaceGroup::FoundSpaceGroupInfo> SKSpaceGroup::findSpaceGroup(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  double precision = symmetryPrecision;
  for (int attempt = 0; attempt < 30; ++attempt, precision *= 0.95)
  {
    if (std::optional<FoundSpaceGroupInfo> found =
            findSpaceGroupAtPrecision(unitCell, atoms, allowPartialOccupancies, precision))
    {
      return found;
    }
  }
  return std::nullopt;
}

std::optional<SKSpaceGroup::FoundSpaceGroupInfo> SKSpaceGroup::findSpaceGroupAtPrecision(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision)
{
  // without atoms there is no least-occurring atom type to start from
  if (atoms.empty()) return std::nullopt;

  std::vector<std::tuple<double3, int, double>> reducedAtoms{};

  if (allowPartialOccupancies)
  {
    reducedAtoms = atoms;
  }
  else
  {
    std::map<int, int> histogram{};
    for (const std::tuple<double3, int, double>& atom : atoms)
    {
      histogram[std::get<1>(atom)] = histogram[std::get<1>(atom)] + 1;
    }
    std::map<int, int>::iterator index = std::min_element(
        histogram.begin(), histogram.end(), [](const auto& l, const auto& r) { return l.second < r.second; });
    int leastOccurringAtomType = index->first;

    std::copy_if(atoms.begin(), atoms.end(), std::back_inserter(reducedAtoms),
                 [leastOccurringAtomType](std::tuple<double3, int, double> a)
                 { return std::get<1>(a) == leastOccurringAtomType; });
  }

  double3x3 smallestUnitCell = SKSymmetryCell::findSmallestPrimitiveCell(reducedAtoms, atoms, unitCell,
                                                                         allowPartialOccupancies, symmetryPrecision);

  std::optional<double3x3> primitiveDelaunayUnitCell =
      SKSymmetryCell::computeDelaunayReducedCell(smallestUnitCell, symmetryPrecision);

  if (primitiveDelaunayUnitCell.has_value())
  {
    SKPointSymmetrySet latticeSymmetries =
        SKSymmetryCell::findLatticeSymmetry(primitiveDelaunayUnitCell.value(), symmetryPrecision);

    std::vector<std::tuple<double3, int, double>> positionInPrimitiveCell =
        SKSymmetryCell::trim(atoms, unitCell, primitiveDelaunayUnitCell.value(), allowPartialOccupancies, symmetryPrecision);

    SKSymmetryOperationSet spaceGroupSymmetries = SKSpaceGroup::findSpaceGroupSymmetry(
        primitiveDelaunayUnitCell.value(), positionInPrimitiveCell, positionInPrimitiveCell, latticeSymmetries,
        allowPartialOccupancies, symmetryPrecision);

    SKPointSymmetrySet pointSymmetry = SKPointSymmetrySet(spaceGroupSymmetries.rotations());

    std::optional<SKPointGroup> pointGroup = SKPointGroup::fromPointSymmetry(pointSymmetry);

    if (pointGroup)
    {
      // Use the axes directions of the Laue group-specific symmetry as a new basis
      std::optional<SKTransformationMatrix> Mprime = pointGroup->constructAxes(spaceGroupSymmetries.properRotations());

      if (Mprime)
      {
        // adjustment of (M',0) to (M,0) for certain combination of Laue and centring types
        switch (pointGroup->laue())
        {
          case Laue::laue_1:
          {
            // change the basis to the Niggli cell. The reduction's change of basis is relative to the cell it was
            // given, M', so it composes with M' (which is the identity for this Laue class, so the assignment that
            // replaced M' happened to be right)
            std::optional<std::pair<SKSymmetryCell, SKTransformationMatrix>> symmetryCell =
                SKSymmetryCell::createFromUnitCell(primitiveDelaunayUnitCell.value() * Mprime.value())
                    .computeReducedNiggliCellAndChangeOfBasisMatrix();
            if (!symmetryCell)
            {
              return std::nullopt;
            }
            Mprime = *Mprime * std::get<1>(*symmetryCell);
            break;
          }
          case Laue::laue_2m:
          {
            // Change the basis for this monoclinic centrosymmetric point group using Delaunay reduction in
            // 2D (algorithm of Atsushi Togo used) The unique axis is chosen as b, choose shortest a, c
            // lattice vectors
            // (|a| < |c|)
            std::optional<double3x3> computedDelaunayReducedCell2D = SKSymmetryCell::computeDelaunayReducedCell2D(
                primitiveDelaunayUnitCell.value() * Mprime.value(), symmetryPrecision);
            if (!computedDelaunayReducedCell2D)
            {
              return std::nullopt;
            }
            double3x3 temp = primitiveDelaunayUnitCell->inverse() * *computedDelaunayReducedCell2D;
            Mprime = SKTransformationMatrix(temp.toInt3x3());
            break;
          }
          default:
            break;
        }

        Centring centering = pointGroup->computeCentering(*Mprime);

        SKTransformationMatrix correctedBasis = pointGroup->computeBasisCorrection(*Mprime, centering);

        double3x3 primitiveLattice = primitiveDelaunayUnitCell.value() * correctedBasis;

        // transform the symmetries (rotation and translation) from the primtive cell to the conventional cell
        // the centering is used to add the additional translations
        SKSymmetryOperationSet symmetryInConventionalCell =
            spaceGroupSymmetries.changedBasis(correctedBasis).addingCenteringOperations(centering);

        for (int i = 1; i <= 230; i++)
        {
          int HallNumber = SKSpaceGroupDataBase::spaceGroupHallData[static_cast<size_t>(i)].front();
          if (SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)].pointGroupNumber() == pointGroup->number())
          {
            std::optional<std::pair<double3, SKRotationalChangeOfBasis>> foundSpaceGroup =
                SKSpaceGroup::matchSpaceGroup(HallNumber, primitiveLattice, centering,
                                              symmetryInConventionalCell.operations, symmetryPrecision);
            if (foundSpaceGroup)
            {
              double3 origin = std::get<0>(*foundSpaceGroup);
              SKRotationalChangeOfBasis changeOfBasis = std::get<1>(*foundSpaceGroup);
              double3x3 conventionalBravaisLattice = primitiveLattice * changeOfBasis.inverseRotationMatrix;

              double3x3 transformationMatrix = conventionalBravaisLattice.inverse() * unitCell;

              const SKSpaceGroup spaceGroup = SKSpaceGroup(HallNumber);

              SKIntegerSymmetryOperationSet dataBaseSpaceGroupSymmetries =
                  spaceGroup.spaceGroupSetting().fullSeitzMatrices();

              double3x3 transform = conventionalBravaisLattice.inverse() * primitiveDelaunayUnitCell.value();

              std::vector<std::tuple<double3, int, double>> atomsInConventionalCell{};
              std::transform(positionInPrimitiveCell.begin(), positionInPrimitiveCell.end(),
                             std::back_inserter(atomsInConventionalCell),
                             [transform, origin](const std::tuple<double3, int, double>& tuple)
                             {
                               return std::make_tuple(double3::fract(transform * std::get<0>(tuple) + origin),
                                                      std::get<1>(tuple), std::get<2>(tuple));
                             });

              std::vector<std::tuple<double3, int, double>> symmetrizedAtomsInConventionalCell =
                  dataBaseSpaceGroupSymmetries.symmetrize(conventionalBravaisLattice, atomsInConventionalCell,
                                                          symmetryPrecision);

              std::vector<std::tuple<double3, int, double>> asymmetricAtoms =
                  dataBaseSpaceGroupSymmetries.asymmetricAtoms(
                      HallNumber, symmetrizedAtomsInConventionalCell,
                      conventionalBravaisLattice, allowPartialOccupancies, symmetryPrecision);

              SKSymmetryCell temp = SKSymmetryCell::createFromUnitCell(conventionalBravaisLattice);
              SKSymmetryCell cell = temp.idealized(spaceGroup.spaceGroupSetting().pointGroupNumber(),
                                                   spaceGroup.spaceGroupSetting().qualifier());
              double3x3 rotationMatrix = conventionalBravaisLattice * cell.unitCell().inverse();

              // must be a rigid rotation
              // assert((rotationMatrix.determinant() - 1.0) < 1e-5);

              return SKSpaceGroup::FoundSpaceGroupInfo{HallNumber,
                                                       origin,
                                                       cell,
                                                       changeOfBasis,
                                                       transformationMatrix,
                                                       rotationMatrix,
                                                       symmetrizedAtomsInConventionalCell,
                                                       asymmetricAtoms,
                                                       symmetryPrecision};
            }
          }
        }

        // special cases
        // Gross-Kunstleve: special case Pa-3 (205) hallSymbol 501
        int HallNumber = SKSpaceGroupDataBase::spaceGroupHallData[205].front();
        if (SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)].pointGroupNumber() == pointGroup->number())
        {
          std::optional<double3> originShift =
              getOriginShift(HallNumber, centering,
                             SKRotationalChangeOfBasis(SKRotationMatrix(int3(0, 0, 1), int3(0, -1, 0), int3(1, 0, 0))),
                             symmetryInConventionalCell.operations, primitiveLattice, symmetryPrecision);
          if (originShift)
          {
            double3 origin = *originShift;
            SKRotationalChangeOfBasis changeOfBasis =
                SKRotationalChangeOfBasis(SKRotationMatrix(int3(0, 0, 1), int3(0, -1, 0), int3(1, 0, 0)));
            double3x3 conventionalBravaisLattice = primitiveLattice * changeOfBasis.inverseRotationMatrix;

            double3x3 transformationMatrix = conventionalBravaisLattice.inverse() * unitCell;

            SKSpaceGroup spaceGroup = SKSpaceGroup(HallNumber);

            SKIntegerSymmetryOperationSet dataBaseSpaceGroupSymmetries =
                spaceGroup.spaceGroupSetting().fullSeitzMatrices();

            double3x3 transform = conventionalBravaisLattice.inverse() * primitiveDelaunayUnitCell.value();

            std::vector<std::tuple<double3, int, double>> atomsInConventionalCell{};
            std::transform(positionInPrimitiveCell.begin(), positionInPrimitiveCell.end(),
                           std::back_inserter(atomsInConventionalCell),
                           [transform, origin](const std::tuple<double3, int, double>& tuple)
                           {
                             return std::make_tuple(double3::fract(transform * std::get<0>(tuple) + origin),
                                                    std::get<1>(tuple), std::get<2>(tuple));
                           });

            std::vector<std::tuple<double3, int, double>> symmetrizedAtomsInConventionalCell =
                dataBaseSpaceGroupSymmetries.symmetrize(conventionalBravaisLattice, atomsInConventionalCell,
                                                        symmetryPrecision);

            std::vector<std::tuple<double3, int, double>> asymmetricAtoms =
                dataBaseSpaceGroupSymmetries.asymmetricAtoms(
                    HallNumber, symmetrizedAtomsInConventionalCell,
                    conventionalBravaisLattice, allowPartialOccupancies, symmetryPrecision);

            SKSymmetryCell temp = SKSymmetryCell::createFromUnitCell(conventionalBravaisLattice);
            SKSymmetryCell cell = temp.idealized(spaceGroup.spaceGroupSetting().pointGroupNumber(),
                                                 spaceGroup.spaceGroupSetting().qualifier());
            double3x3 rotationMatrix = conventionalBravaisLattice * cell.unitCell().inverse();

            // must be a rigid rotation
            // assert((rotationMatrix.determinant() - 1.0) < 1e-5);

            return SKSpaceGroup::FoundSpaceGroupInfo{HallNumber,
                                                     origin,
                                                     cell,
                                                     changeOfBasis,
                                                     transformationMatrix,
                                                     rotationMatrix,
                                                     symmetrizedAtomsInConventionalCell,
                                                     asymmetricAtoms,
                                                     symmetryPrecision};
          }
        }
      }
    }
  }
  return std::nullopt;
}

std::optional<SKSpaceGroup::FoundNiggliCellInfo> SKSpaceGroup::findNiggliCell(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  // without atoms there is no least-occurring atom type to start from
  if (atoms.empty()) return std::nullopt;

  std::vector<std::tuple<double3, int, double>> reducedAtoms{};

  int leastOccurringAtomType{};
  if (allowPartialOccupancies)
  {
    reducedAtoms = atoms;
  }
  else
  {
    std::map<int, int> histogram{};
    for (const std::tuple<double3, int, double>& atom : atoms)
    {
      histogram[std::get<1>(atom)] = histogram[std::get<1>(atom)] + 1;
    }
    std::map<int, int>::iterator index = std::min_element(
        histogram.begin(), histogram.end(), [](const auto& l, const auto& r) { return l.second < r.second; });
    leastOccurringAtomType = index->first;

    std::copy_if(atoms.begin(), atoms.end(), std::back_inserter(reducedAtoms),
                 [leastOccurringAtomType](std::tuple<double3, int, double> a)
                 { return std::get<1>(a) == leastOccurringAtomType; });
  }

  double3x3 smallestUnitCell = SKSymmetryCell::findSmallestPrimitiveCell(reducedAtoms, atoms, unitCell,
                                                                         allowPartialOccupancies, symmetryPrecision);

  std::optional<double3x3> primitiveDelaunayUnitCell =
      SKSymmetryCell::computeDelaunayReducedCell(smallestUnitCell, symmetryPrecision);

  if (primitiveDelaunayUnitCell)
  {
    std::vector<std::tuple<double3, int, double>> positionInPrimitiveDelaunayCell =
        SKSymmetryCell::trim(atoms, unitCell, *primitiveDelaunayUnitCell, allowPartialOccupancies, symmetryPrecision);

    std::optional<std::pair<SKSymmetryCell, SKTransformationMatrix>> NiggliSymmetryCell =
        SKSymmetryCell::createFromUnitCell(*primitiveDelaunayUnitCell).computeReducedNiggliCellAndChangeOfBasisMatrix();

    if (NiggliSymmetryCell)
    {
      double3x3 NiggliUnitCell = std::get<0>(*NiggliSymmetryCell).unitCell();
      SKTransformationMatrix changeOfBasis = std::get<1>(*NiggliSymmetryCell);

      std::vector<std::tuple<double3, int, double>> positionInNiggliCell{};
      std::transform(positionInPrimitiveDelaunayCell.begin(), positionInPrimitiveDelaunayCell.end(),
                     std::back_inserter(positionInNiggliCell),
                     [changeOfBasis](const std::tuple<double3, int, double>& tuple)
                     {
                       return std::make_tuple(double3x3(changeOfBasis.transformation).inverse() * std::get<0>(tuple),
                                              std::get<1>(tuple), std::get<2>(tuple));
                     });

      // Identify the space group of the Niggli cell with the procedure of findSpaceGroup: point group, conventional
      // basis, centring translations, origin shift. Matching the operations of the primitive Niggli cell directly
      // against the settings, with the identity basis and a primitive centring, could reach none of the 112 centred
      // groups and missed a primitive group whenever the Niggli order put its principal axis along a or b.
      const std::optional<FoundSpaceGroupInfo> found =
          findSpaceGroup(NiggliUnitCell, positionInNiggliCell, allowPartialOccupancies, symmetryPrecision);
      if (found)
      {
        return SKSpaceGroup::FoundNiggliCellInfo{found->HallNumber, found->cell, found->asymmetricAtoms};
      }
    }
  }
  return std::nullopt;
}

// the point group at the requested precision, or at a shrunken one when the rotations found match no point group
// (see findSpaceGroup)
std::optional<SKPointGroup> SKSpaceGroup::findPointGroup(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision = 1e-2)
{
  double precision = symmetryPrecision;
  for (int attempt = 0; attempt < 30; ++attempt, precision *= 0.95)
  {
    if (std::optional<SKPointGroup> found =
            findPointGroupAtPrecision(unitCell, atoms, allowPartialOccupancies, precision))
    {
      return found;
    }
  }
  return std::nullopt;
}

std::optional<SKPointGroup> SKSpaceGroup::findPointGroupAtPrecision(
    double3x3 unitCell, const std::vector<std::tuple<double3, int, double>>& atoms,
    bool allowPartialOccupancies, double symmetryPrecision)
{
  // without atoms there is no least-occurring atom type to start from
  if (atoms.empty()) return std::nullopt;

  std::vector<std::tuple<double3, int, double>> reducedAtoms{};

  if (allowPartialOccupancies)
  {
    reducedAtoms = atoms;
  }
  else
  {
    std::map<int, int> histogram{};
    for (const std::tuple<double3, int, double>& atom : atoms)
    {
      histogram[std::get<1>(atom)] = histogram[std::get<1>(atom)] + 1;
    }
    std::map<int, int>::iterator index = std::min_element(
        histogram.begin(), histogram.end(), [](const auto& l, const auto& r) { return l.second < r.second; });
    int leastOccurringAtomType = index->first;

    std::copy_if(atoms.begin(), atoms.end(), std::back_inserter(reducedAtoms),
                 [leastOccurringAtomType](std::tuple<double3, int, double> a)
                 { return std::get<1>(a) == leastOccurringAtomType; });
  }
  double3x3 smallestUnitCell = SKSymmetryCell::findSmallestPrimitiveCell(reducedAtoms, atoms, unitCell,
                                                                         allowPartialOccupancies, symmetryPrecision);

  std::optional<double3x3> primitiveDelaunayUnitCell =
      SKSymmetryCell::computeDelaunayReducedCell(smallestUnitCell, symmetryPrecision);

  if (primitiveDelaunayUnitCell)
  {
    SKPointSymmetrySet latticeSymmetries =
        SKSymmetryCell::findLatticeSymmetry(primitiveDelaunayUnitCell.value(), symmetryPrecision);

    std::vector<std::tuple<double3, int, double>> positionInPrimitiveCell =
        SKSymmetryCell::trim(atoms, unitCell, primitiveDelaunayUnitCell.value(), allowPartialOccupancies, symmetryPrecision);

    SKSymmetryOperationSet spaceGroupSymmetries = SKSpaceGroup::findSpaceGroupSymmetry(
        primitiveDelaunayUnitCell.value(), positionInPrimitiveCell, positionInPrimitiveCell, latticeSymmetries,
        allowPartialOccupancies, symmetryPrecision);

    SKPointSymmetrySet pointSymmetry = SKPointSymmetrySet(spaceGroupSymmetries.rotations());

    // nothing when the rotations match no point group, rather than a point group numbered 0
    return SKPointGroup::fromPointSymmetry(pointSymmetry);
  }
  return std::nullopt;
}

std::optional<std::pair<double3, SKRotationalChangeOfBasis>> SKSpaceGroup::matchSpaceGroup(
    int HallNumber, double3x3 lattice, Centring centering, const std::vector<SKSeitzMatrix>& seitzMatrices,
    double symmetryPrecision, bool fractionalPrecision)
{
  // the operations are in the basis of 'lattice': a precision in Angstrom is a distance in that lattice
  const double3x3 metric = fractionalPrecision ? double3x3::identity() : lattice;
  if (HallNumber < 0 || static_cast<size_t>(HallNumber) >= SKSpaceGroupDataBase::spaceGroupData.size()) return std::nullopt;
  size_t pointGroupNumber = static_cast<size_t>(SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)].pointGroupNumber());
  switch (SKPointGroup::pointGroupData[pointGroupNumber].holohedry())
  {
    case Holohedry::none:
      break;
    case Holohedry::triclinic:
    {
      std::optional<double3> originShift =
          getOriginShift(HallNumber, centering, SKRotationalChangeOfBasis(SKRotationMatrix::identity), seitzMatrices,
                         metric, symmetryPrecision);
      if (originShift)
      {
        return std::make_pair(*originShift, SKRotationalChangeOfBasis(SKRotationMatrix::identity));
      }
      return std::nullopt;
    }
    case Holohedry::trigonal:
    case Holohedry::hexagonal:
    {
      // the identity, and the rotation by 180 degrees about c that takes the obverse rhombohedral setting into the
      // reverse one (operations listed in a reverse setting used to match nothing)
      static const std::vector<SKRotationalChangeOfBasis> changesOfHexagonalSetting{
          SKRotationalChangeOfBasis(SKRotationMatrix::identity),
          SKRotationalChangeOfBasis(SKRotationMatrix(int3(-1, 0, 0), int3(0, -1, 0), int3(0, 0, 1)))};
      for (const SKRotationalChangeOfBasis& changeOfBasis : changesOfHexagonalSetting)
      {
        std::optional<double3> originShift =
            getOriginShift(HallNumber, centering, changeOfBasis, seitzMatrices, metric, symmetryPrecision);
        if (originShift) return std::make_pair(*originShift, changeOfBasis);
      }
      return std::nullopt;
    }
    case Holohedry::tetragonal:
    case Holohedry::cubic:
    {
      // the identity first, then the permutations of the axes, for operations listed with the principal axis along
      // a or b (which used to match nothing)
      for (const SKRotationalChangeOfBasis& changeOfBasis : SKRotationalChangeOfBasis::changeOfOrthorhombicCentering)
      {
        std::optional<double3> originShift =
            getOriginShift(HallNumber, centering, changeOfBasis, seitzMatrices, metric, symmetryPrecision);
        if (originShift) return std::make_pair(*originShift, changeOfBasis);
      }
      return std::nullopt;
    }
    case Holohedry::monoclinic:
    {
      std::vector<std::pair<double3, SKRotationalChangeOfBasis>> solutions{};
      for (const SKRotationalChangeOfBasis& changeOfMonoclinicCentering :
           SKRotationalChangeOfBasis::changeOfMonoclinicCentering)
      {
        std::optional<double3> originShift =
            getOriginShift(HallNumber, centering, changeOfMonoclinicCentering, seitzMatrices, metric, symmetryPrecision);
        if (originShift)
        {
          solutions.push_back(std::make_pair(*originShift, changeOfMonoclinicCentering));
        }
      }
      std::sort(solutions.begin(), solutions.end(),
                [lattice](const std::pair<double3, SKRotationalChangeOfBasis>& a,
                          const std::pair<double3, SKRotationalChangeOfBasis>& b) -> bool
                {
                  double3x3 conventionalBravaisLatticeA = lattice * std::get<1>(a).inverseRotationMatrix;
                  SKSymmetryCell cellA = SKSymmetryCell::createFromUnitCell(conventionalBravaisLatticeA);
                  double3x3 conventionalBravaisLatticeB = lattice * std::get<1>(b).inverseRotationMatrix;
                  SKSymmetryCell cellB = SKSymmetryCell::createFromUnitCell(conventionalBravaisLatticeB);
                  return (cellA.a() + cellA.c()) < (cellB.a() + cellB.c());
                });
      if (!solutions.empty()) return solutions.front();

      return std::nullopt;
    }
    case Holohedry::orthorhombic:
    {
      std::vector<std::pair<double3, SKRotationalChangeOfBasis>> solutions{};
      for (const SKRotationalChangeOfBasis& changeOfOrthorhombicCentering :
           SKRotationalChangeOfBasis::changeOfOrthorhombicCentering)
      {
        std::optional<double3> originShift =
            getOriginShift(HallNumber, centering, changeOfOrthorhombicCentering, seitzMatrices, metric, symmetryPrecision);
        if (originShift)
        {
          solutions.push_back(std::make_pair(*originShift, changeOfOrthorhombicCentering));
        }
      }
      std::sort(solutions.begin(), solutions.end(),
                [lattice](const std::pair<double3, SKRotationalChangeOfBasis>& a,
                          const std::pair<double3, SKRotationalChangeOfBasis>& b) -> bool
                {
                  double3x3 conventionalBravaisLatticeA = lattice * std::get<1>(a).inverseRotationMatrix;
                  SKSymmetryCell cellA = SKSymmetryCell::createFromUnitCell(conventionalBravaisLatticeA);
                  double3x3 conventionalBravaisLatticeB = lattice * std::get<1>(b).inverseRotationMatrix;
                  SKSymmetryCell cellB = SKSymmetryCell::createFromUnitCell(conventionalBravaisLatticeB);
                  return std::pair(cellA.a(), cellA.b()) < std::pair(cellB.a(), cellB.b());
                });
      if (!solutions.empty()) return solutions.front();

      return std::nullopt;
    }
    default:
      break;
  }

  // qDebug() << "SHOULD NOT GET HERE";
  // assert(false);
  return std::nullopt;
}

std::optional<double3> SKSpaceGroup::getOriginShift(int HallNumber, Centring centering,
                                                    SKRotationalChangeOfBasis changeOfBasis,
                                                    const std::vector<SKSeitzMatrix>& seitzMatrices,
                                                    const double3x3& metric, double symmetryPrecision)
{
  // 'metric' is the lattice the residual translations are measured with, as a distance against the precision: the
  // lattice of the given operations for a precision in Angstrom (operations found from the coordinates), the
  // identity for a tolerance on the fractional translations themselves (operations listed in a file). The
  // fractional residuals used to be compared with the precision in Angstrom directly: at a precision of 0.2 the
  // screw translation 1/6 of P 6_1 passed for none, whatever the length of the axis.
  double3x3 translationsnew = double3x3();

  if (HallNumber < 0 || static_cast<size_t>(HallNumber) >= SKSpaceGroupDataBase::spaceGroupData.size()) return std::nullopt;
  const SKSpaceGroupSetting& setting = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)];

  // the operations must have the order of the candidate: its generators are found in every supergroup as well, and
  // the empty generator list of P 1 in every group; the operations may be listed with the centring translations
  // (the full order) or without them
  const size_t order = static_cast<size_t>(setting.order());
  const size_t centringTranslations = std::max(size_t{1}, setting.latticeTranslations().size());
  if (seitzMatrices.size() != order && seitzMatrices.size() * centringTranslations != order)
  {
    return std::nullopt;
  }

  const std::string encodedGenerators = setting.encodedGenerators();
  if (encodedGenerators.empty())
  {
    if (centering != setting.centring())
    {
      return std::nullopt;
    }
    // P 1 has no generators to compare, and its one operation is the identity: any single operation, an inversion
    // or a glide listed alone, used to pass for it
    for (const SKSeitzMatrix& given : seitzMatrices)
    {
      const double3 translation = given.translation - double3::rint(given.translation);
      if (!(given.rotation == SKRotationMatrix::identity) || (metric * translation).length() > symmetryPrecision)
      {
        return std::nullopt;
      }
    }
    return double3(0.0, 0.0, 0.0);
  }

  std::vector<SKSeitzIntegerMatrix> dataBaseSpaceGroupGenerators =
      SKSeitzIntegerMatrix::SeitzMatricesFromGenerators(encodedGenerators);

  // apply change-of-basis to generators
  for (size_t i = 0; i < dataBaseSpaceGroupGenerators.size(); i++)
  {
    dataBaseSpaceGroupGenerators[i] = changeOfBasis * dataBaseSpaceGroupGenerators[i];
  }

  // apply change-of-basis to lattice translations
  std::vector<int3> spaceGroupLatticeTranslations = setting.latticeTranslations();
  for (size_t i = 0; i < spaceGroupLatticeTranslations.size(); i++)
  {
    spaceGroupLatticeTranslations[i] = changeOfBasis * spaceGroupLatticeTranslations[i];
  }

  // apply change-of-basis to centring: the transformed second lattice translation names it. A zero component is
  // the face the translation lies in, and three non-zero components are a body centring: the monoclinic changes of
  // basis turn a C centring into an I centring and back, which used to be left labelled as C (and I as I)
  Centring dataBaseSpaceGroupCentering = setting.centring();
  switch (dataBaseSpaceGroupCentering)
  {
    case Centring::a_face:
    case Centring::b_face:
    case Centring::c_face:
    case Centring::body:
    {
      const int3 translation = spaceGroupLatticeTranslations[1];
      const bool x = translation.x % 24 != 0;
      const bool y = translation.y % 24 != 0;
      const bool z = translation.z % 24 != 0;
      if (x && y && z)
      {
        dataBaseSpaceGroupCentering = Centring::body;
      }
      else if (!x)
      {
        dataBaseSpaceGroupCentering = Centring::a_face;
      }
      else if (!y)
      {
        dataBaseSpaceGroupCentering = Centring::b_face;
      }
      else
      {
        dataBaseSpaceGroupCentering = Centring::c_face;
      }
      break;
    }
    default:
      break;
  }

  // return if the centring is not equal to the spacegroup one
  if (centering != dataBaseSpaceGroupCentering)
  {
    return std::nullopt;
  }

  for (size_t i = 0; i < dataBaseSpaceGroupGenerators.size(); i++)
  {
    // math the rotional part of the generator with the Seitz-matrices
    SKRotationMatrix toFind = dataBaseSpaceGroupGenerators[i].rotation;
    auto index = std::find_if(seitzMatrices.begin(), seitzMatrices.end(),
                              [&toFind](const SKSeitzMatrix& m) { return m.rotation == toFind; });
    if (index == seitzMatrices.end())
    {
      return std::nullopt;
    }

    // and then take the translation part
    translationsnew[i] = index->translation;
  }

  SKTransformationMatrix transformation = SKTransformationMatrix::identity;
  switch (dataBaseSpaceGroupCentering)
  {
    case Centring::primitive:
      transformation = SKTransformationMatrix::identity;
      break;
    case Centring::body:
      transformation = SKTransformationMatrix::primitiveToBodyCentered;
      break;
    case Centring::face:
      transformation = SKTransformationMatrix::primitiveToFaceCentered;
      break;
    case Centring::a_face:
      transformation = SKTransformationMatrix::primitiveToACentered;
      break;
    case Centring::b_face:
      transformation = SKTransformationMatrix::primitiveToBCentered;
      break;
    case Centring::c_face:
      transformation = SKTransformationMatrix::primitiveToCCentered;
      break;
    case Centring::r:
      transformation = SKTransformationMatrix::primitiveToRhombohedral;
      break;
    case Centring::h:
      transformation = SKTransformationMatrix::primitiveToHexagonal;
      break;
    default:
      break;
  }

  if (dataBaseSpaceGroupCentering == Centring::r || dataBaseSpaceGroupCentering == Centring::h)
  {
    // the primitive cell of the setting's rhombohedral lattice, in the given basis: a rotation by 180 degrees about
    // c turns the obverse lattice into the reverse one, a different lattice, so the primitive cell has to follow the
    // change of basis (the face and body centrings are the same lattice in every permutation, so theirs need not).
    // The matrix holds the conventional basis in primitive coordinates, so the rotation multiplies from the right.
    transformation = SKTransformationMatrix(transformation.transformation * changeOfBasis.rotationMatrix.int3x3);
  }

  // SKIntegerChangeOfBasis changeToPrimitive = SKIntegerChangeOfBasis(inversionTransformation: transformation)
  SKIntegerChangeOfBasis changeToPrimitive = SKIntegerChangeOfBasis(transformation);

  SKRotationMatrix r1 = dataBaseSpaceGroupGenerators[0].rotation;
  SKRotationMatrix r2 =
      dataBaseSpaceGroupGenerators.size() > 1 ? dataBaseSpaceGroupGenerators[1].rotation : SKRotationMatrix::identity;
  SKRotationMatrix r3 =
      dataBaseSpaceGroupGenerators.size() > 2 ? dataBaseSpaceGroupGenerators[2].rotation : SKRotationMatrix::identity;

  SKTransformationMatrix t1 = changeToPrimitive * SKTransformationMatrix((r1 - SKRotationMatrix::identity).int3x3);
  SKTransformationMatrix t2 = changeToPrimitive * SKTransformationMatrix((r2 - SKRotationMatrix::identity).int3x3);
  SKTransformationMatrix t3 = changeToPrimitive * SKTransformationMatrix((r3 - SKRotationMatrix::identity).int3x3);

  // m is a 9x3 matrix
  RingMatrix m = RingMatrix(t1.transformation, t2.transformation, t3.transformation);

  // The system M * cp = b (mod Z) can be solved by computing the Smith normal form D = PMQ.
  // b is the translation difference, cp the origin shift
  // D is a matrix in diagonal form with diagonal entries d1, . . . , dn.
  // P is square, 9x9, invertible matrix
  // Q is square, 3x3, invertible matrix
  std::tuple<RingMatrix, RingMatrix, RingMatrix> sol = m.SmithNormalForm();
  RingMatrix P = std::get<0>(sol);
  RingMatrix Q = std::get<1>(sol);
  RingMatrix D = std::get<2>(sol);

  Matrix b = Matrix(9, 1, 0.0);
  for (size_t i = 0; i < dataBaseSpaceGroupGenerators.size(); i++)
  {
    // let seitzMatrix: SKSeitzIntegerMatrix? = dataBaseSpaceGroupSeitzMatrices.filter{$0.rotation ==
    // dataBaseSpaceGroupGenerators[i].rotation}.first guard seitzMatrix != nil else {return nil}

    double3 transPrimitive = changeToPrimitive * translationsnew[i];

    int3 dataBaseTranslation = changeToPrimitive * dataBaseSpaceGroupGenerators[i].translation;

    // the difference modulo the lattice as the residue nearest to zero. Wrapped into [0, 1) instead, a difference
    // of zero that the rounding of the listed translations left just below it ("0.24999" for 1/4) became 0.99999,
    // and the division by the invariant factors of the Smith normal form below turned that into a shift of 1/2 or
    // 1/3: a shift of the normaliser, so still a solution, but not the zero shift by which the setting that the
    // operations are listed in is told from the other settings of the group
    double3 translationDifference = transPrimitive - double3(dataBaseTranslation) / 24.0;
    translationDifference = translationDifference - double3::rint(translationDifference);
    b(3 * i, 0) = translationDifference.x;
    b(3 * i + 1, 0) = translationDifference.y;
    b(3 * i + 2, 0) = translationDifference.z;
  }

  // v (9x1) =  P (9x9) x b (9,1)
  Matrix v = P * b;

  // The system P * b = v, v = [v1,...,vn] has solutions(mod Z) if and only if vi==0 whenever di=0.
  // The entries of v are dimensionless and the precision is a distance in the units of 'metric': it is taken to the
  // largest residual of each v_k that translations within the precision leave, through the inverse lattice (a
  // displacement d of length <= precision has the fractional components |r_l| <= precision |row_l(metric^-1)|), the
  // change to the primitive basis and the rows of P. (The raw entries were compared with the precision in Angstrom;
  // the comparison of every operation below, with the metric, is the one that decides.)
  const double3x3 inverseMetric = double3x3::inverse(metric);
  const std::array<double, 3> fractionalBound{
      symmetryPrecision * std::sqrt(inverseMetric.ax * inverseMetric.ax + inverseMetric.bx * inverseMetric.bx +
                                    inverseMetric.cx * inverseMetric.cx),
      symmetryPrecision * std::sqrt(inverseMetric.ay * inverseMetric.ay + inverseMetric.by * inverseMetric.by +
                                    inverseMetric.cy * inverseMetric.cy),
      symmetryPrecision * std::sqrt(inverseMetric.az * inverseMetric.az + inverseMetric.bz * inverseMetric.bz +
                                    inverseMetric.cz * inverseMetric.cz)};
  const std::array<double3, 3> primitiveColumns{changeToPrimitive * double3(1.0, 0.0, 0.0),
                                                changeToPrimitive * double3(0.0, 1.0, 0.0),
                                                changeToPrimitive * double3(0.0, 0.0, 1.0)};
  std::array<double, 3> primitiveBound{};
  for (size_t l = 0; l < 3; ++l)
  {
    primitiveBound[0] += std::fabs(primitiveColumns[l].x) * fractionalBound[l];
    primitiveBound[1] += std::fabs(primitiveColumns[l].y) * fractionalBound[l];
    primitiveBound[2] += std::fabs(primitiveColumns[l].z) * fractionalBound[l];
  }
  const auto residualTolerance = [&](size_t k)
  {
    double tolerance = 0.0;
    for (size_t j = 0; j < 9; ++j) tolerance += std::fabs(static_cast<double>(P(k, j))) * primitiveBound[j % 3];
    return tolerance;
  };
  if ((D(0, 0) == 0 && std::fabs(v(0, 0) - std::rint(v(0, 0))) > residualTolerance(0)) ||
      (D(1, 1) == 0 && std::fabs(v(1, 0) - std::rint(v(1, 0))) > residualTolerance(1)) ||
      (D(2, 2) == 0 && std::fabs(v(2, 0) - std::rint(v(2, 0))) > residualTolerance(2)))
  {
    return std::nullopt;
  }
  for (size_t i = 3; i < 9; i++)
  {
    if (std::fabs(v(i, 0) - std::rint(v(i, 0))) > residualTolerance(i))
    {
      return std::nullopt;
    }
  }

  Matrix Dinv = Matrix(3, 9, 0.0);
  for (size_t i = 0; i < 3; i++)
  {
    if (D(i, i) != 0)
    {
      Dinv(i, i) = 1.0 / double(D(i, i));
    }
  }

  // sol.Q (3x3), T (3x9), sol.P (9x9), bm (9x1) -> (3x1)
  Matrix cp = (Q * Dinv * P) * b;

  // the residue nearest to zero here as well: a shift just below zero in the primitive basis, wrapped to just below
  // one, is taken by the centring to a centring translation of the conventional basis, (1/2, 1/2, 0) for no shift
  double3 originShift(cp(0, 0), cp(1, 0), cp(2, 0));
  originShift = originShift - double3::rint(originShift);
  SKIntegerChangeOfBasis basis = SKIntegerChangeOfBasis(changeToPrimitive).inverse();
  // the shift in the basis of the given operations, and (the returned value) in the basis of the candidate setting
  const double3 shift = double3::fract(basis * originShift);
  const double3 shiftInSettingBasis = double3::fract(changeOfBasis.inverse() * shift);

  // The generators and a consistent shift are also found in a supergroup, and a centred subgroup has the same
  // order as a primitive group with as many operations: the groups are equal only when every operation of the
  // one is an operation of the other. An operation is compared by its rotation and by where it takes a probe
  // point, modulo lattice translations; the candidate's operation m acts in the given coordinates as
  // x -> m(x + s) - s with the origin shift s.
  const double3 probe(0.1234, 0.2345, 0.3456);
  std::vector<std::pair<SKRotationMatrix, double3>> candidateOperations{};
  for (const SKSeitzIntegerMatrix& operation : SKSeitzIntegerMatrix::SeitzMatrices(setting.encodedSeitz()))
  {
    const SKSeitzIntegerMatrix transformed = changeOfBasis * operation;
    candidateOperations.emplace_back(transformed.rotation, transformed * (probe + shift) - shift);
  }
  const auto sameOperation = [&probe, &metric, symmetryPrecision](
                                const std::pair<SKRotationMatrix, double3>& candidate, const SKSeitzMatrix& given)
  {
    if (!(candidate.first == given.rotation)) return false;
    const double3 difference = candidate.second - (given.rotation * probe + given.translation);
    return (metric * (difference - double3::rint(difference))).length() < symmetryPrecision;
  };
  if (seitzMatrices.size() == order)
  {
    // the full groups: every operation of the candidate is given
    for (const std::pair<SKRotationMatrix, double3>& candidate : candidateOperations)
    {
      if (std::none_of(seitzMatrices.begin(), seitzMatrices.end(),
                       [&](const SKSeitzMatrix& given) { return sameOperation(candidate, given); }))
      {
        return std::nullopt;
      }
    }
  }
  else
  {
    // the operations are given without the centring translations: every given operation is in the candidate,
    // which then is the given operations combined with its centring
    for (const SKSeitzMatrix& given : seitzMatrices)
    {
      if (std::none_of(candidateOperations.begin(), candidateOperations.end(),
                       [&](const std::pair<SKRotationMatrix, double3>& candidate)
                       { return sameOperation(candidate, given); }))
      {
        return std::nullopt;
      }
    }
  }
  return shiftInSettingBasis;
}

BinaryArchive &operator<<(BinaryArchive &stream, const SKSpaceGroup &spaceGroup)
{
  stream << spaceGroup._spaceGroupSetting.HallNumber();
  return stream;
}

BinaryArchive &operator>>(BinaryArchive &stream, SKSpaceGroup &spaceGroup)
{
  int64_t HallNumber;
  stream >> HallNumber;
  if(HallNumber < 0 || HallNumber >= static_cast<int64_t>(SKSpaceGroupDataBase::spaceGroupData.size()))
  {
    throw BinaryArchiveError("SKSpaceGroup: Hall number out of range");
  }
  spaceGroup._spaceGroupSetting = SKSpaceGroupDataBase::spaceGroupData[static_cast<size_t>(HallNumber)];
  return stream;
}

