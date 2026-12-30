#include "donner/svg/text/LineBreak.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>

#include "donner/svg/text/LineBreakProperties.h"

namespace donner::svg {

namespace {

using enum detail::LineBreakClass;
using detail::LineBreakClass;

/// Class of the positions before the first and after the last unit of a paragraph.
constexpr LineBreakClass kEdge{63};

/// Marks U+25CC DOTTED CIRCLE, which rule LB28a treats as an aksara base.
constexpr uint32_t kDottedCircle = 1u << 31;

/// A set of line breaking classes.
class ClassSet {
public:
  constexpr ClassSet(std::initializer_list<LineBreakClass> classes) {
    for (const LineBreakClass value : classes) {
      bits_ |= Bit(value);
    }
  }

  constexpr bool contains(LineBreakClass value) const { return (bits_ & Bit(value)) != 0; }

private:
  static constexpr uint64_t Bit(LineBreakClass value) {
    return uint64_t{1} << static_cast<uint8_t>(value);
  }

  uint64_t bits_ = 0;
};

constexpr ClassSet kHardBreaks = {BK, CR, LF, NL};
constexpr ClassSet kLetters = {AL, HL};
constexpr ClassSet kHyphens = {HY, HH};
constexpr ClassSet kIdeographs = {ID, EB, EM};
constexpr ClassSet kAffixes = {PR, PO};
constexpr ClassSet kClosing = {CL, CP};
constexpr ClassSet kNumberSeparators = {SY, IS};
constexpr ClassSet kHangul = {JL, JV, JT, H2, H3};

/// A character with the combining marks that rule LB9 attaches to it.
struct Unit {
  LineBreakClass lineClass = kEdge;
  /// Property bits of the first character.
  uint32_t properties = 0;
  /// Index of the first character in the paragraph.
  size_t index = 0;
  /// Whether the last attached character is U+200D ZERO WIDTH JOINER.
  bool endsWithJoiner = false;

  bool is(LineBreakClass value) const { return lineClass == value; }
  bool in(const ClassSet& set) const { return set.contains(lineClass); }
  bool has(uint32_t property) const { return (properties & property) != 0; }
};

/// Returns the class and property bits of \p codepoint after rule LB1.
uint32_t LineBreakProperty(char32_t codepoint) {
  if (codepoint >= 0xac00 && codepoint <= 0xd7a3) {
    const LineBreakClass syllable = (codepoint - 0xac00) % 28 == 0 ? H2 : H3;
    return static_cast<uint32_t>(syllable) | detail::kLineBreakEastAsian;
  }
  const auto& ranges = detail::kLineBreakRanges;
  const auto found =
      std::lower_bound(ranges.begin(), ranges.end(), codepoint,
                       [](const auto& range, char32_t value) { return range.last < value; });
  return found != ranges.end() && (found->firstAndValue & 0x1fffffu) <= codepoint
             ? found->firstAndValue >> 21
             : 0;
}

/// Applies the rules of UAX #14 section 6 in order; the first rule that matches decides.
class ParagraphBreaker {
public:
  explicit ParagraphBreaker(std::u32string_view text) : length_(text.size()) {
    units_.reserve(text.size() + 2 * kPadding);
    units_.resize(kPadding);
    for (size_t index = 0; index < text.size(); ++index) {
      append(text[index], index);
    }
    units_.resize(units_.size() + kPadding);
  }

  std::vector<bool> run() {
    std::vector<bool> result(length_, false);
    for (size_t index = kPadding + 1; index + kPadding < units_.size(); ++index) {
      oddRegionalIndicators_ = units_[index - 1].is(RI) && !oddRegionalIndicators_;
      position_ = index;
      result[units_[index].index] = allowsBreak();
    }
    return result;
  }

private:
  /// Edge units before and after the paragraph, so that rules can test two units either way.
  static constexpr size_t kPadding = 2;

  /// Attaches a combining mark to the preceding character (LB9), or starts a unit (LB10).
  void append(char32_t codepoint, size_t index) {
    const uint32_t property = LineBreakProperty(codepoint);
    const auto lineClass = static_cast<LineBreakClass>(property & detail::kLineBreakClassMask);
    if (lineClass == CM || lineClass == ZWJ) {
      const bool joiner = lineClass == ZWJ;
      if (!units_.back().in({kEdge, BK, CR, LF, NL, SP, ZW})) {
        units_.back().endsWithJoiner = joiner;
      } else {
        units_.push_back({AL, 0, index, joiner});
      }
      return;
    }
    const uint32_t dottedCircle = codepoint == 0x25cc ? kDottedCircle : 0;
    units_.push_back(
        {lineClass, (property & ~detail::kLineBreakClassMask) | dottedCircle, index, false});
  }

