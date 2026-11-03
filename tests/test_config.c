// The config tree (#86, src/c/config.c): the grammar and its refusals, the resolution order,
// generations, and the user's file written back with its comments.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"

static ConfigTree *parse(const char *shipped, const char *user, char *error, size_t capacity)
{
    return config_tree_parse(shipped, shipped ? strlen(shipped) : 0, user, user ? strlen(user) : 0, 1, error, capacity);
}

static void refused(const char *user, const char *expected, const char *name)
{
    char error[300];
    ConfigTree *tree = parse(NULL, user, error, sizeof error);
    check(!tree && strstr(error, expected) != NULL, name, error);
    config_tree_release(tree);
}

static void grammar_cases(void)
{
    char error[300];
    ConfigTree *shipped = parse(config_shipped, NULL, error, sizeof error);
    check(shipped != NULL, "shipped_defaults_parse", error);
    config_tree_release(shipped);
    // #107: the phone's shipped text parses, and android.chrome is native until the owner says core.
    ConfigTree *phone = parse(config_shipped_phone, NULL, error, sizeof error);
    check(phone != NULL && strcmp(config_value(phone, CONFIG_ANDROID_CHROME, 0, NULL), "native") == 0, "phone_shipped_defaults_parse_native_chrome",
          error);
    config_tree_release(phone);
    ConfigTree *core = parse(config_shipped_phone, "config 1\nglobal android.chrome core\n", error, sizeof error);
    check(core != NULL && strcmp(config_value(core, CONFIG_ANDROID_CHROME, 0, NULL), "core") == 0, "android_chrome_core_set", error);
    config_tree_release(core);

    ConfigTree *tree = parse(NULL,
                             "# mine\n"
                             "config 1\n"
                             "\n"
                             "global search.engine duckduckgo\n"
                             "  site example.com   javascript off  \n"
                             "site m.example.com javascript on\n"
                             "global search.template https://example.com/s?token=a#b&q=%s\n",
                             error, sizeof error);
    check(tree != NULL, "file_parses", error);
    if (tree) {
        check(strcmp(config_value(tree, CONFIG_SEARCH_ENGINE, 0, NULL), "duckduckgo") == 0, "global_value", NULL);
        check(strcmp(config_value(tree, CONFIG_SEARCH_TEMPLATE, 0, NULL), "https://example.com/s?token=a#b&q=%s") == 0, "value_is_rest_of_line_with_hash",
              config_value(tree, CONFIG_SEARCH_TEMPLATE, 0, NULL));
        check(!config_switch(tree, CONFIG_JAVASCRIPT, 0, "example.com"), "spaces_around_words", NULL);
    }
    config_tree_release(tree);

    refused("config 1\nglobal javascipt off\n", "line 2: unknown key 'javascipt'", "unknown_key_refused");
    refused("config 1\nsite example.com search.engine google\n", "line 2: search.engine cannot be set per site", "key_in_wrong_scope_refused");
    refused("config 1\nglobal images maybe\n", "line 2: images is on or off", "bad_switch_refused");
    refused("config 1\nglobal ua firefox\n", "ua is one of: honest chrome", "bad_choice_refused");
    refused("config 1\nglobal android.chrome views\n", "android.chrome is one of: native core", "android_chrome_bad_choice_refused");
    refused("config 1\nsite example.com android.chrome core\n", "android.chrome cannot be set per site", "android_chrome_global_only");
    refused("config 1\nuser images off\n", "'user' is not a scope", "bad_scope_refused");
    refused("config 1\nsite Example.com images off\n", "is not a host", "uppercase_host_refused");
    refused("config 1\ntab x images off\n", "is not a tab id", "bad_tab_refused");
    refused("global images off\n", "line 1: the first line must be 'config 1'", "missing_version_refused");
    refused("config 2\nglobal images off\n", "config 2 is newer", "newer_version_refused");
    refused("config 1\nsite a.com images off\nsite a.com images on\n", "line 3: images is set twice", "duplicate_refused");
    char template_error[300];
    ConfigTree *bad_template = parse(NULL, "config 1\nglobal search.template ftp://secret-token.example/%s\n", template_error, sizeof template_error);
    check(!bad_template && strstr(template_error, "search.template wants") && !strstr(template_error, "secret-token"), "bad_template_refused_unechoed",
          template_error);
    config_tree_release(bad_template);
}

