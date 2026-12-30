# Emergency wrapping of SVG text

Donner supports the inherited CSS `overflow-wrap` values `normal`, `break-word`, and `anywhere`.
`word-wrap` is a legacy name alias: both names write the same cascade property. Use a style or a
stylesheet; SVG2 does not define either name as a presentation attribute.

```xml
<text style="inline-size:120px;overflow-wrap:anywhere">AnOtherwiseUnbreakableWord</text>
```

`normal` wraps only at the ordinary opportunities described below. When wrapping is allowed by
`white-space`, `anywhere` and `break-word` add emergency opportunities for a sequence that cannot
fit on its own line. Ordinary opportunities take priority. No hyphen is inserted. `pre` and
`nowrap` suppress all soft wrapping. Text on a path is laid out as one line.

## Ordinary opportunities

Wrapped text follows the default Unicode line breaking algorithm (UAX #14 revision 55) over the text
of all spans. Lines break after spaces and most hyphens, at U+200B ZERO WIDTH SPACE, after U+00AD
SOFT HYPHEN, and between Chinese, Japanese and Korean characters. Closing punctuation does not start
a line, opening punctuation does not end one, and U+00A0 NO-BREAK SPACE and U+2060 WORD JOINER keep
their neighbors together. `white-space: break-spaces` also breaks after every preserved space.

Two rules extend the default algorithm:

- A line can break after a run of spaces or tabs whatever follows, so `check /etc` can break before
  the slash. Browsers do the same. U+200B and U+2060 after a space still keep to its line.
- Donner has no dictionary to find words in Thai, Lao, Khmer, Myanmar and related scripts. As CSS
  Text 3 section 5.5 requires in that case, a line can break between any two of their letters.
  Combining marks and stacked consonants stay with their base.

Outside a `textPath`, a line always ends at U+0085 NEXT LINE, U+2028 LINE SEPARATOR and U+2029
PARAGRAPH SEPARATOR, with every `white-space` value and also in text without `inline-size`. U+000B
LINE TABULATION and U+000C FORM FEED do the same, but XML cannot hold them, so only text that was
changed through the DOM can have them. A line feed does the same where `white-space` preserves it.
Bidirectional text starts a new paragraph after U+0085, U+2029 and a preserved line feed, but not
after the others. Text in a `textPath` has one line, and each of these characters is a blank there.

These parts of line breaking are not supported:

- Dictionary segmentation. Thai, Lao, Khmer and Myanmar lines can break inside a word.
- The `line-break`, `word-break` and `hyphens` properties, and tailoring by language.
- The hyphen that CSS Text 3 shows where a line ends at a soft hyphen. The break adds no hyphen.

## Emergency opportunities

`anywhere` and `break-word` remain distinct computed values. Their specified difference concerns
min-content intrinsic sizing; Donner's fixed SVG `inline-size` layout has no min-content sizing
consumer, so their rendered wrapping behavior is the same.

Emergency breaks retain Unicode extended graphemes, including combining marks, emoji sequences,
regional-indicator pairs, and Indic conjuncts. Original required shaping clusters remain atomic.
Unicode lam-alef candidates, including transparent marks, receive a bounded font-dependent
comparison with optional substitutions and `rlig` disabled. A candidate stays together when that comparison changes its glyphs
or fallback faces. Displayed text retains the original features and glyphs. Specialized alefs use
original shaping-cluster protection instead of the additional lam-alef candidate profile.
This conservative candidate profile does not classify every font-specific required ligature.
Context-dependent font units are kept together conservatively. An indivisible unit wider than the
measure can still overflow.

Fitting words retain their original shaping. Lines are filled in logical source order. An oversized
optional ligature can be split by contextual fragment shaping; Arabic joining forms retain
whole-word context.

Text that needs bidirectional layout is broken in the same logical order, and each line is then
ordered on its own ([Bidi text layout](design_docs/0069-bidi_text_layout.md)). It keeps the shapes
of the unbroken text and breaks only between its clusters, so an optional ligature in such text is
not split. Text beyond the limits of bidi layout, about 80,000 characters, wraps in the same way
but stays in logical order. Text of more than 1,000,000 characters is not drawn.
Cross-span contextual shaping remains an existing limitation. Font-dependent grouping follows the
output of each authored shaping range; grapheme boundaries still continue across spans.

Transformations, SVG position and rotation lists, text anchoring, and DOM character indices retain
their source relationships. The underlying SVG text is unchanged. Temporary segmentation and
fragment storage is charged against the document geometry budget and capped at 64 MiB. Additional
shaping work and glyph expansion are bounded; refused preparation produces no glyphs for the span
while leaving its source available.

The grapheme classifier uses pinned Unicode 17.0.0 data (UAX #29 revision 47), with a separate Arabic
lam-alef candidate profile from Unicode 17 chapter 9. The generator records input digests and the
Unicode license. Its owning tests exercise all 766 official grapheme conformance vectors. The line
breaking table comes from the same Unicode version. `line_break_tests` checks 1991 of the 19338
official line breaking vectors, with cases for every rule.

References: [CSS Text 3 overflow wrapping](https://www.w3.org/TR/css-text-3/#overflow-wrap-property),
[CSS Text 3 line breaking](https://www.w3.org/TR/css-text-3/#line-breaking),
[Unicode line breaking](https://www.unicode.org/reports/tr14/tr14-55.html),
[CSS character units](https://www.w3.org/TR/css-text-3/#characters),
[Unicode 17 Arabic ligatures](https://www.unicode.org/versions/Unicode17.0.0/core-spec/chapter-9/).
