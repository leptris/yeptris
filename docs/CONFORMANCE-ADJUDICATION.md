# YAML Semantics Adjudication

Status: **published** (issue #1954, conformance track T3). One ruling per
YAML ambiguity family the engine carries, each anchored to the test that
pins it. The companion artifacts are `scripts/consensus-matrix.sh` (the
cross-implementation consensus table) and
`scripts/consensus-matrix-adjudicated.tsv` (the rows where the field
splits and the ruling below supplies the answer).

The single-sentence law behind everything here: **the yaml-test-suite is
the conformance bar; libyaml is the 1.1 compatibility target where the
suite is silent; every divergence from either is a ruling with a test
pin, never an accident.**

## 1. Authority and method

1. **The suite is the bar.** `test_conformance` (ctest `conformance`,
   `YEP_STRICT=1`) runs the pinned yaml-test-suite (`scripts/fetch-corpora.sh`,
   `da267a5c`). A tree mismatch is a red test; a case the suite marks
   invalid must fail. A reading the field disagrees on is settled by the
   suite where the suite speaks (e.g. `HM87`, `2SXE`, `L24T#2`).
2. **libyaml is the compatibility target where the suite is silent.**
   `fuzz_diff` enforces the **DIFFER invariant**: on any input, yeptris
   and libyaml must produce the same events or both reject. A divergence
   is a conformance finding unless a documented *comparator carry* (a
   family law in `test/fuzz/fuzz_diff.c` / `test/fuzz/family_classify.c`)
   explains it exactly. The carried libyaml-vs-suite deviations are
   enumerated in `test/port/libyaml/ledger.txt` (73 entries at 0.6.121)
   and enforced by `test_libyaml_diff` (ctest `libyaml-diff`) and
   `fuzz_diff --ledger`.
3. **Every carry has a pin.** A family is adjudicated only when a test
   fails if the reading changes: a GoogleTest (`Suite.Name`), a ctest
   entry, a corpus seed, or a ledger row. The pins are named in each
   ruling below.
4. **Two surfaces, four schemas.** `yeptris` (YAML: 1.2 lenient grammar
   with the suites's readings) and `yeptris_parse_json`/JSON mode (RFC
   8259) are separate surfaces; schema typing is a resolver plane —
   `12_CORE` (default), `12_JSON`, `12_FULL`, `11_COMPAT` (Psych). See
   §3.15.

The specification text lives in `docs/spec/yaml-1.2.2.md` (sha256 in
`docs/spec/yaml-grammar-citations.md`); section numbers below cite it.

## 2. The ruling space at a glance

| # | family | yeptris ruling | primary pins |
|---|---|---|---|
| 3.1 | plain `:` termination | `:` ends a plain only before blank/break/flow-indicator; JSON-adjacent flow values open at a glued `:` | `Parse.FlowQColonKeyStaysPlain`, `Parse.FlowColonDirectlyBeforeQuotedValue`, `Parse.FlowJsonKeyTakesItsAdjacentValueWhateverSeparationPrecedesTheColon`, suite `5T43`/`5MUD`/`4MUZ`/`K3WX` |
| 3.2 | flow `?` leniency | `?x` is plain content (1.2 ns-plain-first); `?` alone is the explicit key | `Parse.FlowQPlainPerSuite`, `Parse.FlowQQuotedFollowerStaysPlain`, suite `HM87`/`652Z`/`M2N8` |
| 3.3 | comment / flow / glued indicators | `#` opens a comment only after separation; `?#` is plain content; comments end plains without folding | `Parse.CommentLineEndsPlainWithoutFolding`, `Parse.CommentInternalBreakArmsLineStart`, `Parse.MidTokenHashIsContentInPropLines`, `fuzz-diff-family-classify` |
| 3.4 | anchor-name charset | `ns-anchor-char` = ns-char minus flow indicators; ends at blank/break/flow-indicator | `Parse.AnchorNameFollowerLaw`, `Parse.AnchorNamesRideBlockAndRefuseFlow`, suite `2SXE`/`W5VH`/`Y2GN`/`8XYN` |
| 3.5 | alias semantics | per-document anchors; last binding wins; forward aliases reject; cycles accepted, traversals bounded | `Parse.AliasAfterRedefinitionBindsLastDefinition`, `Parse.AliasToUnplacedAnchorRejects`, `Parse.PendAnchorIdRidesTheView` |
| 3.6 | merge key `<<` | parse keeps the pair literal; plain `<<` resolves to `tag:yaml.org,2002:merge`; merge-with-non-map leaves the pair literal; marshal refuses merge keys | `Compat11.PsychScalarScanner`, `Marshal.UnsupportedOnMergeKey`, `LineShapeArms.MergeAliasValue` |
| 3.7 | LS / PS / NEL normalization | NEL folds everywhere; LS/PS fold as breaks outside quoted scalars and stay raw content inside them; plain fold is n−1 | `Parse.QuotedLsPsKeepsRawBytes`, `Parse.QuotedNelStillFolds`, `Parse.PlainFoldAlgebraPsLedRunsAndAnchorCharset`, `Emit.LsPsEscapeAsBackslashLP` |
| 3.8 | breakless EOF / chomping | clip keeps the synthesized break at breakless EOF (suite); keep counts only real breaks | `Parse.BlockClipAtBreaklessEofKeepsTheBreak`, `Parse.KeepChompIgnoresBreaklessEofFragment`, suite `L24T#2` |
| 3.9 | BOM content rules | one leading BOM is the stream mark; later BOMs are U+FEFF content; emit escapes U+FEFF | `Parse.BomOnlyFirstLineBomIsContent`, `Parse.Utf16ContentBomRidesLikeUtf8`, `Parse.BomCharEscapesAsUFEFF` |
| 3.10 | tabs and indentation | tabs are separation space, never indentation; per-suite verdicts on the tab cases | `Parse.FlowKeyColonAfterTabsDefers`, `Parse.TabContinuationInLenientTapeDefersToEngine`, suite `DK95`/`Y79Y`/`6CA3`/`Q5MG` |
| 3.11 | document markers / directives | markers own their line; a bare document after an explicit one is absorbed; directives require the footer | `Parse.DocumentMarkerLineOpensNoBlockCollection`, `Parse.BareDocumentAfterExplicitIsAbsorbedNotANewDocument`, `Parse.TagDirectiveHandleAndPrefixValidated` |
| 3.12 | trailing commas / empty flow nodes | trailing commas are legal in YAML; empty keys/values are null | `Parse.FlowSeqPairCollectionKeyEmptyValueKeepsNull`, `Parse.FlowCollectionBareKeyCarriesNullValue`, spec `[138]`/`[141]` |
| 3.13 | duplicate keys | parse keeps every pair in order; map_get is first-wins; the validator reports duplicates; construction rejects them | `Validate.DuplicateKeysBothFamiliesCanonicalForm`, `Mutate.DuplicateKeyRejectedSetReplaces` |
| 3.14 | non-specific tags / shorthands | `!` is the non-specific tag; `!h!`/`!!` resolve through the tag table; suffix rules rescanned | `Parse.CoreShorthandSuffixMustRescan`, `Parse.ShorthandSuffixEscapesItsLeadingBang`, `Parse.TagUriEscapesNeedTwoHexDigits` |
| 3.15 | schema typing | four resolver planes: 12_CORE, 12_JSON, 12_FULL, 11_COMPAT (Psych) | `Core12.SpecTables`, `Compat11.PsychScalarScanner`, `Full12.SpecExample22Forms` |

## 3. Rulings

### 3.1 Plain scalar `:` termination contexts

**Ambiguity.** Where does a plain scalar end when a `:` appears — only
when the colon is followed by space, or also when it is glued to a
following node (`{"k":"v"}`, `:x`, `:cic l`)? Is a colon on the next line
after a flow key a value boundary? Can a `:`-led word start a plain?

**Positions.** YAML 1.2 §7.3.3 (`ns-plain-char`): `:` is content unless
followed by `ns-plain-safe`; in flow context `ns-plain-safe` excludes
the flow indicators, so `:` before blank, break, or a flow indicator is a
value boundary. §7.4.2 additionally admits the JSON-adjacent form: a
quoted key or flow collection takes a value through a `:` with no
separation. libyaml's 1.1 scanner instead makes a VALUE token of a flow
`:` in the leading position and rejects `5T43`, `5MUD`, `4MUZ`, `K3WX`.

**Ruling.** In block context a plain ends at `:` followed by blank,
break, or EOF; in flow context also before a flow indicator. A `:`
followed by a non-space plain-safe byte stays content (`:x`, `:cic l`,
`a?b`), so a `:`-led plain is legal. A flow key whose value is quoted or
a collection takes a directly adjacent `:` as the value separator
(JSON-style), including `:"[...]"` and `:b` in `[? &a :b,]`. An explicit
key's separator may sit on a later line (separation spans breaks in
flow). A `:` before a raw NEL/LS/PS takes the same boundary arm as
before its LF spelling.

