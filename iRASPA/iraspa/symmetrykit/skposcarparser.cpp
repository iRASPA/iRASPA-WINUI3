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

#include "skposcarparser.h"
#include "rkstring.h"
#include <filesystem>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include "symmetrykitprotocols.h"
#include "skasymmetricatom.h"
#include "skelement.h"

namespace
{
  // A number of a POSCAR, the whole token: digits with an optional sign, point and exponent, the exponent also with
  // the 'D' that Fortran writes. Read with a prefix conversion, "0.5D-01" was 0.5 (the rest of the token was dropped,
  // a factor of ten), and "nan" and "inf" were numbers that passed every check on the scaling factor and the cell.
  double parseNumber(const std::string &token, const std::string &context)
  {
    std::string text = token;
    bool wellFormed = !text.empty();
    for (char &character : text)
    {
      if (character == 'D' || character == 'd') character = 'e';
      if (!(std::isdigit(static_cast<unsigned char>(character)) || character == '+' || character == '-' ||
            character == '.' || character == 'e' || character == 'E'))
      {
        wellFormed = false;
      }
    }
    // from_chars takes no leading plus sign
    const size_t start = (wellFormed && text.front() == '+') ? 1 : 0;
    double value{};
    if (wellFormed)
    {
      const char *const first = text.data() + start;
      const char *const last = text.data() + text.size();
      const std::from_chars_result result = std::from_chars(first, last, value);
      wellFormed = result.ec == std::errc{} && result.ptr == last;
    }
    if (!wellFormed)
    {
      throw std::runtime_error("POSCAR parse error: '" + token + "' is not a number in " + context);
    }
    return value;
  }

  // Carriage returns as line ends: a file with "\r\n" or with "\r" alone has the lines of one with "\n" (the
  // comment line is read up to the "\n", which swallowed a file of "\r" lines whole)
  std::string withUnixLineEnds(const std::string &content)
  {
    std::string result;
    result.reserve(content.size());
    for (size_t i = 0; i < content.size(); ++i)
    {
      if (content[i] == '\r')
      {
        result.push_back('\n');
        if (i + 1 < content.size() && content[i + 1] == '\n') ++i;
      }
      else
      {
        result.push_back(content[i]);
      }
    }
    return result;
  }

  std::vector<std::string> splitTokens(const std::string &line)
  {
    std::vector<std::string> tokens{};
    size_t position = 0;

    while (position < line.size())
    {
      while (position < line.size() && std::isspace(static_cast<unsigned char>(line[position])))
      {
        ++position;
      }

      if (position >= line.size())
      {
        break;
      }

      const size_t start = position;
      while (position < line.size() && !std::isspace(static_cast<unsigned char>(line[position])))
      {
        ++position;
      }

      tokens.push_back(line.substr(start, position - start));
    }

    return tokens;
  }

  // '#' and '!' both start a comment (VASP input uses either)
  void stripInlineComment(std::string &line)
  {
    const size_t commentPosition = line.find_first_of("#!");
    if (commentPosition != std::string::npos)
    {
      line.erase(commentPosition);
    }
  }

  std::string trim(const std::string &string)
  {
    size_t start = 0;
    while (start < string.size() && std::isspace(static_cast<unsigned char>(string[start])))
    {
      ++start;
    }

    size_t end = string.size();
    while (end > start && std::isspace(static_cast<unsigned char>(string[end - 1])))
    {
      --end;
    }

    return string.substr(start, end - start);
  }

