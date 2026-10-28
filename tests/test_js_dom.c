// DOM reads and mutations from script, against tests/fixtures/dom_page.html: real QuickJS,
// real bindings, the real arena, and layout to show the mutations reach the display list.
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static const char *fixtures;
static JsProcess *process;

static JsTab *fixture_tab(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "dom_page.html"), "file:///dom_page.html");
    return tab;
}

static void test_document(void)
{
    JsTab *tab = fixture_tab();
    check(evaluates_to(tab, "document.title", "DOM fixture"), "title_collapsed", NULL);
    check(evaluates_to(tab, "document.body.tagName", "BODY"), "body", NULL);
    check(evaluates_to(tab, "document.documentElement.tagName", "HTML"), "document_element", NULL);
    check(evaluates_to(tab, "document.head.firstChild.tagName", "TITLE"), "head", NULL);
    check(evaluates_to(tab, "document.nodeType + ' ' + document.nodeName", "9 #document"), "document_node_type", NULL);
    check(evaluates_to(tab, "document.getElementById('main').className", "content"), "get_element_by_id", NULL);
    check(evaluates_to(tab, "document.getElementById('nope')", "null"), "get_element_by_id_missing", NULL);
    check(evaluates_to(tab, "document.body === document.body", "true"), "wrapper_identity", NULL);
    check(evaluates_to(tab, "document.getElementById('main') === document.querySelector('#main')", "true"), "wrapper_identity_across_calls", NULL);
    check(evaluates_to(tab, "window === globalThis && self === window && window.document === document", "true"), "window_self", NULL);
    {
        check(evaluates_to(tab, "document.title = 'New  title'; document.title", "New title"), "title_set", NULL);
        size_t length;
        char *title = document_title(js_tab_document(tab), &length);
        check(title && strcmp(title, "New title") == 0, "title_set_reaches_arena", title);
        document_release(js_tab_document(tab), title);
    }
    js_tab_destroy(tab);

    // A page with no <title>: setting one creates it in <head>.
    tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x", 4), "about:blank");
    check(evaluates_to(tab, "document.title", ""), "title_missing_is_empty", NULL);
    check(evaluates_to(tab, "document.title = 'Made'; document.head.firstChild.tagName + ':' + document.title", "TITLE:Made"),
          "title_created_in_head", NULL);
    js_tab_destroy(tab);
}

static void test_queries(void)
{
    JsTab *tab = fixture_tab();
    check(evaluates_to(tab, "document.querySelectorAll('.item').length", "3"), "query_all_count", NULL);
    check(evaluates_to(tab, "document.querySelectorAll('#list > li').map(e => e.textContent).join()", "one,two,three"),
          "query_all_document_order", NULL);
    check(evaluates_to(tab, "document.querySelector('li.done').textContent", "two"), "query_first", NULL);
    check(evaluates_to(tab, "document.querySelector('blink')", "null"), "query_none", NULL);
    check(evaluates_to(tab, "document.getElementById('main').querySelectorAll('p').length", "2"), "element_query_scoped", NULL);
    check(evaluates_to(tab, "document.getElementById('side').querySelector('li')", "null"), "element_query_excludes_outside", NULL);
    check(throws_with(tab, "document.querySelector('li::marker')", "SyntaxError"), "query_unsupported_throws", NULL);
    check(evaluates_to(tab, "try { document.querySelector('a:unknown') } catch (e) { e.name }", "SyntaxError"), "query_error_name", NULL);
    // #126: GitLab passes querySelectorAll an array of 26 class selectors (WebIDL makes it one comma list),
    // past the 16 complex selectors one SelectorList holds; it threw "unsupported selector" and the page's
    // callout setup stopped. Long lists match like short ones, in document order, for matches/closest too.
    check(evaluates_to(tab, "var many = []; for (var index = 0; index < 30; index++) many.push('.none' + index); many.push('.item');"
                            "[document.querySelectorAll(many).length, document.querySelector(many.join(', ')).textContent,"
                            " document.querySelector('li.done').matches(many.join()), document.querySelector('li.done').closest(['.nope', '#list'].concat(many.slice(0, 20))).id,"
                            " document.querySelectorAll(many.concat(['#list > li', 'li:not(.a, .b)'])).length].join()",
                       "3,one,true,list,3"),
          "query_long_selector_lists", NULL);
    check(evaluates_to(tab, "var bad = []; for (var index = 0; index < 20; index++) bad.push('.x' + index); bad.push('a:unknown');"
                            "try { document.querySelectorAll(bad); 'no error' } catch (e) { e.name }", "SyntaxError"),
          "query_long_list_with_bad_selector_throws", NULL);
    js_tab_destroy(tab);
}