**Spec.** §7.3.3 `ns-plain-char`/`ns-plain-first`; §7.4.2
`c-ns-flow-map-json-key-entry`/adjacent value; §5.4 breaks.

**Pins.** `Parse.FlowQColonKeyStaysPlain`, `Parse.FlowQQuotedFollowerStaysPlain`,
`Parse.FlowColonDirectlyBeforeQuotedValue`,
`Parse.FlowJsonKeyTakesItsAdjacentValueWhateverSeparationPrecedesTheColon`,
`Parse.ExplicitKeyJsonColonInSeqPair`,
`Parse.FlowExplicitKeyWithoutColonKeepsItsKey`,
`Parse.ExplicitKeySeparatorOnLaterLine`, `Parse.FlowKeyColonAfterTabsDefers`,
`Parse.ColonBeforeRawMultibyteBreakTerminatesThePlain`,
`Parse.FlowPairValueColonRejects`, `Parse.FlowKeyAfterEmptyValueClosesThePair`,
`Parse.FlowPlainKeySeparationStaysOnePlainAndTheQuotedKeyIsUnchanged`,
`Parse.FlowRenderedPlainsQuoteIndicators`.

**Suite/ledger.** `5T43`, `5MUD`, `4MUZ` (and `#2`/`#3`), `K3WX`, `26DV`,
`S7BG`, `58MP`, `HM87`; ledger rows `5T43`, `5MUD`, `4MUZ*`, `K3WX`.

### 3.2 Flow `?` leniency

**Ambiguity.** Does a `?` in flow always introduce an explicit key, or
only when separated? libyaml's 1.1 scanner makes a KEY token for any flow
`?` (`[?x]` → `{x: null}`); the 1.2 grammar makes `?x` one plain scalar.

**Ruling.** A `?` starts the explicit-key indicator only when followed
by blank, break, or a flow indicator (separation). `?x`, `?"a"`, and `:x`
are plain content; `[?x]` is a one-element sequence holding the plain
`?x`; `{ ?foo: bar }` has the plain key `?foo`. A glued `?#...` is plain
content too (see §3.3). `?` alone / `? ` keeps the explicit-key
reading (`?{a}\n:b}`, explicit nulls).