  bool startsWithIgnoreCase(const std::string &line, const std::string &prefix)
  {
    if (line.size() < prefix.size())
    {
      return false;
    }

    return std::equal(prefix.begin(), prefix.end(), line.begin(),
                      [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) ==
                                                  std::tolower(static_cast<unsigned char>(b)); });
  }

  bool isIntegerToken(const std::string &token)
  {
    if (token.empty())
    {
      return false;
    }

    size_t index = 0;
    if (token[0] == '+' || token[0] == '-')
    {
      if (token.size() == 1)
      {
        return false;
      }
      index = 1;
    }

    return std::all_of(token.begin() + static_cast<std::ptrdiff_t>(index), token.end(),
                       [](char character) { return std::isdigit(static_cast<unsigned char>(character)) != 0; });
  }

  bool isAllIntegerTokens(const std::vector<std::string> &tokens)
  {
    return !tokens.empty() &&
           std::all_of(tokens.begin(), tokens.end(),
                       [](const std::string &token) { return isIntegerToken(token); });
  }

  // The next line with content; blank lines are skipped by the scanner, and a line holding only a comment is skipped
  // here (it used to come back empty, which the callers take for the end of the file).
  std::string readLine(Scanner &scanner)
  {
    RKString scannedLine;
    while (scanner.scanUpToCharacters(CharacterSet::newlineCharacterSet(), scannedLine))
    {
      std::string line = scannedLine.utf8();
      stripInlineComment(line);
      line = trim(line);
      if (!line.empty()) return line;
    }
    return {};
  }

  std::string readRequiredLine(Scanner &scanner, const std::string &context)
  {
    const std::string line = readLine(scanner);
    if (line.empty())
    {
      throw std::runtime_error("POSCAR parse error: " + context);
    }

    return line;
  }

  double readScaleFactor(Scanner &scanner)
  {
    const std::string scaleLine = readRequiredLine(scanner, "missing universal scaling factor");
    const std::vector<std::string> tokens = splitTokens(scaleLine);
    if (tokens.empty())
    {
      throw std::runtime_error("POSCAR parse error: missing universal scaling factor");
    }

    return parseNumber(tokens.front(), "the universal scaling factor");
  }

  double3x3 readLatticeVectors(Scanner &scanner, double scale)
  {
    double3x3 unitCell{};

    for (int vectorIndex = 0; vectorIndex < 3; ++vectorIndex)
    {
      const std::string vectorName = "lattice vector " + std::to_string(vectorIndex + 1);
      const std::string line = readRequiredLine(scanner, "missing " + vectorName);
      const std::vector<std::string> tokens = splitTokens(line);
      if (tokens.size() < 3)
      {
        throw std::runtime_error("POSCAR parse error: incomplete " + vectorName);
      }

      double *components[3][3] = {{&unitCell.ax, &unitCell.ay, &unitCell.az},
                                  {&unitCell.bx, &unitCell.by, &unitCell.bz},
                                  {&unitCell.cx, &unitCell.cy, &unitCell.cz}};
      for (size_t componentIndex = 0; componentIndex < 3; ++componentIndex)
      {
        *components[vectorIndex][componentIndex] = scale * parseNumber(tokens[componentIndex], vectorName);
      }
    }

    return unitCell;
  }

  std::vector<int> parseSpeciesCounts(const std::vector<std::string> &tokens, const std::string &context)
  {
    if (tokens.empty())
    {
      throw std::runtime_error("POSCAR parse error: " + context);
    }

    std::vector<int> counts{};
    counts.reserve(tokens.size());
    for (const std::string &token : tokens)
    {
      if (!isIntegerToken(token))
      {
        throw std::runtime_error("POSCAR parse error: expected species count in " + context);
      }
      const int count = std::stoi(token);
      // a negative count would be summed into the number of atoms and cast to an unsigned size downstream
      if (count < 0)
      {
        throw std::runtime_error("POSCAR parse error: negative species count " + std::to_string(count) + " in " +
                                 context);
      }
      counts.push_back(count);
    }

    return counts;
  }

  // The element symbols (absent in the VASP 4 form, where the counts follow the lattice vectors) and the number of
  // atoms of each species.
  std::pair<std::vector<std::string>, std::vector<int>> readSpeciesLines(Scanner &scanner)
  {
    const std::string firstSpeciesLine = readRequiredLine(scanner, "missing element symbols or species counts");
    const std::vector<std::string> firstTokens = splitTokens(firstSpeciesLine);

    if (isAllIntegerTokens(firstTokens))
    {
      return std::make_pair(std::vector<std::string>{}, parseSpeciesCounts(firstTokens, "species counts line"));
    }

    const std::string countsLine = readRequiredLine(scanner, "missing species counts after element symbols");
    const std::vector<std::string> countTokens = splitTokens(countsLine);
    std::vector<int> counts = parseSpeciesCounts(countTokens, "species counts line");

    if (firstTokens.size() != counts.size())
    {
      throw std::runtime_error("POSCAR parse error: number of element symbols (" + std::to_string(firstTokens.size()) +
                               ") does not match number of species counts (" + std::to_string(counts.size()) + ")");
    }

    return std::make_pair(firstTokens, counts);
  }

  bool isSelectiveDynamicsLine(const std::string &line)
  {
    return startsWithIgnoreCase(line, "selective");
  }

  void readCoordinateModeLine(Scanner &scanner, bool &cartesian, bool &hasSelectiveDynamics)
  {
    hasSelectiveDynamics = false;

    std::string line = readRequiredLine(scanner, "missing coordinate mode or selective dynamics flag");
    if (isSelectiveDynamicsLine(line))
    {
      hasSelectiveDynamics = true;
      line = readRequiredLine(scanner, "missing coordinate mode after selective dynamics flag");
    }

    const std::vector<std::string> tokens = splitTokens(line);
    if (tokens.empty())
    {
      throw std::runtime_error("POSCAR parse error: missing Direct/Cartesian coordinate mode");
    }

    // VASP reads the first character of the line alone: 'C', 'c', 'K' or 'k' is Cartesian ("Cart" and "Cartesian"
    // are both written by common tools), 'D' or 'd' direct.
    const std::string &mode = tokens.front();
    const char first = static_cast<char>(std::tolower(static_cast<unsigned char>(mode.front())));
    if (first == 'd')
    {
      cartesian = false;
      return;
    }

    if (first == 'c' || first == 'k')
    {
      cartesian = true;
      return;
    }

    throw std::runtime_error("POSCAR parse error: expected Direct or Cartesian coordinate mode, got '" + mode + "'");
  }

  double3 parseAtomPosition(const std::vector<std::string> &tokens, bool hasSelectiveDynamics)
  {
    const size_t minimumTokenCount = hasSelectiveDynamics ? 6 : 3;
    if (tokens.size() < minimumTokenCount)
    {
      throw std::runtime_error("POSCAR parse error: incomplete atom coordinate line");
    }

    return double3(parseNumber(tokens[0], "an atom coordinate line"), parseNumber(tokens[1], "an atom coordinate line"),
                   parseNumber(tokens[2], "an atom coordinate line"));
  }

  // The selective-dynamics flags of an atom line: 'T' lets the atom move along that lattice vector, 'F' holds it.
  // They were neither checked nor kept.
  bool3 parseFixedFlags(const std::vector<std::string> &tokens)
  {
    std::array<bool, 3> fixed{};
    for (size_t i = 0; i < 3; ++i)
    {
      const std::string &flag = tokens[3 + i];
      const char first = static_cast<char>(std::toupper(static_cast<unsigned char>(flag.front())));
      // VASP reads a Fortran logical: T or F, also written .TRUE. and .FALSE.
      const char letter = (first == '.' && flag.size() > 1)
                              ? static_cast<char>(std::toupper(static_cast<unsigned char>(flag[1])))
                              : first;
      if (letter != 'T' && letter != 'F')
      {
        throw std::runtime_error("POSCAR parse error: expected a selective dynamics flag T or F, got '" + flag + "'");
      }
      fixed[i] = letter == 'F';
    }
    return bool3(fixed[0], fixed[1], fixed[2]);
  }

  void assignAtomElement(const std::shared_ptr<SKAsymmetricAtom> &atom, const std::string &chemicalElementString,
                         size_t speciesIndex)
  {
    // a VASP species label carries its POTCAR variant ('Fe_pv', 'O_s', 'Fe_pv/5ae3c0' in VASP 5.4 and later): the
    // element is the part before it (the whole label missed the table)
    const std::string element = chemicalElementString.substr(0, chemicalElementString.find_first_of("_/"));
    RKString chemicalElement = RKString(element).simplified().toLower();
    if (!chemicalElement.empty())
    {
      chemicalElement.replace(0, 1, RKString(static_cast<char>(std::toupper(static_cast<unsigned char>(chemicalElement[0])))));
    }
    if (std::map<RKString,int>::iterator index = PredefinedElements::atomicNumberData.find(chemicalElement); index != PredefinedElements::atomicNumberData.end())
    {
      atom->setElementIdentifier(index->second);
      atom->setDisplayName(chemicalElement);
      atom->setUniqueForceFieldName(chemicalElement);
    }
    else
    {
      // an unnamed species takes its number in the file for an element; past the table there is none
      atom->setElementIdentifier(speciesIndex + 1 < PredefinedElements::predefinedElements.size() ? static_cast<int>(speciesIndex + 1) : 0);
      atom->setDisplayName(RKString(chemicalElementString));
    }
  }
}