static void test_reading(void)
{
    JsTab *tab = fixture_tab();
    check(evaluates_to(tab, "document.querySelector('.intro').textContent", "First bold paragraph."), "text_content_get", NULL);
    check(evaluates_to(tab, "document.getElementById('list').innerHTML",
                       "<li class=\"item\">one</li><li class=\"item done\">two</li><li class=\"item\">three</li>"),
          "inner_html_get", NULL);
    check(evaluates_to(tab, "document.getElementById('heading').id + '|' + document.getElementById('heading').className", "heading|title big"),
          "id_and_class_name", NULL);
    check(evaluates_to(tab, "document.getElementById('link').getAttribute('HREF')", "/next"), "get_attribute_case_insensitive", NULL);
    check(evaluates_to(tab, "document.getElementById('link').getAttribute('title')", "null"), "get_attribute_missing", NULL);
    check(evaluates_to(tab, "document.getElementById('list').children.length + ' ' + document.getElementById('main').childNodes.length",
                       "3 7"),
          "children_vs_child_nodes", NULL);
    check(evaluates_to(tab, "var li = document.querySelector('li.done'); li.parentNode.id + li.previousSibling.textContent + li.nextSibling.textContent",
                       "listonethree"),
          "tree_navigation", NULL);
    check(evaluates_to(tab, "document.getElementById('main').firstElementChild.className", "intro"), "first_element_child", NULL);
    check(evaluates_to(tab, "document.getElementById('main').firstChild.nodeType + document.getElementById('main').firstChild.nodeName",
                       "3#text"),
          "text_node_type", NULL);
    check(evaluates_to(tab, "document.getElementById('main').contains(document.querySelector('b'))", "true"), "contains", NULL);
    check(evaluates_to(tab, "document.getElementById('side').contains(document.querySelector('b'))", "false"), "contains_not", NULL);
    js_tab_destroy(tab);
}