**Spec.** §7.3.3 `ns-plain-first` (indicator `?` must be followed by
`ns-plain-safe`); §7.4.1/§7.4.2 flow entries; `c-mapping-key` [5].

**Pins.** `Parse.FlowQPlainPerSuite`, `Parse.FlowQQuotedFollowerStaysPlain`,
`Parse.FlowQColonKeyStaysPlain`, `Parse.ExplicitKeySiblingQLineKeepsNullPair`,
`Parse.FlowExplicitKeyNullAfterSeqCollectionEntry`,
`Parse.FlowExplicitKeyWithoutColonKeepsItsKey`.

**Suite/ledger.** `HM87` / `HM87#2`, `652Z`, `M2N8`, `58MP`, `FRK4`.

### 3.3 Comment / flow interaction and glued indicators

**Ambiguity.** Is `#` always a comment? Do comments work inside flow
collections? What is `?#` — the key indicator plus a comment, or plain
content? Does a comment fold into a preceding plain scalar?

**Positions.** libyaml comment-eats from any `#` in flow (a comment
needs no preceding separation in its 1.1 scanner), and treats flow `?`
as KEY (§3.2), so `?#...` becomes an explicit key plus a comment. The
1.2 grammar (§6.6) requires a comment to be separated from the preceding
token by white space (or start the line); `#` inside a token is content.

**Ruling.** A `#` opens a comment only at line start or after
separation; comments run to the next break, and a comment (or blank
line) ends a plain scalar without folding a space into it. Comments are
legal wherever separation is legal, including inside flow collections
(`7TMG`), and after a comment the collection continues on the next line.
A comment without the required separation after a scalar or block
indicator is an error where the suite says so (`SU5Z`, `X4QW`), and
`9JBA`/`CVW2` are invalid. A glued`?#` (`?` directly followed by `#`)
is one plain scalar, not key-plus-comment — the #1310 family's law (a):
the `#` never starts a comment without preceding whitespace. This family
has zero rows in the suite, so the ruling rests on `ns-plain-first`
plus the suite's `?`-leniency rows.

**Spec.** §6.6 (comments require separation), §7.3.3 (`ns-plain-first`),
§7.4.1/§7.4.2 separation in flow.

**Pins.** `Parse.CommentLineEndsPlainWithoutFolding`,
`Parse.CommentInternalBreakArmsLineStart`,
`Parse.CommentsAndBlanks`,
`Parse.MultibyteBreakCommentMatchesAcrossChunkings`,
`Feed.CommentCrEndsTheCommentForTheCutScan`,
`Parse.BlockHeaderCommentTailFoldEndsTheLine`,
`Parse.MidTokenHashIsContentInPropLines`,
`Parse.TaggedQuotedKeyWithSpaceHash`.
ctest `fuzz-diff-family-classify` (the #1310 law-verifying classifier,
`test/fuzz/family_classify.c` laws a–d), `fuzz-diff-r405-gluefold-qhash-closed`,
`fuzz-diff-qhash-glued-comment`; the corpus seeds under
`test/fuzz/corpus/parse/*qhash*` and `*qflow*`.

**Suite/ledger.** `7TMG`, `9JBA`, `CVW2`, `SU5Z`, `X4QW`, `8XDJ`,
`BF9H`, `BS4K`, `CML9`.

### 3.4 Anchor-name charset

**Ambiguity.** What characters may an anchor name carry, and what ends
it? 1.2 §6.9.2 ([97] `ns-anchor-char ::= ns-char - c-flow-indicator`)
allows any non-space character except flow indicators — including `:`,
printable exotics, and Unicode. libyaml's scanner restricts anchors to
`[0-9A-Za-z_-]` (its `IS_ALPHA`), cutting `&a:` at the colon.

**Ruling.** An anchor name is a non-empty run of `ns-char` excluding the
flow indicators `,[]{}`; it ends at blank, break, or a flow indicator.
Colons ride the name at any position (`&a:`, `&k::(...)`, `&a:` as a key),
printable exotics ride (`&:@*!"<foo>:`), Unicode rides (`8XYN`). A glued
`#` is junk on the name: the name ends at the blank/break/flow-indicator
boundary and a `#` directly after the name bytes is a parse error (it is
neither a separator nor an allowed name char). Because anchors have no
quoting syntax, a name carrying bytes that cannot re-parse in flow is
refused at serialize time rather than emitted corrupt.

**Spec.** §6.9.2 Node Properties, [97] `ns-anchor-char`; §7.1 alias
nodes; §5.1 character set.

**Pins.** `Parse.AnchorNameFollowerLaw`, `Parse.AnchorNamesRideBlockAndRefuseFlow`,
`Parse.PlainFoldAlgebraPsLedRunsAndAnchorCharset`,
`Parse.PsMixedRunFoldsNMinus1AndPropsLeadClips`,
`Parse.AnchoredKeyCountsItsAnchorName`,
`Parse.AnchoredColonBeforeFlowOpensTheImplicitNullKey`,
`Parse.AnchoredColonBeforeBlockHeaderOpensTheImplicitNullKey`,
`Parse.AnchoredColonRidingSurvivesTheFlowLaw`,
`Build.EveryAnchorCharNameRoundTripsWithItsAlias`,
`Build.ANameTheParserWouldNotReadWholeIsRefusedAsAnAnchor`,
`Emit.TrailingColonAnchorOnCollectionIsUnserializable`,
`Emit.AnchorNameTailColonBlockStyleIsUnserializable`.

**Suite/ledger.** `2SXE`, `W5VH`, `Y2GN`, `8XYN` (ledger rows: libyaml
rejects `2SXE`/`W5VH`, ends `Y2GN` at `:`).

### 3.5 Alias semantics: rebinding, empty nodes, forward references, cycles