void SKPOSCARParser::normalizeLineEnds(Scanner &scanner, CharacterSet charactersToBeSkipped)
{
  const std::string &content = scanner.string().utf8();
  if (content.find('\r') == std::string::npos) return;
  scanner = Scanner(withUnixLineEnds(content), charactersToBeSkipped);
}

std::shared_ptr<SKCell> SKPOSCARParser::parseStructure(Scanner &scanner, const std::shared_ptr<SKStructure> &frame)
{
  if (scanner.isAtEnd()) {throw std::runtime_error("POSCAR parse error: the file is empty");}

  // the first line is the comment, which may be empty (reading it as a token would skip a blank line and take the
  // scaling factor for the comment)
  RKString comment;
  scanner.scanLine(comment);
  const double scaleFactor = readScaleFactor(scanner);
  // a negative scaling factor is the volume of the cell: the lattice vectors are scaled to it
  const double3x3 rawUnitCell = readLatticeVectors(scanner, 1.0);
  // a zero scaling factor or a cell without volume gave infinite or NaN coordinates instead of an error
  if (scaleFactor == 0.0)
  {
    throw std::runtime_error("POSCAR parse error: the universal scaling factor is zero");
  }
  const double rawVolume = std::fabs(rawUnitCell.determinant());
  if (!(rawVolume > 0.0))
  {
    throw std::runtime_error("POSCAR parse error: the lattice vectors do not span a cell (zero volume)");
  }
  const double scale = scaleFactor < 0.0 ? std::cbrt(-scaleFactor / rawVolume) : scaleFactor;
  // (component by component: the port's double3x3 has no product with a scalar, and 'scale * rawUnitCell' would
  // convert the scalar to a matrix with only its first element set and take the matrix product)
  double3x3 unitCell = rawUnitCell;
  unitCell.ax *= scale;  unitCell.ay *= scale;  unitCell.az *= scale;
  unitCell.bx *= scale;  unitCell.by *= scale;  unitCell.bz *= scale;
  unitCell.cx *= scale;  unitCell.cy *= scale;  unitCell.cz *= scale;
  const std::pair<std::vector<std::string>, std::vector<int>> species = readSpeciesLines(scanner);
  const std::vector<std::string> &elementLabels = species.first;
  const std::vector<int> &speciesCounts = species.second;

  bool cartesian = false;
  bool hasSelectiveDynamics = false;
  readCoordinateModeLine(scanner, cartesian, hasSelectiveDynamics);

  std::shared_ptr<SKCell> cell = std::make_shared<SKCell>(unitCell);
  const double3x3 inverseUnitCell = unitCell.inverse();

  for (size_t speciesIndex = 0; speciesIndex < speciesCounts.size(); ++speciesIndex)
  {
    const int numberOfAtoms = speciesCounts[speciesIndex];
    const std::string chemicalElementString =
        speciesIndex < elementLabels.size() ? trim(elementLabels[speciesIndex]) : std::to_string(speciesIndex + 1);

    for (int atomIndex = 0; atomIndex < numberOfAtoms; ++atomIndex)
    {
      const std::string atomLine = readRequiredLine(scanner, "unexpected end of file while reading atom positions");
      const std::vector<std::string> tokens = splitTokens(atomLine);
      const double3 position = parseAtomPosition(tokens, hasSelectiveDynamics);

      std::shared_ptr<SKAsymmetricAtom> atom = std::make_shared<SKAsymmetricAtom>();
      assignAtomElement(atom, chemicalElementString, speciesIndex);
      if (hasSelectiveDynamics) atom->setIsFixed(parseFixedFlags(tokens));
      // Cartesian positions are scaled by the scaling factor like the lattice vectors
      atom->setPosition(cartesian ? inverseUnitCell * (scale * position) : position);
      frame->atoms.push_back(atom);
    }
  }

  return cell;
}

SKPOSCARParser::SKPOSCARParser(const std::filesystem::path &path, bool proteinOnlyAsymmetricUnitCell, bool asMolecule, CharacterSet charactersToBeSkipped): SKParser(),
  _scanner(path, charactersToBeSkipped), _proteinOnlyAsymmetricUnitCell(proteinOnlyAsymmetricUnitCell),_asMolecule(asMolecule), _frame(std::make_shared<SKStructure>()), _spaceGroupHallNumber(1)
{
  _frame->kind = SKStructure::Kind::crystal;
  _frame->displayName = _scanner.displayName();
  _frame->drawUnitCell = true;
  normalizeLineEnds(_scanner, charactersToBeSkipped);
}

void SKPOSCARParser::startParsing() noexcept(false)
{
  _frame->cell = parseStructure(_scanner, _frame);

  _movies.push_back({_frame});
}
