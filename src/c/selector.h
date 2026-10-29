// CSS selectors: one parser and one matcher for querySelector(All) and for stylesheets.
//
// Supported: tag, *, #id, .class, [attr], [attr=v], [attr^=v], [attr$=v], [attr*=v],
// [attr~=v], [attr|=v] (values quoted or not), combinators descendant, >, +, ~, comma lists,
// :first-child :last-child :only-child :nth-child(an+b) :nth-last-child(an+b), the -of-type
// forms, :not(list) :is(list) :where(list) :matches/:-webkit-any(list) :has(relative list),
// :root :scope :empty :link :any-link :checked :disabled :enabled :required :optional
// :placeholder-shown :defined, :host and :host(list) (shadow tree sheets only; see
// selector_complex_matches_in), and :hover :focus :active :focus-within :focus-visible
// :target :visited (parsed, never match: there is no pointer hover or history here).
// ::before/::after (and :before/:after) as pseudo-elements. CSS escapes in names and strings
// ([ng\:jq], .md\:flex, #\31 23, "a\"b"), and the attribute flags i and s. Anything else is
// a parse error: querySelector turns it into a SyntaxError, a stylesheet drops the rule,
// which is what the CSS spec asks.
//
// Nested lists (:is, :not(list), :has): their compounds live in the same compounds array as
// everything else, after the top-level ones, in runs; a run's compounds each start a new
// complex where `leading` is set. The part holds the run as a = first compound index, b =
// compound count (absolute indices: css.c rebases them when it copies a selector).
//
// Storage: parts, compounds and complexes are plain arrays indexed by uint32, so the same
// matcher runs over a SelectorList on the stack (querySelector, one call) and over a page's
// stylesheet arrays in its arena (css.h). Names point into the parsed text, which must
// outlive every match against them; a name or string that had escapes in it is decoded into
// the list's own `unescaped` buffer instead and points there (css.c copies those bytes into
// its arena along with the parts).
#ifndef BROWSER_SELECTOR_H
#define BROWSER_SELECTOR_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

#define SELECTOR_MAXIMUM_PARTS 64
#define SELECTOR_MAXIMUM_COMPOUNDS 32
#define SELECTOR_MAXIMUM_COMPLEX 16
// Decoded bytes of every escaped name and string of one list. Escapes are rare and short
// (Tailwind's longest class names decode to under 100 bytes); past this the selector is refused.
#define SELECTOR_MAXIMUM_UNESCAPED 256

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
    SELECTOR_IS,                   // :is/:where/:matches/:-webkit-any: a, b = the nested run
    SELECTOR_NOT_LIST,             // :not(complex list): a, b = the nested run
    SELECTOR_HAS,                  // :has(relative list): a, b = the nested run
    SELECTOR_FIRST_OF_TYPE,
    SELECTOR_LAST_OF_TYPE,
    SELECTOR_ONLY_OF_TYPE,
    SELECTOR_NTH_OF_TYPE,          // a, b
    SELECTOR_NTH_LAST_OF_TYPE,     // a, b
    SELECTOR_SCOPE,                // querySelector's element; :root elsewhere
    SELECTOR_PLACEHOLDER_SHOWN,
    SELECTOR_REQUIRED,
    SELECTOR_OPTIONAL,
    SELECTOR_ALWAYS,               // :defined (every element here is defined)
    SELECTOR_HOST,                 // :host (b = 0) or :host(compound list) (a, b = the nested run):
                                   // matches the shadow host its rule's sheet belongs to
    SELECTOR_LANG,                 // :lang(ranges): value = the argument text
    SELECTOR_DIR,                  // :dir(ltr|rtl): a = 1 for rtl
    SELECTOR_PSEUDO_FIRST_LETTER,  // ::first-letter (pseudo_element only, never a part)
} SelectorPartKind;

typedef struct SelectorPart {
    uint8_t kind;  // SelectorPartKind
    uint16_t tag;  // SELECTOR_TAG: the TagId when the name is a known tag, else TAG_UNKNOWN (0)
    uint32_t hash; // SELECTOR_CLASS: selector_name_hash of the name (fits in what was padding)
    const char *name;
    uint32_t name_length;
    const char *value;
    uint32_t value_length;
    int32_t a;     // :nth-*: a of an+b; attribute value tests: 1 for the i flag (ASCII case folded)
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
    // Nested runs only: this compound starts a complex of the run. For :has its combinator
    // is how that complex relates to the element being tested (the anchor); otherwise NONE.
    uint8_t leading;
} SelectorCompound;

typedef struct SelectorComplex {
    uint32_t first_compound;
    uint16_t compound_count;
    uint8_t pseudo_element;  // 0, SELECTOR_PSEUDO_BEFORE, _AFTER or _FIRST_LETTER (on the last compound)
    uint32_t specificity;    // ids << 20 | classes << 10 | tags
} SelectorComplex;

// Per-element facts the matcher would otherwise dig out of the attribute list on every test:
// a descendant selector re-reads every ancestor's id and class, thousands of times per page.
// style_compute builds one for its walk and hangs it on Document.selector_cache; NULL
// everywhere else (querySelector from script reads the attributes as before). Indexed by node.
typedef struct SelectorCache {
    const char **id_value;
    const uint32_t *id_length;
    const char **class_value;
    const uint32_t *class_length;
    const uint32_t *class_first;  // into class_hashes
    const uint32_t *class_count;
    const uint32_t *class_hashes; // selector_name_hash of each class name, in attribute order
} SelectorCache;

// FNV-1a, never 0. Class names compare case-sensitively, so no folding.
uint32_t selector_name_hash(const char *name, size_t length);

typedef struct SelectorList {
    SelectorPart parts[SELECTOR_MAXIMUM_PARTS];
    SelectorCompound compounds[SELECTOR_MAXIMUM_COMPOUNDS];
    SelectorComplex complexes[SELECTOR_MAXIMUM_COMPLEX];
    uint32_t part_count;
    uint32_t compound_count;
    uint32_t complex_count;
    char unescaped[SELECTOR_MAXIMUM_UNESCAPED];
    uint32_t unescaped_length;
} SelectorList;

// 0 on success, -1 for anything outside the supported set (or past the limits).
int selector_parse(const char *text, size_t length, SelectorList *list);

// Does element match any selector in the list? Selectors with a pseudo-element never match
// an element (querySelector semantics). scope is what :scope matches (querySelector's
// element), NODE_NONE for the root.
int selector_matches(const Document *document, const SelectorList *list, uint32_t element);
int selector_matches_scoped(const Document *document, const SelectorList *list, uint32_t element, uint32_t scope);

// One complex selector over plain arrays (stylesheets). Ignores its pseudo-element: the
// caller decides whether it is styling the element or its ::before/::after.
int selector_complex_matches(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                             const SelectorComplex *complex, uint32_t element);
// The same for a rule from a shadow tree's sheet: shadow_host is that tree's host, which
// :host matches and which a descendant/child combinator reaches from the tree's top
// (NODE_NONE: a document rule, where :host never matches).
int selector_complex_matches_in(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                                const SelectorComplex *complex, uint32_t element, uint32_t shadow_host);

// First element below root (root itself excluded) in tree order that matches, or NODE_NONE.
// :scope is root.
uint32_t selector_query_first(const Document *document, const SelectorList *list, uint32_t root);

#endif