static void test_mutation(void)
{
    JsTab *tab = fixture_tab();
    Document *document = js_tab_document(tab);
    js_tab_take_dirty(tab);
    check(evaluates_to(tab, "var p = document.createElement('P'); p.textContent = 'added by script'; document.body.appendChild(p) === p", "true"),
          "create_and_append", NULL);
    check(layout_shows(document, "added by script"), "append_reaches_layout", NULL);
    check(js_tab_take_dirty(tab) == 1, "mutation_sets_dirty", NULL);
    check(js_tab_take_dirty(tab) == 0, "dirty_taken_once", NULL);
    check(evaluates_to(tab, "for (var i = 0; i < 1000; i++) document.body.appendChild(document.createTextNode(' t' + i)); 'ok'", "ok"),
          "thousand_appends", NULL);
    check(js_tab_take_dirty(tab) == 1 && js_tab_take_dirty(tab) == 0, "thousand_appends_one_dirty", NULL);
    check(evaluates_to(tab, "document.createElement('my-widget').tagName", "MY-WIDGET"), "custom_element_name", NULL);
    check(throws_with(tab, "document.createElement('a b')", "InvalidCharacterError"), "create_element_invalid_name", NULL);

    // Moving: appendChild of an attached node moves it.
    check(evaluates_to(tab, "var side = document.getElementById('side'); var b = document.querySelector('b'); side.appendChild(b); "
                            "document.querySelector('.intro').textContent + '|' + side.textContent",
                       "First  paragraph.|side textbold"),
          "append_moves", NULL);
    check(evaluates_to(tab, "var list = document.getElementById('list'); var x = document.createElement('li'); x.textContent = 'zero'; "
                            "list.insertBefore(x, list.firstChild); list.children.map(e => e.textContent).join()",
                       "zero,one,two,three"),
          "insert_before_first", NULL);
    check(evaluates_to(tab, "var y = document.createElement('li'); y.textContent = 'four'; list.insertBefore(y, null); list.lastChild.textContent",
                       "four"),
          "insert_before_null_appends", NULL);
    check(evaluates_to(tab, "list.removeChild(list.firstChild).textContent + ' ' + list.children.length", "zero 4"), "remove_child", NULL);
    check(throws_with(tab, "list.removeChild(document.body)", "NotFoundError"), "remove_child_not_child", NULL);
    check(throws_with(tab, "list.insertBefore(document.createElement('li'), document.body)", "NotFoundError"), "insert_before_bad_reference", NULL);
    check(evaluates_to(tab, "var gone = document.querySelector('li.done'); gone.remove(); gone.parentNode === null && list.children.length === 3",
                       "true"),
          "remove", NULL);
    check(evaluates_to(tab, "gone.remove(); 'twice ok'", "twice ok"), "remove_detached_is_noop", NULL);
    check(throws_with(tab, "document.getElementById('main').appendChild(document.body)", "HierarchyRequestError"), "append_ancestor_throws",
          NULL);
    check(throws_with(tab, "document.createTextNode('a').appendChild(document.createElement('b'))", "HierarchyRequestError"),
          "append_into_text_throws", NULL);
    check(throws_with(tab, "document.body.appendChild(document)", "HierarchyRequestError"), "append_document_throws", NULL);
    check(throws_with(tab, "document.body.appendChild({})", "not a DOM node"), "append_non_node_throws", NULL);

    // Attributes.
    check(evaluates_to(tab, "var h = document.getElementById('heading'); h.setAttribute('Data-X', '1'); h.getAttribute('data-x') + h.hasAttribute('DATA-X')",
                       "1true"),
          "set_attribute_lowercases", NULL);
    check(evaluates_to(tab, "h.setAttribute('data-x', '2'); h.getAttribute('data-x')", "2"), "set_attribute_replaces", NULL);
    check(evaluates_to(tab, "h.removeAttribute('data-x'); h.hasAttribute('data-x') + ' ' + h.getAttribute('id')", "false heading"),
          "remove_attribute_keeps_others", NULL);
    check(throws_with(tab, "h.setAttribute('a b', 'x')", "InvalidCharacterError"), "set_attribute_invalid_name", NULL);
    check(evaluates_to(tab, "h.id = 'renamed'; document.getElementById('renamed') === h && document.getElementById('heading') === null", "true"),
          "id_setter", NULL);
    check(evaluates_to(tab, "h.className = 'a  b'; h.getAttribute('class')", "a  b"), "class_name_setter", NULL);

    // Text and HTML.
    check(evaluates_to(tab, "var s = document.getElementById('side'); s.textContent = '<a & b>'; s.innerHTML", "&lt;a &amp; b&gt;"),
          "text_content_set_escapes_in_html", NULL);
    check(evaluates_to(tab, "s.childNodes.length + ' ' + s.firstChild.data", "1 <a & b>"), "text_content_set_one_text_node", NULL);
    check(evaluates_to(tab, "s.textContent = ''; s.childNodes.length", "0"), "text_content_empty_removes_all", NULL);
    check(evaluates_to(tab, "s.innerHTML = '<li>a</li><li>b <i>c</i></li>'; s.children.length + ' ' + s.lastChild.innerHTML", "2 b <i>c</i>"),
          "inner_html_set", NULL);
    check(evaluates_to(tab, "s.innerHTML = '<script>throw 1</script><p title=\"q&quot;\">y</p>'; s.children.map(e => e.tagName).join() + ' ' + s.innerHTML",
                       "SCRIPT,P <script>throw 1</script><p title=\"q&quot;\">y</p>"),
          "inner_html_script_kept_not_run", NULL);
    check(evaluates_to(tab, "s.innerHTML = '  lead<br>tail'; s.childNodes.length + ' ' + s.innerHTML", "3   lead<br>tail"),
          "inner_html_leading_space_and_void", NULL);
    check(evaluates_to(tab, "var t = document.createTextNode('x'); t.data = 'changed'; t.textContent", "changed"), "text_data_set", NULL);
    check(layout_shows(document, "lead"), "inner_html_reaches_layout", NULL);

    // classList.
    check(evaluates_to(tab, "var c = document.createElement('div'); c.className = ' a b  a '; c.classList.add('c', 'b'); c.className", "a b c"),
          "class_list_add_dedupes", NULL);
    check(evaluates_to(tab, "c.classList.remove('a', 'zzz'); c.className + ' ' + c.classList.length", "b c 2"), "class_list_remove", NULL);
    check(evaluates_to(tab, "[c.classList.toggle('d'), c.classList.toggle('b'), c.className].join()", "true,false,c d"), "class_list_toggle",
          NULL);
    check(evaluates_to(tab, "[c.classList.toggle('c', true), c.classList.toggle('x', false), c.className].join()", "true,false,c d"),
          "class_list_toggle_force", NULL);
    check(evaluates_to(tab, "c.classList.contains('d') + ' ' + c.classList.contains('dd')", "true false"), "class_list_contains", NULL);
    check(throws_with(tab, "c.classList.add('a b')", "InvalidCharacterError"), "class_list_whitespace_throws", NULL);
    check(throws_with(tab, "c.classList.add('')", "SyntaxError"), "class_list_empty_throws", NULL);

    // style.display, the one style hook.
    check(layout_shows(document, "Hello"), "heading_shown", NULL);
    check(evaluates_to(tab, "h.style.display = 'none'; h.style.display", "none"), "display_none_get", NULL);
    check(!layout_shows(document, "Hello"), "display_none_hides_in_layout", NULL);
    check(evaluates_to(tab, "h.style.display = ''; h.style.display", ""), "display_cleared", NULL);
    check(layout_shows(document, "Hello"), "display_cleared_shows", NULL);
    // m8: element.style keeps what was set (it used to know only 'none'), as browsers do.
    check(evaluates_to(tab, "h.style.display = ' NONE '; h.style.display = 'block'; h.style.display", "block"), "display_other_value_shows", NULL);

    // #55: an invalid value for a known property changes nothing (CSSOM "set a CSS
    // declaration" parses first); m11 stored whatever background-* it was given.
    check(evaluates_to(tab, "h.style.backgroundImage = 'url(a.png)'; h.style.backgroundImage = 'none, auto'; h.style.backgroundImage", "url(a.png)"),
          "background_image_invalid_ignored", NULL);
    check(evaluates_to(tab, "h.style.backgroundImage = ''; h.style.backgroundImage = 'radial-gradient(circle -10px at center, red, blue)'; "
                            "h.style.getPropertyValue('background-image')", ""),
          "background_image_negative_radius_refused", NULL);
    check(evaluates_to(tab, "h.style.backgroundImage = 'cross-fade(101% red, green)'; h.style.backgroundImage", ""), "background_image_cross_fade_percent_refused",
          NULL);
    check(evaluates_to(tab, "h.style.backgroundImage = 'light-dark(\"a.png\", \"b.png\")'; h.style.backgroundImage", ""),
          "background_image_light_dark_strings_refused", NULL);
    check(evaluates_to(tab, "h.style.backgroundImage = 'none, url(\"x\")'; h.style.backgroundImage", "none, url(\"x\")"), "background_image_valid_kept", NULL);
    check(evaluates_to(tab, "h.style.backgroundPosition = 'left right'; h.style.backgroundPosition", ""), "background_position_two_horizontal_refused", NULL);
    check(evaluates_to(tab, "h.style.backgroundPosition = 'right 7% 50%'; h.style.backgroundPosition", ""), "background_position_three_value_offset_refused",
          NULL);
    check(evaluates_to(tab, "h.style.backgroundPosition = 'center right 7%'; h.style.backgroundPosition", "center right 7%"), "background_position_valid_kept",
          NULL);

    check(tree_is_consistent(document), "tree_consistent_after_mutations", NULL);
    js_tab_destroy(tab);
}

