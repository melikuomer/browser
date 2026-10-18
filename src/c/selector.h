// CSS selectors: one parser and one matcher for querySelector(All) and for stylesheets.
//
// Supported: tag, *, #id, .class, [attr], [attr=v], [attr^=v], [attr$=v], [attr*=v],
// [attr~=v], [attr|=v] (values quoted or not), combinators descendant, >, +, ~, comma lists,
// :first-child :last-child :only-child :nth-child(an+b) :nth-last-child(an+b) :not(compound)
// :root :empty :link :visited (both = a[href]) :checked :disabled :enabled, and :hover
// :focus :active :focus-within :focus-visible :target (parsed, never match: there is no
// pointer hover here). ::before/::after (and :before/:after) as pseudo-elements. Anything
// else, escapes included, is a parse error: querySelector turns it into a SyntaxError, a
// stylesheet drops the rule, which is what the CSS spec asks.
//
// Storage: parts, compounds and complexes are plain arrays indexed by uint32, so the same
// matcher runs over a SelectorList on the stack (querySelector, one call) and over a page's
// stylesheet arrays in its arena (css.h). Names point into the parsed text, which must
// outlive every match against them.
#ifndef BROWSER_SELECTOR_H
#define BROWSER_SELECTOR_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

#define SELECTOR_MAXIMUM_PARTS 64
#define SELECTOR_MAXIMUM_COMPOUNDS 32
#define SELECTOR_MAXIMUM_COMPLEX 16

typedef enum SelectorPartKind {
    SELECTOR_TAG,
    SELECTOR_ID,
    SELECTOR_CLASS,
    SELECTOR_ATTRIBUTE_EXISTS,
    SELECTOR_ATTRIBUTE_EQUALS,
    SELECTOR_ATTRIBUTE_PREFIX,     // ^=
    SELECTOR_ATTRIBUTE_SUFFIX,     // $=
    SELECTOR_ATTRIBUTE_SUBSTRING,  // *=
    SELECTOR_ATTRIBUTE_WORD,       // ~=
    SELECTOR_ATTRIBUTE_DASH,       // |=
    SELECTOR_FIRST_CHILD,
    SELECTOR_LAST_CHILD,
    SELECTOR_ONLY_CHILD,
    SELECTOR_NTH_CHILD,            // a, b
    SELECTOR_NTH_LAST_CHILD,       // a, b
    SELECTOR_NOT,                  // the next `b` parts are its compound
    SELECTOR_ROOT,
    SELECTOR_EMPTY,
    SELECTOR_LINK,
    SELECTOR_CHECKED,
    SELECTOR_DISABLED,
    SELECTOR_ENABLED,
    SELECTOR_NEVER,                // :hover and friends
    SELECTOR_PSEUDO_BEFORE,
    SELECTOR_PSEUDO_AFTER,
} SelectorPartKind;

typedef struct SelectorPart {
    uint8_t kind;  // SelectorPartKind
    const char *name;
    uint32_t name_length;
    const char *value;
    uint32_t value_length;
    int32_t a;     // :nth-*: a of an+b
    int32_t b;     // :nth-*: b; :not: how many parts follow as its argument
} SelectorPart;

enum {
    COMBINATOR_NONE = 0,  // leftmost compound
    COMBINATOR_DESCENDANT,
    COMBINATOR_CHILD,
    COMBINATOR_ADJACENT,  // +
    COMBINATOR_SIBLING,   // ~
};

// combinator joins this compound to the one on its left.
typedef struct SelectorCompound {
    uint32_t first_part;
    uint16_t part_count;  // 0 means "*"
    uint8_t combinator;
} SelectorCompound;

typedef struct SelectorComplex {
    uint32_t first_compound;
    uint16_t compound_count;
    uint8_t pseudo_element;  // 0, SELECTOR_PSEUDO_BEFORE or SELECTOR_PSEUDO_AFTER (on the last compound)
    uint32_t specificity;    // ids << 20 | classes << 10 | tags
} SelectorComplex;

typedef struct SelectorList {
    SelectorPart parts[SELECTOR_MAXIMUM_PARTS];
    SelectorCompound compounds[SELECTOR_MAXIMUM_COMPOUNDS];
    SelectorComplex complexes[SELECTOR_MAXIMUM_COMPLEX];
    uint32_t part_count;
    uint32_t compound_count;
    uint32_t complex_count;
} SelectorList;

// 0 on success, -1 for anything outside the supported set (or past the limits).
int selector_parse(const char *text, size_t length, SelectorList *list);

// Does element match any selector in the list? Selectors with a pseudo-element never match
// an element (querySelector semantics).
int selector_matches(const Document *document, const SelectorList *list, uint32_t element);

// One complex selector over plain arrays (stylesheets). Ignores its pseudo-element: the
// caller decides whether it is styling the element or its ::before/::after.
int selector_complex_matches(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                             const SelectorComplex *complex, uint32_t element);

// First element below root (root itself excluded) in tree order that matches, or NODE_NONE.
uint32_t selector_query_first(const Document *document, const SelectorList *list, uint32_t root);

#endif