  bool allowsBreak() const {
    using Rule = std::optional<bool> (ParagraphBreaker::*)() const;
    constexpr Rule kRules[] = {
        &ParagraphBreaker::hardBreaks,       &ParagraphBreaker::joiners,
        &ParagraphBreaker::punctuation,      &ParagraphBreaker::initialQuotes,
        &ParagraphBreaker::finalQuotes,      &ParagraphBreaker::separators,
        &ParagraphBreaker::spaces,           &ParagraphBreaker::quotes,
        &ParagraphBreaker::hyphens,          &ParagraphBreaker::hebrewAndLeaders,
        &ParagraphBreaker::lettersAndDigits, &ParagraphBreaker::numbers,
        &ParagraphBreaker::koreanSyllables,  &ParagraphBreaker::aksaras,
        &ParagraphBreaker::parentheses,      &ParagraphBreaker::symbolPairs,
    };
    for (const Rule rule : kRules) {
      if (const std::optional<bool> decision = (this->*rule)()) {
        return *decision;
      }
    }
    return true;
  }

  const Unit& previous(size_t distance = 1) const { return units_[position_ - distance]; }
  const Unit& next(size_t distance = 0) const { return units_[position_ + distance]; }

  /// Index of the last unit before this position that is not a space.
  size_t beforeSpaces() const {
    size_t index = position_ - 1;
    while (units_[index].is(SP)) {
      --index;
    }
    return index;
  }

  static std::optional<bool> ForbidIf(bool condition) {
    return condition ? std::optional<bool>(false) : std::nullopt;
  }

  /// LB4 to LB6.
  std::optional<bool> hardBreaks() const {
    if (previous().in(kHardBreaks)) {
      return !(previous().is(CR) && next().is(LF));
    }
    return ForbidIf(next().in(kHardBreaks));
  }

  /// LB7, LB8, LB8a, LB11, LB12 and LB12a.
  std::optional<bool> joiners() const {
    if (next().in({SP, ZW})) {
      return false;
    }
    if (units_[beforeSpaces()].is(ZW)) {
      return true;
    }
    return ForbidIf(previous().endsWithJoiner || previous().in({WJ, GL}) || next().is(WJ) ||
                    (next().is(GL) && !previous().in({SP, BA, HY, HH})));
  }

  /// LB13 and LB14.
  std::optional<bool> punctuation() const {
    return ForbidIf(next().in({CL, CP, EX, SY}) || units_[beforeSpaces()].is(OP));
  }

  /// LB15a.
  std::optional<bool> initialQuotes() const {
    const size_t quote = beforeSpaces();
    return ForbidIf(units_[quote].has(detail::kLineBreakInitialQuote) &&
                    units_[quote - 1].in({kEdge, BK, CR, LF, NL, OP, QU, GL, SP, ZW}));
  }

  /// LB15b.
  std::optional<bool> finalQuotes() const {
    return ForbidIf(next().has(detail::kLineBreakFinalQuote) &&
                    next(1).in({kEdge, SP, GL, WJ, CL, QU, CP, EX, IS, SY, BK, CR, LF, NL, ZW}));
  }

  /// LB15c, LB15d, LB16 and LB17.
  std::optional<bool> separators() const {
    if (next().is(IS)) {
      return previous().is(SP) && next(1).is(NU);
    }
    const Unit& base = units_[beforeSpaces()];
    return ForbidIf((base.in(kClosing) && next().is(NS)) || (base.is(B2) && next().is(B2)));
  }

  /// LB18.
  std::optional<bool> spaces() const {
    return previous().is(SP) ? std::optional<bool>(true) : std::nullopt;
  }

  /// LB19 and LB19a.
  std::optional<bool> quotes() const {
    const bool before = next().is(QU) && (!next().has(detail::kLineBreakInitialQuote) ||
                                          !previous().has(detail::kLineBreakEastAsian) ||
                                          !next(1).has(detail::kLineBreakEastAsian));
    const bool after = previous().is(QU) && (!previous().has(detail::kLineBreakFinalQuote) ||
                                             !next().has(detail::kLineBreakEastAsian) ||
                                             !previous(2).has(detail::kLineBreakEastAsian));
    return ForbidIf(before || after);
  }

  /// LB20, LB20a and LB21.
  std::optional<bool> hyphens() const {
    if (previous().is(CB) || next().is(CB)) {
      return true;
    }
    const bool startsWord = previous(2).in({kEdge, BK, CR, LF, NL, SP, ZW, CB, GL});
    return ForbidIf((startsWord && previous().in(kHyphens) && next().in(kLetters)) ||
                    next().in({BA, HH, HY, NS}) || previous().is(BB));
  }