// Script cannot nest the tree past the cap the parser keeps, which layout's recursion
// relies on.
static void test_depth_cap(void)
{
    JsTab *tab = js_tab_create(process);
    check(throws_with(tab, "var node = document.body; for (var i = 0; i < 600; i++) { var d = document.createElement('div'); node.appendChild(d); node = d; }",
                      "HierarchyRequestError"),
          "deep_chain_refused", NULL);
    int threw;
    char *depth = evaluate(tab, "var n = 0; for (var e = node; e; e = e.parentNode) n++; n", &threw);
    check(!threw && depth && atoi(depth) <= DOM_MAXIMUM_DEPTH + 1, "deep_chain_capped", depth);
    free(depth);
    // A detached deep subtree cannot be grafted under a deep parent either.
    check(throws_with(tab, "var top = document.createElement('div'); var at = top; for (var i = 0; i < 400; i++) { var d = document.createElement('div'); at.appendChild(d); at = d; } "
                           "node.parentNode.parentNode.appendChild(top)",
                      "HierarchyRequestError"),
          "deep_subtree_graft_refused", NULL);
    check(tree_is_consistent(js_tab_document(tab)), "tree_consistent_after_refusals", NULL);
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    process = js_process_create();
    test_document();
    test_queries();
    test_reading();
    test_mutation();
    test_depth_cap();
    js_process_destroy(process);
    return check_summary("js_dom");
}
