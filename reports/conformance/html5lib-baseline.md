# html5lib-tests baseline (milestone 9, before any parser change)

Corpus: vendor/html5lib-tests at 9329e64 (VENDORED.txt). Parser: src/c/html_tokenizer.c + src/c/html_tree.c at
commit a72de1d (m8.3 + vendoring), host build (tests/html5lib_tool.c, cc -O1). Harness: tests/html5lib.py.

What is compared: tokenizer token streams (adjacent characters merged, as the tests do; self-closing flag; attributes
as a dict; DOCTYPE as [name, public, system, correctness] - we report null ids and "correct" whenever a name exists).
Parse errors are NOT compared (the tokenizer does not track them). Tree construction: the "| " dump of the document
(attributes sorted; template children printed under "content"; SVG elements as "svg name"; MathML has no namespace
here, so it prints as HTML). Fragment cases (#document-fragment) are parsed the way innerHTML is today: a whole
document, body's children as the fragment, context element ignored.

Skipped (60 tokenizer, 27 tree): tokenizer cases starting in the CDATA section state (56) and xmlViolation.test (4
cases, XML-mode expectations); tree cases marked #script-off (27: pages run with scripting on).

Where the failures are (from the per-file tables below; my reading of the failure lines, not a measured breakdown):
named character references (namedEntities 2196 of 3059 tokenizer failures: only a short entity table is built in),
test3 (NULLs, DOCTYPE identifiers, script-data escapes); tree: adoption agency, tables/foster parenting, implied
tbody/tr, foreign content (svg/math), templates, fragments with a context element.

## tokenizer

| file | passed | failed | skipped | pass rate |
|---|---:|---:|---:|---:|
| contentModelFlags.test | 22 | 2 | 0 | 91.7 % |
| domjs.test | 47 | 5 | 7 | 90.4 % |
| entities.test | 79 | 1 | 0 | 98.8 % |
| escapeFlag.test | 9 | 0 | 0 | 100.0 % |
| namedEntities.test | 2014 | 2196 | 0 | 47.8 % |
| numericEntities.test | 336 | 0 | 0 | 100.0 % |
| pendingSpecChanges.test | 1 | 0 | 0 | 100.0 % |
| test1.test | 61 | 8 | 0 | 88.4 % |
| test2.test | 31 | 14 | 0 | 68.9 % |
| test3.test | 916 | 821 | 49 | 52.7 % |
| test4.test | 74 | 11 | 0 | 87.1 % |
| unicodeChars.test | 323 | 0 | 0 | 100.0 % |
| unicodeCharsProblematic.test | 4 | 1 | 0 | 80.0 % |
| xmlViolation.test | 0 | 0 | 4 | - |
| **total** | 3917 | 3059 | 60 | 56.1 % |

## tree

| file | passed | failed | skipped | pass rate |
|---|---:|---:|---:|---:|
| adoption01.dat | 1 | 17 | 0 | 5.6 % |
| adoption02.dat | 0 | 3 | 0 | 0.0 % |
| blocks.dat | 47 | 1 | 0 | 97.9 % |
| comments01.dat | 16 | 0 | 0 | 100.0 % |
| doctype01.dat | 21 | 16 | 0 | 56.8 % |
| domjs-unsafe.dat | 27 | 22 | 0 | 55.1 % |
| entities01.dat | 73 | 2 | 0 | 97.3 % |
| entities02.dat | 18 | 8 | 0 | 69.2 % |
| foreign-fragment.dat | 44 | 22 | 0 | 66.7 % |
| html5test-com.dat | 16 | 8 | 0 | 66.7 % |
| inbody01.dat | 4 | 0 | 0 | 100.0 % |
| isindex.dat | 4 | 0 | 0 | 100.0 % |
| main-element.dat | 2 | 1 | 0 | 66.7 % |
| math.dat | 0 | 8 | 0 | 0.0 % |
| menuitem-element.dat | 19 | 1 | 0 | 95.0 % |
| namespace-sensitivity.dat | 0 | 1 | 0 | 0.0 % |
| noscript01.dat | 0 | 0 | 18 | - |
| pending-spec-changes-plain-text-unsafe.dat | 0 | 1 | 0 | 0.0 % |
| pending-spec-changes.dat | 0 | 3 | 0 | 0.0 % |
| plain-text-unsafe.dat | 7 | 26 | 0 | 21.2 % |
| quirks01.dat | 0 | 4 | 0 | 0.0 % |
| ruby.dat | 5 | 16 | 0 | 23.8 % |
| scriptdata01.dat | 17 | 9 | 0 | 65.4 % |
| search-element.dat | 2 | 1 | 0 | 66.7 % |
| svg.dat | 0 | 8 | 0 | 0.0 % |
| tables01.dat | 1 | 18 | 0 | 5.3 % |
| template.dat | 80 | 32 | 0 | 71.4 % |
| tests1.dat | 68 | 44 | 0 | 60.7 % |
| tests10.dat | 0 | 54 | 0 | 0.0 % |
| tests11.dat | 0 | 13 | 0 | 0.0 % |
| tests12.dat | 0 | 2 | 0 | 0.0 % |
| tests14.dat | 5 | 2 | 0 | 71.4 % |
| tests15.dat | 1 | 13 | 0 | 7.1 % |
| tests16.dat | 144 | 47 | 6 | 75.4 % |
| tests17.dat | 0 | 13 | 0 | 0.0 % |
| tests18.dat | 13 | 22 | 1 | 37.1 % |
| tests19.dat | 24 | 79 | 0 | 23.3 % |
| tests2.dat | 40 | 23 | 0 | 63.5 % |
| tests20.dat | 44 | 20 | 0 | 68.8 % |
| tests21.dat | 1 | 22 | 0 | 4.3 % |
| tests22.dat | 0 | 5 | 0 | 0.0 % |
| tests23.dat | 0 | 5 | 0 | 0.0 % |
| tests24.dat | 0 | 8 | 0 | 0.0 % |
| tests25.dat | 22 | 4 | 0 | 84.6 % |
| tests26.dat | 1 | 19 | 0 | 5.0 % |
| tests3.dat | 20 | 4 | 0 | 83.3 % |
| tests4.dat | 2 | 7 | 0 | 22.2 % |
| tests5.dat | 13 | 3 | 1 | 81.2 % |
| tests6.dat | 23 | 29 | 0 | 44.2 % |
| tests7.dat | 19 | 15 | 0 | 55.9 % |
| tests8.dat | 4 | 6 | 0 | 40.0 % |
| tests9.dat | 0 | 27 | 0 | 0.0 % |
| tests_innerHTML_1.dat | 26 | 55 | 0 | 32.1 % |
| tricky01.dat | 0 | 9 | 0 | 0.0 % |
| void-in-phrasing.dat | 13 | 0 | 0 | 100.0 % |
| webkit01.dat | 26 | 26 | 0 | 50.0 % |
| webkit02.dat | 13 | 35 | 1 | 27.1 % |
| **total** | 926 | 839 | 27 | 52.5 % |
