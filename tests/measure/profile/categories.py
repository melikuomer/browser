#!/usr/bin/env python3
# Self time of a sampler.c run grouped by runtime area (first matching rule wins).
#   categories.py <samples file> [libbrowser.so, default out/profile-sample/libbrowser.so]
import collections, os, re, subprocess, sys
sym=os.path.expanduser("~/tools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer")
lines=open(sys.argv[1]).read().splitlines()[1:]
leafs=collections.Counter(l.split()[0] for l in lines if l)
total=sum(leafs.values())
addrs=[a for a in leafs if a!='-']
r=subprocess.run([sym,"--obj=" + (sys.argv[2] if len(sys.argv) > 2 else "out/profile-sample/libbrowser.so"),"--inlining=false","--functions=linkage"],input="\n".join("0x"+a for a in addrs),capture_output=True,text=True)
names=dict(zip(addrs,[b.strip().split("\n")[0] for b in r.stdout.strip().split("\n\n")]))
rules=[("interpreter",r"^JS_CallInternal$"),
("property add/shapes",r"add_property|add_shape_property|resize_properties|JS_CreateProperty|clone_shape|free_shape|JS_NewObjectFromShape|JS_NewObjectProtoClass|find_hashed_shape|js_new_shape|JS_DefineProperty|convert_fast_array|JS_DefinePropertyValue|compact_properties|js_create_from_ctor"),
("property get/set (runtime)",r"JS_GetPropertyInternal|JS_SetPropertyInternal|JS_GetOwnPropertyInternal|JS_GetPropertyValue|JS_SetPropertyValue|JS_GetOwnPropertyNames|js_object_hasOwnProperty|JS_HasProperty|delete_property|js_get_length|JS_GetPropertyInt64|find_own_property"),
("gc/free",r"free_gc_object|free_property|js_free_value_rt|gc_|free_function_bytecode|free_object|mark_children|__JS_FreeValue|js_free_modules"),
("allocator",r"js_arena|arena_|js_malloc|js_free_rt|js_realloc|js_calloc|js_def_malloc|^malloc$|^free$"),
("atoms",r"Atom|atom|is_num_string|js_get_atom_index"),
("gc/free",r"free_gc_object|free_property|js_free_value_rt|gc_|free_function_bytecode|free_object|mark_children|__JS_FreeValue|js_free_modules"),
("parser/compiler",r"js_parse|next_token|parse_|resolve_|skip_|emit_|js_create_function|ident_realloc|token|compute_stack|code_match|cpool|free_token|optimize|add_scope|push_scope|close_scopes|js_parse_template|get_lvalue|put_lvalue"),
("equality/compare",r"strict_eq|js_eq|js_same_value|js_string_compare|js_string_memcmp"),
("strings",r"string_buffer|JS_ToString|js_concat|JS_ConcatStrings|js_new_string|js_sub_string|JS_NewStringLen|js_string|String"),
("calls/closures",r"js_call_c_function|js_call_bound_function|js_function_call|js_function_apply|js_closure|JS_CallInternal_|js_create_array|js_build_arguments|js_array_every|js_array_iterator|js_array_lastIndexOf|js_array_includes|js_array_|js_create_array_iterator|free_arg_list|build_arg_list"),
("browser timing hooks",r"browser_timing"),
("outside library",r"^-$"),
]
cat=collections.Counter(); other=collections.Counter()
for a,c in leafs.items():
    n=names.get(a,"-") if a!='-' else "-"
    for label,pat in rules:
        if re.search(pat,n): cat[label]+=c; break
    else:
        cat["other"]+=c; other[n]+=c
for label,c in cat.most_common(): print(f"{c:6d} {100*c/total:5.1f}% {label}")
print("other top:", other.most_common(12))