**Ambiguity.** May anchor names repeat? What does an anchor on an empty
node bind? Are forward aliases legal? Are cyclic aliases (a node
referring to itself/its ancestor) legal, and what happens when a walker
meets one?

**Ruling.**
- **Rebinding: last binding wins.** Anchors are per-document; an anchor
  name may repeat (§8.1 says "MAY occur at most once" — MAY, not MUST,
  and libyaml accepts rebinding). A later `&x` re-binds `x` for aliases
  that follow it (suite `3GZX`; the alias memo invalidates with the
  binding and resets at the document boundary).
- **Empty-node anchor binds the empty (null) scalar.** `&a` before an
  empty node decorates that node, not the next sibling (`6KGN`).
- **Forward aliases reject.** An alias to an anchor that is not yet
  placed is a parse error (`Parse.AliasToUnplacedAnchorRejects`); the
  recorder (event face) still carries dangling aliases as records.
- **Cyclic aliases are accepted.** `&s [*s, 1]` and `--- &id001\n- *id001`
  parse; the representation graph is a graph, not a tree. Traversals
  that follow alias chains are bounded: `plan.c`'s `dom_alias_final` and
  `query/ptr.c`'s `dom_final` follow at most 64 hops and treat a cycle
  as unresolved (NULL / NONE / null cell) — never a hang.

**Spec.** §3.2.2.2, §3.3.1 (identified aliases), §6.9.2, §7.1, §8.1.

**Pins.** `Parse.PendAnchorIdRidesTheView` (the self-referencing
sequence), `Parse.AnchorsAndAliases`,
`Parse.AliasAfterRedefinitionBindsLastDefinition`,
`Parse.AliasMemoSurvivesAnchorAlternation`,
`Parse.AliasMemoResetPerDocument`,
`Parse.AliasToUnplacedAnchorRejects`,
`Parse.RecorderCarriesDanglingAlias`,
`Marshal.NestedAnchorsAndRebinding` (rebinding `3GZX`, empty-node
anchor `6KGN`), `ValidateStream.DifferentialCorpus` (fixture
`&s [*s, 1]`); `src/yeptris/plan.c` `dom_alias_final`,
`src/yeptris/query/ptr.c` `dom_final` (the bounded walks).

**Suite/ledger.** `3GZX`, `6KGN`, `6M2F`, `E76Z`, `V55R`, `X38W`.

### 3.6 Merge key `<<` and merge-with-non-map

**Ambiguity.** Is `<<` syntax or data? What happens when the merge value
is not a mapping (a scalar, or a sequence containing a non-map)? Do
duplicate keys in a merged sequence win in order?

**Ruling.** The parse tree is format-neutral: `<<` stays a literal
mapping key in the DOM (every pair preserved, order kept). The schema
resolvers map a plain `<<` to `tag:yaml.org,2002:merge` under the
`11_COMPAT` and `12_FULL` planes (a quoted `"<<"` stays `!!str`; under
`12_CORE`/`12_JSON` `<<` is a plain string). Merge application is a
materialization rule, not a parse rule: the Psych-compatible materializer
applies `<<` where the pair's key carries the merge tag — existing keys
win; a sequence of mappings merges in order (reverse-accumulate, first
wins); **a merge value that is neither a mapping nor a sequence of
mappings leaves the `<<` pair literal** (Psych's `TypeError`-guarded
behavior: a bad element keeps the whole `<<` pair literal, and a
sequence merge with a non-map element fails the whole merge back to the
literal). The C marshal face refuses merge keys with `UNSUPPORTED`
(the wire cannot express them).

**Spec.** YAML 1.1 type repository `tag:yaml.org,2002:merge`; YAML 1.2.2
§10.4 (other schemas); `docs/spec/yaml-grammar-citations.md` for the
merge/value words.

**Pins.** `Compat11.PsychScalarScanner` (`{"<<", YEPTRIS_TAG_MERGE}`),
`Full12.CoreBaseAndRepositoryWords`, `Full12.FullVsCoreDivergence`
(merge word only in full), `Marshal.UnsupportedOnMergeKey`,
`LineShapeArms.MergeAliasValue`,
`ValidateStream.DifferentialCorpus` (`merge: {<<: {a: 1}}` and the
`<<: 1`/`<<: 2` duplicate-word rows); the Psych-parity materializer in
`yeptris-ruby/lib/yeptris/materializer.rb` (`merge_into`) and
`lib/yeptris/node.rb` (the `to_ruby_walk` merge branch with the
`rescue ::TypeError` literal fallback).

### 3.7 LS / PS / NEL normalization

**Ambiguity.** YAML 1.2 §5.4 says explicitly that NEL (U+0085), LS
(U+2028), and PS (U+2029) are **not** line breaks (JSON compatibility) —
YAML 1.1 treats them as breaks. What does the engine do with raw
occurrences, and what does a run of breaks fold to?

**Positions.** libyaml (1.1) folds NEL/LS/PS as breaks everywhere,
including inside quoted scalars. The JSON suite expects raw U+2028/29
inside strings to survive as content (`y_string_u+2028_line_sep`,
`y_string_u+2029_par_sep`).