  /// LB21a, LB21b and LB22.
  std::optional<bool> hebrewAndLeaders() const {
    return ForbidIf((previous(2).is(HL) && previous().in(kHyphens) && !next().is(HL)) ||
                    (previous().is(SY) && next().is(HL)) || next().is(IN));
  }

  /// LB23, LB23a and LB24.
  std::optional<bool> lettersAndDigits() const {
    return ForbidIf((previous().in(kLetters) && next().in({NU, PR, PO})) ||
                    (previous().in({NU, PR, PO}) && next().in(kLetters)) ||
                    (previous().is(PR) && next().in(kIdeographs)) ||
                    (previous().in(kIdeographs) && next().is(PO)));
  }

  /// Whether the units up to \p index are a number with optional separators after it.
  bool endsNumber(size_t index) const {
    while (units_[index].in(kNumberSeparators)) {
      --index;
    }
    return units_[index].is(NU);
  }

  /// LB25.
  std::optional<bool> numbers() const {
    if (next().in(kAffixes)) {
      return ForbidIf(endsNumber(position_ - (previous().in(kClosing) ? 2 : 1)));
    }
    if (next().is(NU)) {
      return ForbidIf(previous().in({PO, PR, HY, IS}) || endsNumber(position_ - 1));
    }
    return ForbidIf(previous().in(kAffixes) && next().is(OP) &&
                    (next(1).is(NU) || (next(1).is(IS) && next(2).is(NU))));
  }

  /// LB26 and LB27.
  std::optional<bool> koreanSyllables() const {
    return ForbidIf((previous().is(JL) && next().in({JL, JV, H2, H3})) ||
                    (previous().in({JV, H2}) && next().in({JV, JT})) ||
                    (previous().in({JT, H3}) && next().is(JT)) ||
                    (previous().in(kHangul) && next().is(PO)) ||
                    (previous().is(PR) && next().in(kHangul)));
  }

  /// Whether \p unit is an aksara (AK) or the dotted circle that stands for one.
  static bool IsAksara(const Unit& unit) { return unit.is(AK) || unit.has(kDottedCircle); }

  /// Whether \p unit can carry a virama: an aksara or an aksara start (AS).
  static bool IsAksaraBase(const Unit& unit) { return IsAksara(unit) || unit.is(AS); }

  /// LB28 and LB28a.
  std::optional<bool> aksaras() const {
    if (previous().in(kLetters) && next().in(kLetters)) {
      return false;
    }
    if (IsAksaraBase(previous())) {
      return ForbidIf(next().in({VF, VI}) || (IsAksaraBase(next()) && next(1).is(VF)));
    }
    return ForbidIf((previous().is(AP) && IsAksaraBase(next())) ||
                    (previous().is(VI) && IsAksaraBase(previous(2)) && IsAksara(next())));
  }

  /// LB29 and LB30.
  std::optional<bool> parentheses() const {
    const bool opens = next().is(OP) && !next().has(detail::kLineBreakEastAsian);
    const bool closes = previous().is(CP) && !previous().has(detail::kLineBreakEastAsian);
    return ForbidIf((previous().is(IS) && next().in(kLetters)) ||
                    (previous().in({AL, HL, NU}) && opens) || (closes && next().in({AL, HL, NU})));
  }

  /// LB30a and LB30b.
  std::optional<bool> symbolPairs() const {
    return ForbidIf((oddRegionalIndicators_ && next().is(RI)) ||
                    (next().is(EM) && (previous().is(EB) ||
                                       previous().has(detail::kLineBreakUnassignedPictograph))));
  }

  size_t length_;
  std::vector<Unit> units_;
  /// Index of the unit after the position being decided.
  size_t position_ = 0;
  /// Whether an odd number of regional indicators ends just before the position.
  bool oddRegionalIndicators_ = false;
};

}  // namespace

std::vector<bool> LineBreakOpportunities(std::u32string_view text) {
  return ParagraphBreaker(text).run();
}

std::vector<bool> DictionaryScriptOpportunities(std::u32string_view text) {
  std::vector<bool> result(text.size(), false);
  bool followsLetter = false;
  for (size_t index = 0; index < text.size(); ++index) {
    const uint32_t property = LineBreakProperty(text[index]);
    if (static_cast<LineBreakClass>(property & detail::kLineBreakClassMask) == CM) {
      continue;
    }
    const bool letter = (property & detail::kLineBreakDictionaryLetter) != 0;
    result[index] = followsLetter && letter;
    followsLetter = letter;
  }
  return result;
}

bool NeverStartsLine(char32_t codepoint) {
  constexpr ClassSet kNoLineStart = {BK, CR, LF, NL, ZW, WJ};
  return kNoLineStart.contains(
      static_cast<LineBreakClass>(LineBreakProperty(codepoint) & detail::kLineBreakClassMask));
}

}  // namespace donner::svg