static void resolution_cases(void)
{
    char error[300];
    const char *shipped = "config 1\n"
                          "site shipped.com ua chrome\n"
                          "site www.both.com ua chrome\n"
                          "global images off\n";
    const char *user = "config 1\n"
                       "global javascript off\n"
                       "site example.com javascript on\n"
                       "site deep.example.com javascript off\n"
                       "site both.com ua honest\n"
                       "global images on\n"
                       "tab 7 javascript on\n";
    ConfigTree *tree = parse(shipped, user, error, sizeof error);
    check(tree != NULL, "layers_parse", error);
    if (!tree)
        return;
    check(config_switch(tree, CONFIG_WORKERS, 0, "any.org"), "default_when_unset", NULL);
    check(!config_switch(tree, CONFIG_JAVASCRIPT, 0, "any.org"), "global_over_default", NULL);
    check(config_switch(tree, CONFIG_JAVASCRIPT, 0, "www.example.com"), "registrable_domain_covers_subdomains", NULL);
    check(!config_switch(tree, CONFIG_JAVASCRIPT, 0, "deep.example.com"), "exact_host_over_domain", NULL);
    check(config_switch(tree, CONFIG_JAVASCRIPT, 7, "deep.example.com"), "tab_over_site", NULL);
    check(!config_switch(tree, CONFIG_JAVASCRIPT, 8, "deep.example.com"), "other_tab_unaffected", NULL);
    check(strcmp(config_value(tree, CONFIG_UA, 0, "shipped.com"), "chrome") == 0, "shipped_site_entry_applies", NULL);
    check(strcmp(config_value(tree, CONFIG_UA, 0, "www.both.com"), "honest") == 0, "user_domain_over_shipped_host",
          config_value(tree, CONFIG_UA, 0, "www.both.com"));
    check(config_switch(tree, CONFIG_IMAGES, 0, "any.org"), "user_global_over_shipped_global", NULL);
    check(strcmp(config_value(tree, CONFIG_SEARCH_ENGINE, 0, "example.com"), "google") == 0, "global_only_key_ignores_site", NULL);
    check(strcmp(config_value(NULL, CONFIG_UA, 0, NULL), config_keys[CONFIG_UA].default_value) == 0, "no_tree_is_defaults", NULL);
    // config_resolve names the entry each answer came from (about:config's "from" column).
    const ConfigEntry *from_default = config_resolve(tree, CONFIG_WORKERS, 0, "any.org");
    const ConfigEntry *from_global = config_resolve(tree, CONFIG_JAVASCRIPT, 0, "any.org");
    const ConfigEntry *from_domain = config_resolve(tree, CONFIG_JAVASCRIPT, 0, "www.example.com");
    const ConfigEntry *from_host = config_resolve(tree, CONFIG_JAVASCRIPT, 0, "deep.example.com");
    const ConfigEntry *from_tab = config_resolve(tree, CONFIG_JAVASCRIPT, 7, "deep.example.com");
    const ConfigEntry *from_shipped_site = config_resolve(tree, CONFIG_UA, 0, "shipped.com");
    int named = !from_default && from_global && from_global->scope == CONFIG_SCOPE_GLOBAL && !from_global->shipped && from_domain &&
                from_domain->scope == CONFIG_SCOPE_SITE && strcmp(from_domain->target, "example.com") == 0 && from_host &&
                strcmp(from_host->target, "deep.example.com") == 0 && from_tab && from_tab->scope == CONFIG_SCOPE_TAB && from_tab->tab == 7 &&
                from_shipped_site && from_shipped_site->shipped && strcmp(from_shipped_site->target, "shipped.com") == 0;
    check(named, "resolve_names_the_entry", NULL);
    config_tree_release(tree);
}

static void generation_cases(void)
{
    char error[300];
    ConfigTree *first = parse("config 1\nsite s.com images off\n", "# top comment\nconfig 1\nsite a.com images off\n\n# kept\nglobal workers off\n",
                              error, sizeof error);
    check(first != NULL, "generation_base_parses", error);
    if (!first)
        return;
    Arena *scratch = arena_create(4096);
    ConfigEntry entry;
    check(config_parse_line(scratch, "site a.com images on", 20, &entry, error, sizeof error) == 0, "line_parses", error);
    ConfigTree *second = config_tree_edit(first, &entry, 0, 2);
    // A reader that held the first generation still sees it after the edit.
    config_tree_hold(first);
    config_tree_release(first);
    check(second && second->generation == 2 && config_switch(second, CONFIG_IMAGES, 0, "a.com") && !config_switch(first, CONFIG_IMAGES, 0, "a.com") &&
              first->holders == 1,
          "edit_is_a_new_generation", NULL);
    ConfigEntry tab_entry;
    config_parse_line(scratch, "tab 4 javascript off", 20, &tab_entry, error, sizeof error);
    ConfigTree *third = config_tree_edit(second, &tab_entry, 0, 3);
    ConfigEntry new_site;
    config_parse_line(scratch, "site b.com ua honest", 20, &new_site, error, sizeof error);
    ConfigTree *fourth = config_tree_edit(third, &new_site, 0, 4);
    size_t length = 0;
    char *text = fourth ? config_tree_text(fourth, &length) : NULL;
    const char *expected = "config 1\n# top comment\nsite a.com images on\n\n# kept\nglobal workers off\nsite b.com ua honest\n";
    check(text && strcmp(text, expected) == 0, "file_keeps_comments_and_order", text);
    free(text);
    check(fourth && !config_switch(fourth, CONFIG_JAVASCRIPT, 4, NULL) && !config_switch(fourth, CONFIG_IMAGES, 0, "s.com"), "tab_and_shipped_resolve",
          NULL);
    ConfigTree *fifth = fourth ? config_tree_without_tab(fourth, 4, 5) : NULL;
    check(fifth && config_switch(fifth, CONFIG_JAVASCRIPT, 4, NULL), "closed_tab_entries_dropped", NULL);
    ConfigEntry remove;
    config_parse_line(scratch, "site s.com images on", 20, &remove, error, sizeof error);
    ConfigTree *sixth = fifth ? config_tree_edit(fifth, &remove, 0, 6) : NULL;
    ConfigTree *seventh = sixth ? config_tree_edit(sixth, &remove, 1, 7) : NULL;
    check(sixth && config_switch(sixth, CONFIG_IMAGES, 0, "s.com") && seventh && !config_switch(seventh, CONFIG_IMAGES, 0, "s.com"),
          "removing_the_users_entry_uncovers_the_shipped_one", NULL);
    config_tree_release(first);
    config_tree_release(second);
    config_tree_release(third);
    config_tree_release(fourth);
    config_tree_release(fifth);
    config_tree_release(sixth);
    config_tree_release(seventh);
    arena_destroy(scratch);
}

int main(void)
{
    grammar_cases();
    resolution_cases();
    generation_cases();
    return check_summary("config");
}
