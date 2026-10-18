// CSS selectors for querySelector(All) and matching, the simple subset only:
//   tag, *, #id, .class, [attr], [attr=value] / [attr="value"] / [attr='value'],
//   descendant (whitespace) and child (>) combinators, comma lists.
// Anything else (pseudo-classes, +, ~, attribute operators, escapes) is a parse error,
// which the bindings turn into a SyntaxError so a page sees the refusal rather than a
// silently wrong match.
//
// Lifetime: a SelectorList is frame-of-one-call scratch. Its names point into the text it
// was parsed from, which must outlive every match against it.
#ifndef BROWSER_SELECTOR_H
#define BROWSER_SELECTOR_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

// Fixed limits keep a parsed list on the stack (about 2 KB). A real page's selector is a
// handful of parts; past these the selector is refused like an unsupported one.
#define SELECTOR_MAXIMUM_PARTS 64
#define SELECTOR_MAXIMUM_COMPOUNDS 32
#define SELECTOR_MAXIMUM_COMPLEX 16

typedef enum SelectorPartKind {
    SELECTOR_TAG,
    SELECTOR_ID,
    SELECTOR_CLASS,
    SELECTOR_ATTRIBUTE_EXISTS,
    SELECTOR_ATTRIBUTE_EQUALS,
} SelectorPartKind;

typedef struct SelectorPart {
    uint8_t kind;  // SelectorPartKind
    const char *name;
    uint32_t name_length;
    const char *value;
    uint32_t value_length;
} SelectorPart;

enum {
    COMBINATOR_NONE = 0,      // leftmost compound
    COMBINATOR_DESCENDANT,
    COMBINATOR_CHILD,
};

// Compound selectors of one complex selector, left to right. combinator joins this
// compound to the one on its left.
typedef struct SelectorCompound {
    uint8_t first_part;
    uint8_t part_count;  // 0 means "*"
    uint8_t combinator;
} SelectorCompound;

typedef struct SelectorComplex {
    uint8_t first_compound;
    uint8_t compound_count;
} SelectorComplex;

typedef struct SelectorList {
    SelectorPart parts[SELECTOR_MAXIMUM_PARTS];
    SelectorCompound compounds[SELECTOR_MAXIMUM_COMPOUNDS];
    SelectorComplex complexes[SELECTOR_MAXIMUM_COMPLEX];
    uint32_t part_count;
    uint32_t compound_count;
    uint32_t complex_count;
} SelectorList;

// 0 on success, -1 for anything outside the subset (or past the limits).
int selector_parse(const char *text, size_t length, SelectorList *list);

// Does element match any selector in the list?
int selector_matches(const Document *document, const SelectorList *list, uint32_t element);

// First element below root (root itself excluded) in tree order that matches, or NODE_NONE.
uint32_t selector_query_first(const Document *document, const SelectorList *list, uint32_t root);

#endif