**Ruling.** The default YAML reader is libyaml/Psych-compatible (1.1
leniency): a raw NEL/LS/PS is a break and normalizes to `'\n'` before the
engine — **except LS/PS inside single/double-quoted regions, where they
stay raw content** (the #638 law: the quote-aware normalize walk folds
NEL everywhere like libyaml's READ_LINE, skips LS/PS inside quotes). A
plain scalar's fold algebra is: one break → one space, n breaks → n−1
`\n` (identical to the LF twin); a trailing break run clips at EOF (a
plain scalar carries no trailing break); CR immediately before an exotic
break does not fuse into a phantom CRLF (both breaks count). The JSON
reader (`yeptris_parse_json` / JSON mode) performs no normalization and
keeps U+0085 raw inside strings. On output LS/PS are escaped (`\L`/`\P`)
so the bytes re-parse; a raw LS/PS value is quoted.

**Spec.** §5.4 Line Break Characters (the 1.2 non-break declaration and
the 1.1 note), §5.5, §6.5 Line Folding, §7.3.1/§7.3.2 quoted styles.

**Pins.** `Parse.QuotedLsPsKeepsRawBytes`, `Parse.QuotedNelStillFolds`,
`Parse.QuotedLsPsChunkIdentity`, `Parse.UnicodeBreaksNormalizeLookalikesStay`,
`Parse.PlainFoldAlgebraPsLedRunsAndAnchorCharset`,
`Parse.PsMixedRunFoldsNMinus1AndPropsLeadClips`,
`Parse.PlainTrailingBreakRunsClipAtEof`,
`Parse.CrBeforeExoticBreakKeepsBothBreaks`,
`Parse.KeptRawUnicodeBreaksRideTheEngineRoute`,
`Parse.ColonBeforeRawMultibyteBreakTerminatesThePlain`,
`Parse.DocMarkerResetsTheNormalizeFlowState`,
`Parse.NormBreakLeadsMatchRuntimeBuild`,
`Emit.LsPsEscapeAsBackslashLP`, `Emit.RawLsPsValueRidesQuoted`.

**Carry (fuzz).** fuzz_diff LS/PS comparator arms (the `yd_*lsps*`
carries and the `fuzz-diff-r118-plain-nel-fold`,
`fuzz-diff-r119-plain-nel-run`, `fuzz-diff-r122-plain-nel-eof`,
`fuzz-diff-r150-lsps-fold`, `fuzz-diff-r158-lsps-breakless-clip-composition`,
`fuzz-diff-r404-psnel-quoted-fold-nelps-order` ctests);
the interpreter triples the suite carries zero raw LS/PS rows.

### 3.8 Breakless EOF and block chomping

**Ambiguity.** A block scalar at EOF without a final line break: does
clip chomping keep a synthesized trailing break (`>` + ` fo` → `"fo\n"`
or `"fo"`)? Does keep chomping count a trailing blank line that carries
no break? Does libyaml agree?

**Positions.** libyaml reads a breakless-EOF clip *without* the trailing
break; the suite pins the break's presence (`L24T#2`: `"Trailing line
of spaces"`, input without a final break, expects `x\n \n`).

**Ruling.** The suite is the bar: clip chomping keeps the synthesized
break at breakless EOF (`--- >\n fo` → `"fo\n"`, `foo: |\n  x\n   ` →
`"x\n \n"`). Strip (`|-`) drops it; keep (`|+`) counts only breaks that
actually exist — the final blank fragment at EOF with no break is not
kept (`|+\n ` → `""`), while complete blank lines keep their breaks. A
plain scalar's trailing break run clips at EOF (no trailing break ever).

**Spec.** §8.1.1.2 Block Chomping Indicator, §8.1.2 Literal Style,
§8.1.3 Folded Style, §6.5 Line Folding.

**Pins.** `Parse.BlockClipAtBreaklessEofKeepsTheBreak` (contains the
`L24T#2` byte-exact shape), `Parse.KeepChompIgnoresBreaklessEofFragment`,
`Parse.LiteralTrailingBlankClipBounds`,
`Parse.PlainTrailingBreakRunsClipAtEof`,
`Parse.BlockKeepTabContentLastLineCountsItsOwnBreak`,
`Parse.LeadingBlankFloorsTheLiteralBlock`.

**Suite/ledger.** `L24T#2`, `A6F9`, `FP8R`, `DK3J`, `S98Z`, `R4YG`,
`A2M4`, `4QFQ`.

### 3.9 BOM content rules

**Ambiguity.** Where is a byte-order mark the stream marker, and where
is it content? Can a U+FEFF inside content survive a round trip? How do
UTF-16/32 and UTF-8 agree?

**Ruling.** A leading BOM is the stream mark and is consumed (any
encoding: UTF-8, UTF-16LE/BE, UTF-32LE/BE). A BOM after the first line —
or a second BOM directly after the mark — is **content** U+FEFF. A
stream consisting only of a BOM is the empty stream (zero documents);
a BOM as the whole first line is content when not the stream-start mark.
Because emitted raw `EF BB BF` would read back as a mark, U+FEFF is
escaped on output (`"﻿"`, Psych-compatible), and a leading content
BOM as a plain key is forced quoted; mid-token BOMs ride plain. The
UTF-16 content BOM rides like the UTF-8 one (libyaml's UTF-16 reader
drops it — a documented divergence carried by fuzz_diff).

**Spec.** §5.1 (byte order mark in c-printable), §5.2 Character
Encodings, §5.3 indicator `c-byte-order-mark`.

**Pins.** `Parse.BomCharEscapesAsUFEFF`,
`Parse.LeadingBomContentRidesQuoted`, `Parse.BomOnlyFirstLineBomIsContent`,
`Parse.Utf16ContentBomRidesLikeUtf8`,
`Parse.PushRouteLoneUtf8BomIsEmptyStream`,
`Parse.PushRouteLoneUtf16BomIsEmptyStream`,
`Parse.EncodingTwinBomOnlyFirstLineReadsTheSame`,
`StreamIter.BomOnlyUtf16SourceIsAnEmptyStream`,
`Events.RecorderFeedStripsUtf8BomLikeParse`,
`Emit.BlockKeyWithBomContentRidesSimple`,
`Parse.Utf16RoundTripThroughContinuationByte`.

**Carry (fuzz).** `yd_bom_content_divergence`, the BOM-line-start
family (r403/r404 pins), `fuzz-diff-r107-bom-late-head`, the UTF-16
BOM/NEL carries (`fuzz-diff-r431-bomutf16-composition`).

### 3.10 Tabs and indentation

**Ambiguity.** Is a tab indentation? Is it separation? What does a
leading tab before a flow collection or a block scalar line mean?

**Ruling.** Indentation is spaces only; tabs are separation (`s-separate-in-line`)
and content where content is legal (a literal's lines keep tabs; a
leading tab in content is content). Tab-handling per case follows the
suite (`DK95` valid/invalid split, `Y79Y`, `6CA3`, `Q5MG`, `96NN`,
`J3BT`, `UV7Q`, `K54U`): e.g. a top-level flow collection after a tab
parses (`6CA3`), a tab that "looks like indentation" in the invalid
positions fails (`DK95#2`, `Y79Y#4`). A tab between a flow key and its
colon defers to the engine (never the fast path), and a tab continuation
in the lenient tape defers to the engine.

**Spec.** §6.1 Indentation Spaces, §6.2 Separation Spaces, §5.5, §8.1.1
(block scalar headers).

**Pins.** `Parse.FlowKeyColonAfterTabsDefers`,
`Parse.TabContinuationInLenientTapeDefersToEngine`,
`Parse.BlockKeepTabContentLastLineCountsItsOwnBreak`,
`Parse.IndentedSeqOwnsItsColumn`, `Parse.LeadingBlankFloorsTheLiteralBlock`,
`Parse.BlockScalarHeaderTailIsBlankOrComment`,
`ParseR444.TabAfterCrContinuationDefersToEngine`,
`Parse.RootBlockScalarColZeroContentIsContent`.

**Suite/ledger.** `DK95` (`#2`, `#4`, `#5`), `Y79Y` (`#2`, `#4`, `#11`),
`6CA3`, `Q5MG`, `96NN`, `UV7Q`, `K54U`, `J3BT`.

### 3.11 Document markers, directives, bare documents

**Ambiguity.** Does a `---` / `...` line own its line? Is a bare
document after an explicit one a new document? What is required between
a directive and a document?

**Ruling.** A marker line owns its line (`---` introduces a document
start; `...` an end; a trailing comment or blank is allowed on the marker
line, same-line content is a plain value where the grammar allows).
A marker is an unconditional document boundary and resets normalization
state. A bare document after `...` is absorbed into the stream (not a
new document). Directives (`%YAML`, `%TAG`) require a document-start
marker before their document; a directive after a document end is an
error unless the footer rule is met (`9HCY`, `EB22`, `RHX7`). `%TAG`
handle/prefix validation follows libyaml (handle `!`, `!!`, or `!word!`;
prefix required; a comment needs a preceding blank; only a comment may
follow the prefix). Reserved directives are accepted (`BEC7`, `2LFX`,
`6LVF`).

**Spec.** §9.1.2 Document Markers, §9.1.3 Bare Documents, §9.1.4
Explicit Documents, §9.1.5 Directives Documents, §6.8 Directives.

**Pins.** `Parse.DocumentMarkerLineOpensNoBlockCollection`,
`Parse.BareDocumentAfterExplicitIsAbsorbedNotANewDocument`,
`Parse.DocEndMarkerOwnsItsLine`, `Parse.DocEndMarkerLoneCRBreaksTheLine`,
`Parse.DirectiveAfterDocEndMatchesAcrossChunkings`,
`Parse.TagDirectiveAllowsOnlyCommentAfterPrefix`,
`Parse.TagDirectiveHandleAndPrefixValidated`,
`Parse.MalformedDirectiveNameErrors`,
`Parse.DocMarkerResetsTheNormalizeFlowState`,
`Parse.FlowAcrossDocMarkerErrorBoundaryMatchesAcrossChunkings`,
`Parse.PlainEndsAtDocumentMarkerAfterMultibyteBreak`,
`Parse.MultipleDocuments`, `Parse.PropsOnlyDocumentThenBoundary`.

**Suite/ledger.** `7Z25`, `EB22`, `RHX7`, `9HCY`, `MUS6` / `MUS6#2`,
`BEC7` / `6LVF` / `2LFX`, `HWV9`, `UT92`, `M7A3`, `W4TN`.

### 3.12 Trailing commas and empty flow nodes

**Ambiguity.** Are trailing commas legal in YAML (RFC 8259 rejects
them)? What is an empty key or value in a flow collection?

**Ruling.** Trailing commas are legal in flow sequences and mappings
(`[138]`/`[141]`: the tail after `c-collect-entry` is optional; see
`docs/spec/yaml-grammar-citations.md`), which is one of the two-surface
differences from the JSON reader. Empty flow nodes are the empty scalar:
`[a, , b]` and `{k: }` carry null/empty values; `{? : v}` has an empty
key; a bare flow key carries a null value; a seq-pair collection key
keeps its null value (`[? {a}, : v]`).

**Spec.** §7.4.1 (`ns-s-flow-seq-entries` [138]), §7.4.2
(`ns-s-flow-map-entries` [141]), §7.2 Empty Nodes, §7.5 Flow Nodes.

**Pins.** `Parse.FlowSeqPairCollectionKeyEmptyValueKeepsNull`,
`Parse.FlowCollectionBareKeyCarriesNullValue`,
`Parse.FlowNullStyleRoundTrips`, `Parse.NullFlowSeqItemEmitsTilde`,
`Parse.EmptyKeyLineIsNotAValue`, `Parse.FlowEmptyKeyPairCompletesAcrossTheEntrySeparator`,
`Parse.NullValues`; ctest `json-suite`, `json-suite-strict` (the
JSONTestSuite expectations, where the two surfaces diverge on trailing
commas by design).

**Suite.** `5C5M`, `FRK4`, `NKF9`, `CFD4`, `8UDB`, `DFF7`.

### 3.13 Duplicate keys

**Ambiguity.** The spec says mapping keys SHOULD be unique; a parser may
accept duplicates, reject them, or last-wins them. Implementations
split: js-yaml rejects duplicate keys; Psych/libyaml accept (last-wins
for the loaded value); the validator reports duplicates.

**Ruling.** Parse **keeps every pair in order** (both pairs survive into
the DOM; `map_count` counts both; `map_get` is first-wins for lookup).
Construction APIs reject duplicate adds (`map_add` returns the duplicate
error) and `map_set` replaces. The validator reports every duplicate as
a diagnostic (`duplicate mapping key`) by the schema's canonical key
form — `0o13` and `0xB` are one key; `1` and `1.0` are distinct keys
(different tags under the core family), structurally equal collections
compare by canonical form.

**Spec.** §3.2.1.3 Node Comparison; §10.2.2/§10.3.2 tag resolution
(the canonical key form).

**Pins.** `Validate.DuplicateKeysBothFamiliesCanonicalForm`,
`Validate.DuplicateKeysEnumerateEveryMiss`,
`Mutate.DuplicateKeyRejectedSetReplaces`,
`BulkBuild.ImbalanceRejected` (the parse-side "both pairs kept,
map_get first-wins" assertion), `ValidateStream.DifferentialCorpus`
(`a: 1\na: 2\na: 3` and the canonical-form fixtures);
`test/unit/test_mapindex.cpp` (indexed lookup on duplicates).

### 3.14 Non-specific tags and tag shorthand

**Ambiguity.** What does a bare `!` mean on a scalar vs a collection?
How do `!h!` and `!!` resolve? Can a tag suffix contain indicators
(`!`, `?`, `&`, quotes) and escapes?

**Ruling.** `!` is the non-specific tag: on a scalar it resolves through
the schema (the plain-scalar typing rule); on a collection it does not
change the node's kind (`<!>` rides the collection header byte-equal on
both engines — the r335/r375 law). `!!` resolves through the `tag:yaml.org,2002:`
default prefix and `!h!` through the `%TAG` table; a suffix starting
with `!` is escaped (`!` decodes to `%21` in the emitted verbatim form);
shorthand suffix bytes need rescanning for local vs core prefixes; a
tag URI escape needs two hex digits; a URI suffix rejects a non-URI
follower. A bare tag on a flow opener is not split (`![` is a not a
default-resolvable handle).

**Spec.** §6.9.2 Node Properties, §6.8.2 Tag Directives, §7.5 Flow
Nodes; `docs/spec/yaml-grammar-citations.md`.

**Pins.** `Parse.CoreShorthandSuffixMustRescan`,
`Parse.LocalShorthandSuffixMustRescan`,
`Parse.ShorthandSuffixEscapesItsLeadingBang`,
`Parse.TagUriEscapesNeedTwoHexDigits`,
`Parse.TagSuffixRejectsNonUriFollower`,
`Parse.TagPercentEscapeRoundTrips`,
`Parse.VerbatimTagClosesSameLine`,
`Parse.Tags`, `Parse.TaggedExplicitKeyRoundTrips`,
`Parse.TaggedBlockKeyRidesTheExplicitForm`.

**Suite/ledger.** `9KAX`, `EHF6`, `F2C7`, `LE5A`, `Q88A`, `UDR7`,
`4JVG`, `PW8X`.

### 3.15 Schema typing (the four resolver planes)

**Ambiguity.** Which plain scalars are typed — `yes`/`no`, `1e3`,
sexagesimals, underscores, timestamps? This is the largest source of
implementation disagreement (1.1 vs 1.2 core), and it is a resolver
decision, not a grammar one.

**Ruling.** The parser produces scalar text verbatim; the schema plane
resolves implicit tags:
- **`12_CORE` (default)** — the YAML 1.2.2 §10.3.2 core-schema
  productions verbatim (`null`/`~`/empty, `true`/`false`, int, float incl.
  `1e3`, str).
- **`12_JSON`** — the JSON schema (§10.2): only JSON productions;
  plain non-production scalars are strings; non-string keys flagged.
- **`12_FULL`** — core plus the YAML 1.1 repository words carried
  forward: RFC3339 timestamps on untagged plains (§2.22 forms),
  the `<<` / `=` words, `!!binary` passthrough; classified against
  PyYAML's timestamp regex as the practice oracle.
- **`11_COMPAT`** — libyaml/Psych 1.1 semantics: `y/Y/yes/on/true`,
  `n/N/no/off/false`, underscores/`0b`/octal/`0x` ints, sexagesimal
  ints/floats (weight-based `60**|e-2|`), `.inf`/`.nan`, timestamps,
  `=` value, `<<` merge.

**Spec.** §10.1 Failsafe, §10.2 JSON, §10.3 Core, §10.4 Other, §10.5
Repository; YAML 1.1 type repository.

**Pins.** `Core12.SpecTables`, `Core12.QuotedAndTagged`,
`Compat11.PsychScalarScanner`, `Compat11.PsychSexagesimalWeights`,
`Resolve.TypedAccessors`, `Resolve.CompatTypedConversion`,
`Resolve.TagUriTable`, `Full12.SpecExample22Forms`,
`Full12.PyYamlTimestampDifferential`, `Full12.CoreBaseAndRepositoryWords`,
`Full12.FullVsCoreDivergence`, `Validate.JsonFamilyResolvesPlainNonProductionScalarsAsStrings`,
`Validate.JsonFamilyFlagsNonStringKeysButAcceptsStringOnes`,
`YamlCompat.TypeOrderMatchesLibyaml`, `YamlCompat.ScalarTranslation`.

## 4. The fuzz-corpus adjudication and the differential invariant

The fuzz corpus under `test/fuzz/corpus/parse/` (1025 seeds) is the
**differential-fuzzing carry corpus**: every seed is an input around
which yeptris and libyaml were made to disagree by the nightly fuzzer,
and each seed is either (a) an engine defect already fixed (the seed
pins the fix), or (b) a member of a carried family whose divergence is
a declared comparator carry in `test/fuzz/fuzz_diff.c` (the `yd_*`
arms) or the law-verifying classifier `test/fuzz/family_classify.c`
(the #1310 soup family: laws a–d, the `?`-glued/`#`/break/alias
vocabulary). A family member is carried only when the classifier
reproduces BOTH actual event dumps byte-exact; any one-byte tamper
declines (`fuzz-diff-family-classify` is the firewall).

The consensus matrix therefore treats the fuzz corpus as already
adjudicated territory: its split rows cite this section via
`scripts/consensus-matrix-adjudicated.tsv` (`fuzz__*`). A new seed is
adjudicated when it enters the corpus with its ctest pin (the nightly
drill: repro → instrument the gate → ddmin → carry → pin → corpus
sweep). The matrix reports which implementations agree per seed so new
families are visible before they are pinned.

## 5. The consensus matrix (`scripts/consensus-matrix.sh`)

**What it does.** Runs every available implementation over the
yaml-test-suite snapshot inputs (`test/port/libyaml/snapshots/*.in`,
405 inputs — the 351 suite cases plus the suite's multi-test splits)
and the fuzz corpus (1025 seeds), canonicalizes each parse, and writes
the per-input table.

**Canonical model** (`scripts/consensus/canon.h`): the YAML
representation graph's semantic content — scalar text verbatim,
sequence/mapping shape and order, aliases resolved to their target,
a cycle (alias to an active ancestor) marked `C`, an unresolved alias
`U`. Scalar styles, tags, anchors, and schema typing are deliberately
outside the grammar: the matrix is a semantics consensus, not a spelling
consensus. A cell is a 10-hex SHA-256 prefix of the canonical text,
`REJECT`, or `-` (not run).

**Statuses.** per input: the implementations' verdicts form groups; the
unique largest group is the consensus side.
- `CONSENSUS` — yeptris is in the unique largest group.
- `ADJUDICATED` — an off-consensus split whose key (or glob) is in
  `scripts/consensus-matrix-adjudicated.tsv` with a ruling reference.
- `OPEN` — anything else; **the script exits 1 on any OPEN row**.
- `NO-YEPTRIS` — yeptris did not run.

**Implementations wired (6 of the 8 the issue names).** `yeptris`
(its own DOM), `libyaml` (event stream), `libfyaml` (document tree,
pin `04e0b58`), `psych` (Ruby `Psych.parse_stream`), `ruamel`
(`compose_all`, `typ='safe'`), `js-yaml` (`FAILSAFE_SCHEMA`, 4.3.2).
Drivers live in `scripts/consensus/drv_*`. **rapidyaml and yaml-cpp
drivers are not yet wired** — the script's implementation list is
data-driven and the CI job (`consensus-matrix.yml`) runs the six.

**CI.** `.github/workflows/consensus-matrix.yml` (weekly + dispatch):
builds yeptris, runs `scripts/consensus-matrix-deps.sh` to fetch/build
libyaml and libfyaml and install ruamel.yaml and js-yaml, then runs the
matrix, writes the Markdown summary to the job summary, and uploads
`consensus-matrix.md` + `consensus-matrix.tsv` as the artifact.

**Current snapshot (local run, 0.6.121 tree, 2026-12-29).** 1430
inputs; accept counts: yeptris 1122, libyaml 1197, libfyaml 986,
psych 1129, ruamel 907, js-yaml 820 (the remainder are `REJECT`).
Rows: 1048 split across implementations; 746 `CONSENSUS`, 684
`ADJUDICATED` (51 suite rows citing `test/port/libyaml/ledger.txt`,
633 fuzz rows by the carry rule), **0 `OPEN`**. The suite split rows are
the 1.1-vs-1.2 cases (`2JQS`, `4MUZ`, `5MUD`, `HM87#2`, `L24T#2`,
`2SXE`, `W5VH`, ...): yeptris + libfyaml (and often js-yaml) follow the
suite; libyaml + psych + ruamel carry the 1.1 reading; js-yaml is the
outlier on 48 cases (duplicate keys, rejects, adjacency).

**Local invocation:**

```bash
scripts/consensus-matrix.sh   # with CONSENSUS_LIBYAML_ROOT=... etc.
# or: scripts/consensus-matrix-deps.sh && scripts/consensus-matrix.sh
```

## 6. Deferred (not in this cut of #1954)

- **Grammar-derived differential generation** — the production ×
  context harness feeding the nightly (the third deliverable of #1954).
  Not yet landed; the fuzz corpus and the suite remain the input sets.
- **rapidyaml and yaml-cpp** consensus drivers (named in #1954; six of
  eight implementations are wired).
- **Per-input adjudication for the fuzz corpus** is by the carry rule
  (§4), not by a per-seed ledger entry: new seeds are adjudicated by
  the fuzz_diff drill, not by the matrix.
